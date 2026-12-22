/* AnathemaSandbox: the pure parts of the interface the real 27.3 Sandbox has (sec-cleanroom spec/05), kept apart so
 * the host test (tests/calls_test.c) checks them without a kernel. */
#ifndef ANX_CALLS_H
#define ANX_CALLS_H
#include <stdint.h>

/* __mac_syscall("Sandbox", n): numbers the real dispatcher answers ENOTSUP (45) for (spec/05 Q5): its explicit
 * unsupported cases, every number in [0x5d, 0x102] and every number above 0x108. Not ENOSYS, not EINVAL. */
#define ANX_ENOTSUP 45
static inline int anx_call_unsupported(int64_t n) {
    static const uint8_t explicit_unsupported[] = { 0x09, 0x0d, 0x0e, 0x0f, 0x11, 0x12, 0x13, 0x14, 0x17, 0x18, 0x19,
                                                    0x1a, 0x1b, 0x1e, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2a, 0x2b,
                                                    0x2c, 0x2d, 0x2f, 0x30, 0x31, 0x32, 0x36, 0x37, 0x38, 0x39, 0x3a,
                                                    0x3c, 0x40, 0x46, 0x48, 0x49, 0x4a, 0x4e, 0x51, 0x54, 0x5a };
    if (n < 0 || n > 0x108 || (n >= 0x5d && n <= 0x102)) return 1;
    for (unsigned i = 0; i < sizeof explicit_unsupported; i++)
        if (explicit_unsupported[i] == n) return 1;
    return 0;
}

/* sandbox_check_vnode's operation is an index into a 5-entry table; anything else is EINVAL (spec/05 Q1.2) */
#define ANX_CHECK_VNODE_OPS 5

/* What sandbox_set_responsibility_functions keeps: the first 15 of the 16 pointers Quarantine passes, in this order
 * (spec/05 Q2). The 16th (get_binary_vnode) is not used by Sandbox. */
enum anx_resp_slot {
    ANX_RESP_GET_ATTRIBUTION_FOR_PROC = 0,
    ANX_RESP_RETAIN,
    ANX_RESP_RELEASE,
    ANX_RESP_GET_USER_UUID,
    ANX_RESP_GET_BINARY_PATH,
    ANX_RESP_GET_BINARY_OFFSET,
    ANX_RESP_GET_BINARY_TEAM_ID,
    ANX_RESP_GET_BINARY_SIGNING_ID,
    ANX_RESP_GET_PERSISTENT_IDENTIFIER,
    ANX_RESP_GET_BINARY_ENTITLEMENTS,
    ANX_RESP_GET_BINARY_IS_PLATFORM,
    ANX_RESP_GET_HOSTED_PATH,
    ANX_RESP_GET_HOSTED_TEAM_ID,
    ANX_RESP_GET_SANDBOX_LABEL,
    ANX_RESP_GET_SDK,
    ANX_RESP_SLOTS /* 15 */
};

/* The label sandbox_responsibility_label_alloc hands out: macl_identity_info, 0x5c bytes, four 0x17-byte
 * identifiers (spec/05 Q1.4). */
#define ANX_ID_LEN 0x17
#define ANX_LABEL_LEN 0x5c
#define ANX_LABEL_PERSISTENT 0x00
#define ANX_LABEL_APP_EXCEPTION 0x17
#define ANX_LABEL_TEAM_EXCEPTION 0x2e
#define ANX_LABEL_PACKAGE_EXCEPTION 0x45

/* Fills a label from what is known: the persistent identifier Quarantine's callback gives (NULL: zeros). The three
 * exception identifiers stay zero until their derivation is known (clean/QUESTIONS.md Q8), as every label was
 * before. */
static inline void anx_label_fill(uint8_t *label, const uint8_t *persistent) {
    for (int i = 0; i < ANX_LABEL_LEN; i++) label[i] = 0;
    if (persistent)
        for (int i = 0; i < ANX_ID_LEN; i++) label[ANX_LABEL_PERSISTENT + i] = persistent[i];
}
/* Call 2's approval-policy flavour (sandbox_query_approval_policy_for_path, spec/08 Q15): the 0xa8-byte request has
 * bit 0x10000000 in the mode-flags word at +0x28, a pointer to the u64 "restricted" flag at +0x00 and a pointer to
 * the size_t category length at +0x48, which libsandbox presets to the buffer's 128. On return 0 libsandbox reads
 * both: flag 0 and length 0 mean "not restricted, no category". A length left at 128 makes it strdup the untouched
 * buffer into a non-NULL empty category, which SecTranslocate treats as restricted. */
