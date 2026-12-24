/* AnathemaSandbox: the pure parts of the interface the real 27.3 Sandbox has (sec-cleanroom spec/05), kept apart so
 * the host test (tests/calls_test.c) checks them without a kernel. */
#ifndef ANX_CALLS_H
#define ANX_CALLS_H
#define PV_MAX 4096
#define PV_ARENA 16384
#define PV_KEY_MAX 256
#include "../shared/plist.h"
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
static inline int anx_one_of(const char *const *names, unsigned n, const char *who) {
    for (unsigned i = 0; i < n; i++) {
        const char *a = names[i], *b = who;
        while (*a && *a == *b) a++, b++;
        if (!*a && !*b) return 1;
    }
    return 0;
}
static inline int anx_self_checker(const char *who) {
    static const char *const names[] = { "siriactionsd" };
    return anx_one_of(names, sizeof names / sizeof *names, who);
}
/* signing identifiers of the system's programs that work on what strangers made and put a sandbox on themselves for it:
 * WebKit's page, network and graphics processes (Safari, Mail, every WKWebView) */
static inline int anx_hostile_input(const char *id) {
    static const char *const names[] = { "com.apple.WebKit.WebContent", "com.apple.WebKit.WebContent.CaptivePortal",
                                         "com.apple.WebKit.WebContent.EnhancedSecurity", "com.apple.WebKit.Networking", "com.apple.WebKit.GPU" };
    return anx_one_of(names, sizeof names / sizeof *names, id);
}

/* user-preference-read, managed-preference-read, user-preference-write: the answer is no refusal but says WHERE an app's
 * settings are. cfprefsd asks about the app, in the approval form of call 2, and where the profile says no it uses the plist
 * in the app's container instead of ~/Library/Preferences. A program with a container gets its profile's answer in
 * report mode too. */
static inline int anx_settings_op(const char *op) {
    static const char *const names[] = { "user-preference-read", "managed-preference-read", "user-preference-write" };
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        const char *a = names[i], *b = op;
        while (*a && *a == *b) a++, b++;
        if (!*a && !*b) return 1;
    }
    return 0;
}

