/*
 * AnathemaAMFI takes over the kernel's AMFI interface table (the table xnu's `amfi` global points at,
 * libkern/libkern/amfi/amfi.h; libkern/amfi/amfi.c).
 *
 * The kernel calls AMFI only through that table, and a NULL one crashes, so the loader points `amfi` at a table of its
 * own before macOS starts. That table answers every slot "no" (crates/anathema-xboot boot_data.rs,
 * write_amfi_standin): the loader's call log (boot arg anx_amfi_trace=1) showed that nothing calls through it before
 * AnathemaAMFI starts, and that only four slots are ever called: 0x1a8, 0x1c8, 0x1d8, 0x1e8 (and 0x00 and 0x08 since
 * blobs have an entitlements object; 0x00, invalidate, keeps the loader's answer, which does nothing). Here
 * AnathemaAMFI builds a whole table, every slot copied from the loader's and its five answers (amfi_rules.c) put in, and
 * then switches the kernel to it with one aligned 8-byte store, so no caller ever sees a NULL or half-written slot; a
 * call already on its way through the old table finishes there (the loader's table is never freed).
 *
 * Not through amfi_interface_register: it panics when `amfi` is already set ("AppleMobileFileIntegrity interface
 * already set"), and it is. `amfi` is in the kernel's __DATA_CONST, writable until machine_lockdown protects it
 * (x86_64_protect_data_const, which the loader skips; Apple's AMFI registers in the same window).
 *
 * With the call log on, `amfi` points at the log's table, whose thunks hand each call on to the table its header names:
 * then that pointer is switched instead, so the log keeps counting and shows the calls reaching this table.
 */
#include <mach/mach_types.h>
#include <libkern/libkern.h>
#include <string.h>
#include "amfi_rules.h"

extern const void *amfi;
extern void anx_launchd_find_mailbox(const void *loader_table); /* launchd_wait.c */

#define SLOTS 256
#define SLOT_ENTS_COPY_DICT 0x08
#define SLOT_ADJUST_CONTEXT 0x1a8
#define SLOT_ENT_BOOL 0x1c8
#define SLOT_ENT_STRING 0x1d8
#define SLOT_ENT_OBJECT 0x1e8

/* tools/amfi_trace.c's header, 0x800 after the log's table */
#define TRACE_HDR 0x800
#define TRACE_TABLE 16
#define TRACE_STARTED 36
#define TRACE_SEQ 40
#define TRACE_START_SEQ 48
#define TRACE_START_TSC 56

static uint64_t anx_iface[SLOTS] __attribute__((aligned(16)));

static uint64_t anx_rdtsc(void)
{
	uint32_t lo, hi;
	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return (uint64_t)hi << 32 | lo;
}

/* the call log's header if `amfi` points at the log's table, else 0 */
static unsigned char *trace_hdr(void)
{
	unsigned char *t = (unsigned char *)amfi;
	return t && memcmp(t + TRACE_HDR, "ANXAMFITRACE1", 14) == 0 ? t + TRACE_HDR : 0;
}

/* AnathemaAMFI's start: called once, after anx_rules_platform_mark is set. 0 on success. */
int anx_amfi_take_over(void)
{
	unsigned char *h = trace_hdr();
	uint64_t *at = h ? (uint64_t *)(h + TRACE_TABLE) : (uint64_t *)&amfi;
	const uint64_t *old = (const uint64_t *)__atomic_load_n(at, __ATOMIC_ACQUIRE);
	if (h) {
		uint64_t seq = __atomic_load_n((uint64_t *)(h + TRACE_SEQ), __ATOMIC_RELAXED);
		*(uint64_t *)(h + TRACE_START_SEQ) = seq;
		*(uint64_t *)(h + TRACE_START_TSC) = anx_rdtsc();
		__atomic_store_n((uint32_t *)(h + TRACE_STARTED), 1, __ATOMIC_RELEASE);
		printf("AnathemaAMFI: amfi call log: started after %llu calls through the interface\n", (unsigned long long)seq);
	}
	if (!old) {
		printf("AnathemaAMFI: the kernel has no AMFI interface table: not taken over\n");
		return 1;
	}
	anx_launchd_find_mailbox(old);
	for (int i = 0; i < SLOTS; i++)
		anx_iface[i] = old[i];
	anx_iface[SLOT_ENTS_COPY_DICT / 8] = (uint64_t)anx_ents_copy_dict;
	anx_iface[SLOT_ADJUST_CONTEXT / 8] = (uint64_t)anx_adjust_context;
	anx_iface[SLOT_ENT_BOOL / 8] = (uint64_t)anx_ent_bool;
	anx_iface[SLOT_ENT_STRING / 8] = (uint64_t)anx_ent_string;
	anx_iface[SLOT_ENT_OBJECT / 8] = (uint64_t)anx_ent_object;
	__atomic_store_n(at, (uint64_t)anx_iface, __ATOMIC_RELEASE);
	printf("AnathemaAMFI: takes over the AMFI interface (entitlement queries 0x1c8/0x1d8/0x1e8, signature 0x1a8): "
	       "validation category %s, team id %s\n",
	       anx_rules_platform_mark ? "PLATFORM for platform code only, NONE for every other signature"
				       : "PLATFORM for every signature (no trust cache mark)",
	       anx_rules_platform_mark ? "none for ad-hoc and linker-signed code, CMS-signed code keeps its own"
				       : "every signature keeps the one it names");
	return 0;
}