#define ANX_CALL2_REQ_LEN 0xa8
#define ANX_CALL2_APPROVAL 0x10000000ull
#define ANX_CALL2_FLAGS_WORD 5
#define ANX_CALL2_LEN_PTR_WORD 9
static inline int anx_call2_is_approval(const uint64_t *req) { return (req[ANX_CALL2_FLAGS_WORD] & ANX_CALL2_APPROVAL) != 0; }

/* Writes the "not restricted" answer through the request's two OUT pointers; 0 or the first copyout error. */
static inline int anx_call2_approval_unrestricted(const uint64_t *req,
                                                  int (*out)(const void *k, uint64_t u, unsigned long len)) {
    static const uint64_t zero = 0;
    int e = out(&zero, req[0], 8);
    return e ? e : out(&zero, req[ANX_CALL2_LEN_PTR_WORD], 8);
}

/* ---- built-in profiles by name (spec/14 §4) ----
 * Call 22 asks whether a built-in exists: 0 or ENOENT. Call 1 applies one by name; a name that is not a built-in is
 * EINVAL. Both pass a pointer to a request whose first word is the name (seen on 26C62: call 22 {name, name, ptr,
 * ptr}, call 1 {name, 0, 0, 0xd}). The names are 27.3's built-in collection; the compiled profiles are Apple's and
 * are not here, so a built-in is still only recorded. Answering 0 for every name, as before, made libsandbox take
 * a profile it should compile itself (siriactionsd's com.apple.siriactionsd.sb) for a built-in that applies nothing. */
#define ANX_ENOENT 2
#define ANX_EINVAL 22
#define ANX_BUILTIN_NAME_MAX 128
static const char *const anx_builtins[] = {
    "com.apple.corebrightnessd", "com.apple.dext", "com.apple.endpointsecurity.endpointsecurityd",
    "com.apple.oahd-helper", "com.apple.oahd-root-helper", "com.apple.oahd", "com.apple.opendirectoryd",
    "com.apple.sandboxd", "com.openssh.sshd", "no-internet", "no-network", "no-write-except-temporary", "no-write",
    "pure-computation",
};
#define ANX_BUILTINS (sizeof anx_builtins / sizeof *anx_builtins)
static inline int anx_builtin_known(const char *name) {
    for (unsigned i = 0; i < ANX_BUILTINS; i++) {
        const char *a = anx_builtins[i], *b = name;
        while (*a && *a == *b) a++, b++;
        if (!*a && !*b) return 1;
    }
    return 0;
}
/* call 22's answer for a name */
static inline int anx_call22_answer(const char *name) { return anx_builtin_known(name) ? 0 : ANX_ENOENT; }

/* Programs that test their own sandbox and exit when it lets through what their profile denies. siriactionsd (the
 * Shortcuts service) applies com.apple.siriactionsd.sb with call 0, then opens its compiled-profile cache directory
 * and exits 1 when that works ("sandbox not properly applied"; launchd restarts it every 10 s and Control Center's
 * controls crash without its VoiceShortcuts service). Report mode cannot serve them, so the evaluator enforces their
 * own profile from the start (ansb_enforce_self=0: report mode for them too). */
static inline int anx_self_checker(const char *who) {
    static const char *const names[] = { "siriactionsd" };
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        const char *a = names[i], *b = who;
        while (*a && *a == *b) a++, b++;
        if (!*a && !*b) return 1;
    }
    return 0;
}

/* ---- containers (spec/10) ---- */
#define ANX_PROFILE_MAX 0x80000u  /* call 0: a longer profile is EINVAL */
#define ANX_CTR_PATH_MAX 0x3ff0ul /* call 66: the path with its NUL */
struct anx_call4 { /* read a process's container path */
    uint64_t pid, id, path /* OUT */, size /* room at path, a number (libsandbox 27.3 passes 0x400) */, flags /* 1: check id */;
};
struct anx_call66 { /* set it */
    uint64_t pid, id, path;
};

/* Writes the path with its NUL to call 4's buffer. A buffer that is too small is ENAMETOOLONG (63 on macOS, as
 * copyoutstr answers) and stays untouched. */
#define ANX_ENAMETOOLONG 63
static inline int anx_call4_answer(const struct anx_call4 *r, const char *path, uint32_t len,
                                   int (*out)(const void *k, uint64_t u, unsigned long n)) {
    uint64_t need = (uint64_t)len + 1;
    return r->size < need ? ANX_ENAMETOOLONG : out(path, r->path, need);
}
#endif