/* ansb_enforce_proc: is `who` one of the names in a comma list (an empty name matches nobody) */
static inline int anx_in_names(const char *list, const char *who) {
    while (*list) {
        const char *b = who;
        while (*b && *list == *b) list++, b++;
        if (!*b && b != who && (!*list || *list == ',')) return 1;
        while (*list && *list != ',') list++;
        if (*list) list++;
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

/* ---- the posix_spawn "Sandbox" attribute at exec (spec/17 §1) ----
 * xpcproxy passes it (posix_spawnattr_setmacpolicyinfo_np "Sandbox", 0x450 bytes): +0x00 u32 0, +0x04 u32 0x450,
 * +0x08 u32 profile-name length, +0x0c u32 container-id length (strlen, no NUL; 0 = none), +0x10 the name (64 bytes),
 * +0x50 the container id (1024 bytes, an identifier such as a bundle id, not a path). Anything else kills the exec
 * with EINVAL ("invalid spawn attributes"). The strings are cut at their lengths. */
#define ANX_SA_LEN 0x450u
#define ANX_SA_NAME 0x10u
#define ANX_SA_NAME_MAX 0x40u
#define ANX_SA_CTR 0x50u
#define ANX_SA_CTR_MAX 0x400u
#define ANX_ENODATA 96
struct anx_spawnattr {
    const char *name, *ctr; /* not NUL-terminated: use the lengths */
    uint32_t nlen, clen;
};
static inline uint32_t anx_le32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static inline int anx_spawnattr_parse(const void *attr, unsigned long len, struct anx_spawnattr *a) {
    const uint8_t *b = attr;
    if (!b || len < ANX_SA_LEN || anx_le32(b) != 0 || anx_le32(b + 4) != ANX_SA_LEN) return ANX_EINVAL;
    uint32_t nl = anx_le32(b + 8), cl = anx_le32(b + 12);
    if (nl >= ANX_SA_NAME_MAX || cl >= ANX_SA_CTR_MAX) return ANX_EINVAL;
    /* NUL-cut at the length: a NUL inside makes the string shorter */
    uint32_t i = 0, j = 0;
    while (i < nl && b[ANX_SA_NAME + i]) i++;
    while (j < cl && b[ANX_SA_CTR + j]) j++;
    a->name = (const char *)b + ANX_SA_NAME, a->nlen = i;
    a->ctr = (const char *)b + ANX_SA_CTR, a->clen = j;
    return 0;
}

/* A program's entitlements as the exec hook needs them, from its code signature's XML blob without the 8-byte header. At
 * exec they can only come from the new image's file: the process still answers for the old image (p_textvp changes after
 * the label hooks), and the vnode dictionary (IOVnodeGetEntitlement) is filled by Apple's AMFI only. The tree is large
 * (sizeof struct ptree): not for the stack. */
enum { ANX_XE_ABSENT = 0, ANX_XE_TRUE, ANX_XE_FALSE, ANX_XE_STRING, ANX_XE_OTHER };
/* the root dict, or -1: the blob does not parse. Then nothing is known, and "no such key" would be a guess in the
 * program's favour: the exec is refused, as on a Mac */
static inline int anx_ents_read(struct ptree *t, const void *x, size_t n) {
    int r = xml_plist(t, x, n);
    return r >= 0 && t->v[r].type == PV_DICT ? r : -1;
}
/* key in the root dict: absent, true, false, a string (*v, *vlen: into the blob or the tree), other */
static inline int anx_ent_get(const struct ptree *t, int root, const char *key, const char **v, uint32_t *vlen) {
    int i = pv_get(t, root, key);
    if (i < 0) return ANX_XE_ABSENT;
    if (t->v[i].type == PV_TRUE) return ANX_XE_TRUE;
    if (t->v[i].type == PV_FALSE) return ANX_XE_FALSE;
    if (t->v[i].type != PV_STRING) return ANX_XE_OTHER;
    *v = (const char *)t->v[i].s, *vlen = (uint32_t)t->v[i].n;
    return ANX_XE_STRING;
}
/* May the profile name a program's entitlements give (n bytes) be used? It has to be a C string that
 * fits call 51's answer. Anything else is refused like a value of a wrong type. */
static inline int anx_ent_name_ok(const char *s, uint32_t n) {
    if (n >= ANX_SA_CTR_MAX) return 0;
    for (uint32_t i = 0; i < n; i++)
        if (!s[i]) return 0;
    return 1;
}

/* What the exec does with a profile name (spec/17 §1.3 b-d). The name: the entitlement
 * com.apple.private.sandbox.profile:macos, else com.apple.private.sandbox.profile (a value that is not a string kills
 * the exec), else the attribute's name when its length is not 0. */
enum {
    ANX_SX_NONE = 0,  /* no name: the child inherits its spawner's sandbox (or autobox), no container */
    ANX_SX_STASH,     /* app-sandboxed (or an iOS app): nothing applied, name + container id kept for call 51 */
    ANX_SX_BUILTIN,   /* a built-in by name is applied */
    ANX_SX_RUNTIME,   /* "uuid:" + 36: a profile registered with call 59 */
    ANX_SX_DEXT,      /* DriverKit (platform 10): not this path */
    ANX_SX_EINVAL,    /* the exec is killed with EINVAL */
};
#define ANX_PLATFORM_IOS 2
#define ANX_PLATFORM_DRIVERKIT 10
struct anx_exec_in {
    const char *ent_name; /* the entitlement's string (macos one first), NULL: none */
    uint32_t ent_len;
    int ent_bad;          /* the entitlement is there but not a string, or none that can be a name */
    const struct anx_spawnattr *sa; /* NULL: no attribute */
    int app_sandbox;      /* com.apple.security.app-sandbox = true */
    int no_sandbox;       /* com.apple.private.security.no-sandbox = true */
    int platform;
};
static inline int anx_exec_decide(const struct anx_exec_in *in, const char **name, uint32_t *nlen) {
    *name = 0, *nlen = 0;
    if (in->ent_bad || (in->ent_name && !anx_ent_name_ok(in->ent_name, in->ent_len))) return ANX_SX_EINVAL;
    if (in->ent_name) {
        *name = in->ent_name, *nlen = in->ent_len;
    } else if (in->sa && in->sa->nlen) {
        *name = in->sa->name, *nlen = in->sa->nlen;
    }
    if (!*name) return ANX_SX_NONE;
    if (in->platform == ANX_PLATFORM_DRIVERKIT) return ANX_SX_DEXT;
    if (in->app_sandbox || (in->platform == ANX_PLATFORM_IOS && !in->no_sandbox)) return ANX_SX_STASH;
    const char *n = *name;
    if (*nlen == 41 && n[0] == 'u' && n[1] == 'u' && n[2] == 'i' && n[3] == 'd' && n[4] == ':') return ANX_SX_RUNTIME;
    char b[ANX_SA_NAME_MAX + 1];
    if (*nlen > ANX_SA_NAME_MAX) return ANX_SX_EINVAL; /* longer than any built-in */
    for (uint32_t i = 0; i < *nlen; i++) b[i] = n[i];
    b[*nlen] = 0;
    return anx_builtin_known(b) ? ANX_SX_BUILTIN : ANX_SX_EINVAL;
}
static inline const char *anx_exec_what(int d) {
    static const char *const w[] = { "no name", "stashed for secinitd", "built-in", "runtime profile", "driverkit", "EINVAL" };
    return d >= 0 && d <= ANX_SX_EINVAL ? w[d] : "?";
}

/* Call 51 (spawnattrs query, spec/17 §2.1): copyin 0x28 bytes. Selector 0 = the stashed profile name, 1 = the container
 * id; other selectors EINVAL. The target by pid + pid version (none: ESRCH). No stash or an empty field: ENODATA.
 * Stricter than 27.3, where any user can read it of every process (tried there): root, the process's own user and
 * programs of the system (secinitd) are answered, everybody else gets EPERM. */
struct anx_call51 {
    uint64_t selector, pid, pidversion, buf /* OUT */, size /* pointer to a u64: in room, out bytes with the NUL */;
};
/* Call 75 (app container register, spec/17 §2.3): copyin 8 bytes, a file descriptor widened to 64 bits */
static inline int anx_call75_fd(int64_t v, int *fd) {
    if (v < -2147483647ll - 1 || v > 2147483647ll) return ANX_EINVAL;
    *fd = (int)v;
    return 0;
}
#endif
