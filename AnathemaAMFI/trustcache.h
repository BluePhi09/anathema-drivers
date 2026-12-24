/* AnathemaAMFI's build-time trust cache: the table, its checks and the answer to AMFI call 95.
 *
 * Plain C with no kernel headers, so the same file builds into the kext and into the host test
 * (tests/trustcache_test.c). The format is the one crates/anathema-media/src/trustcache.rs writes:
 *   header 32 bytes  "ANTC", version u32 = 1, build UUID[16], entry count u32, reserved u32 = 0 (little-endian)
 *   entries          count x 22 bytes: cdhash[20], hash type, flags; ascending by cdhash, no duplicates
 *   trailer          SHA-256 of everything before it
 * Any fault rejects the whole table (fail closed: no entries, every query answers "not in a trust cache"). */
#ifndef ANX_TRUSTCACHE_H
#define ANX_TRUSTCACHE_H
#include <stdint.h>
#include <stddef.h>

#define ANX_TC_HEADER 32
#define ANX_TC_ENTRY 22
#define ANX_TC_TRAILER 32
#define ANX_TC_CDHASH 20
#define ANX_TC_MAX_ENTRIES (1u << 20)

/* AMFI's policy syscall numbers this file knows */
#define ANX_AMFI_CALL_TRUST_CACHE_QUERY 0x5f

/* errno values (the same on macOS and Linux; the kext cannot include sys/errno.h here) */
#define ANX_EFAULT 14
#define ANX_EINVAL 22

enum anx_tc_status {
    ANX_TC_OK = 0,
    ANX_TC_ABSENT,     /* the build compiled no table in */
    ANX_TC_SHORT,      /* shorter than header + trailer */
    ANX_TC_MAGIC,
    ANX_TC_VERSION,
    ANX_TC_RESERVED,
    ANX_TC_TOO_MANY,
    ANX_TC_SIZE,       /* size does not match the entry count */
    ANX_TC_CHECKSUM,   /* trailer SHA-256 differs */
    ANX_TC_ORDER,      /* not strictly ascending (unsorted or a duplicate) */
    ANX_TC_SLOT,       /* the slot's sizes do not fit each other */
};

struct anx_tc {
    const uint8_t *entries; /* inside the blob given to anx_tc_load, which must outlive this */
    uint32_t count;
    int status;
    uint8_t uuid[16];
};

const char *anx_tc_reason(int status);

/* Check `blob` and point `t` at its entries. Returns the status; on anything but ANX_TC_OK, t->count is 0. */
int anx_tc_load(struct anx_tc *t, const uint8_t *blob, size_t len);

/* The same for the kext's slot: 16 bytes mark, room u32, length u32, then `room` bytes that start with the list. The
 * installer writes the list and its length into the built kext (trustcache::embed in crates/anathema-media). */
#define ANX_TC_SLOT_HEADER 24
int anx_tc_load_slot(struct anx_tc *t, const uint8_t *slot, size_t size);

/* What build.sh generates (tc_data.c). `size` = that of `slot`, right before it: the loader (trustlist.rs in
 * crates/anathema-xboot) compares it with the slot's own `room`, so a damaged one is found before the kernel starts. */
struct anx_tc_room {
    uint32_t size, zero[3];
    uint8_t slot[];
};

/* 1 if `cdhash` (20 bytes) is in the table, else 0 (binary search) */
int anx_tc_contains(const struct anx_tc *t, const uint8_t *cdhash);

/* user memory access, as the kernel's copyin/copyout: 0 or an errno */
typedef int (*anx_copyin_fn)(uint64_t uaddr, void *kaddr, size_t len, void *ctx);
typedef int (*anx_copyout_fn)(const void *kaddr, uint64_t uaddr, size_t len, void *ctx);

/* AMFI call 95 (0x5f), the trust cache query of 27.3's Security.framework. `arg` points at the caller's 24-byte
 * block: +0 u64 address of a 64-byte hash buffer, +8 u32 number of valid hash bytes (20..64), +12 u32 unused,
 * +16 u64 result. The first 20 bytes of the hash are looked up and the result is written as 1 (found) or 0.
 * Returns 0, EINVAL for a length outside 20..64, EFAULT when the block or the hash cannot be read or the result
 * cannot be written (callers take any error as "not trusted"). `cdhash_out` (20 bytes, may be NULL) gets the
 * hash looked up, `found_out` (may be NULL) the answer, for the caller's log. */
int anx_tc_call95(const struct anx_tc *t, uint64_t arg, anx_copyin_fn in, anx_copyout_fn out, void *ctx,
                  uint8_t *cdhash_out, int *found_out);

void anx_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

/* Entry flags, as crates/anathema-media/src/trustcache.rs writes them. */
#define ANX_TC_FLAG_M27AOT 1        /* an m27aot output */
#define ANX_TC_FLAG_APPLE 2         /* an Apple x86_64 original shipped unchanged */
#define ANX_TC_FLAG_NO_PLATFORM 4   /* listed for `anchor apple`, never marked platform at exec */
#define ANX_TC_FLAG_APPLE_PATCHED 8 /* an Apple binary our build patched and re-signed */

/* The flags of the entry for `cdhash` (20 bytes), or -1 when it is not in the table. */
int anx_tc_flags(const struct anx_tc *t, const uint8_t *cdhash);

/* Kernel platform marking (trust-cleanroom design P4), the decision of AnathemaAMFI's vnode_check_signature hook.
 * Adds CS_PLATFORM_BINARY, CS_SIGNED, CS_HARD and CS_KILL to *cs_flags when the signature's cdhash is listed as one of our build's
 * system programs (m27aot output, Apple original, Apple binary we patched) and not flagged NO_PLATFORM. CS_SIGNED is
 * what real AMFI adds for every signature it accepts; without it the kernel's csproc_get_blob / cs_identity_get
 * return nothing for the process, so platform and identifier checks on it (Quarantine's is_xpcproxy for call 181)
 * fail although the blob is marked. Only adds bits: never clears one, never sets CS_PLATFORM_PATH. `cpu_type` is the hook's argument: the exec's CPU type, or CPU_TYPE_ANY
 * for a mapping without an exec; anything else is not a call of the shape this expects and is left alone.
 * Returns 1 when it marked, 0 when not. */
#define ANX_CS_PLATFORM_BINARY 0x04000000u
#define ANX_CS_SIGNED 0x20000000u
#define ANX_CS_HARD 0x00000100u
#define ANX_CS_KILL 0x00000200u
#define ANX_CPU_TYPE_ANY (-1)
#define ANX_CPU_TYPE_X86_64 0x01000007
int anx_tc_platform_mark(const struct anx_tc *t, int cpu_type, const uint8_t *cdhash, uint32_t *cs_flags);

/* Whether the platform marking above is on, from the boot argument anx_tc_platform: on by default (owner, 2026-12-21:
 * without it per-pid XPC services and .dmg do not work), anx_tc_platform=0 turns it off for debugging. `found` is what
 * PE_parse_boot_argn returned, `value` the number it parsed. Returns 1 for on, 0 for off. */
int anx_tc_platform_on(int found, int value);

#endif
