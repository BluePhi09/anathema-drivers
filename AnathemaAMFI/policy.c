/* AnathemaAMFI: answers dyld's launch policy question in place of AppleMobileFileIntegrity.
 *
 * 27.3's AppleMobileFileIntegrity is linked codeless (it does not run on a PC), so no MAC policy named "AMFI"
 * exists. dyld asks one at every exec (amfi_check_dyld_policy_self: __mac_syscall("AMFI", 0x5a, {flags, &out})),
 * and when the call fails it takes every permission as denied: no @executable_path, @loader_path or @rpath, no
 * DYLD_ variables. Apple's own programs load by absolute path, so they start anyway; an ordinary third-party
 * app does not ("security policy does not allow @ path expansion").
 *
 * This registers a policy of that name whose only hook is the policy syscall, and whose only call is 0x5a.
 * It RELAXES A SECURITY CHECK compared with the deny-all the missing AMFI gave, and it is weaker than Apple's:
 * it cannot see entitlements (no AMFI), so a hardened-runtime or platform program never gets the DYLD_
 * variables, where Apple's would allow them to one holding the allow-dyld-environment-variables entitlement.
 *
 * It also answers call 0x5f, the trust cache query Security.framework makes for `anchor apple` (trustcache.c), from
 * the build-time list of cdhashes compiled into this kext (tc_data.c, made by build.sh from the file r273 step 81
 * writes). THIS RELAXES A SECURITY CHECK as well: on a Mac only trust caches Apple signed count, here an unsigned list
 * from our build pipeline decides what passes `anchor apple`.
 *
 * By default (the boot argument anx_tc_platform=0 turns it off) it also marks the same programs as platform binaries in
 * the kernel (vnode_check_signature below), as AMFI does on a Mac for code in Apple's trust caches. THIS RELAXES A
 * SECURITY CHECK: our recompiled and patched system programs, which Apple never signed, become platform code to the
 * kernel and to everything that asks it (Quarantine's xpcproxy check, the keychain's "*" group, ...). It is limited
 * to the cdhashes of the build-time list: no path, name, identifier or signature that merely looks like Apple's
 * counts, nothing added after the build (no user apps, nothing translated later on the PC).
 */
#include <mach/mach_types.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "trustcache.h"
#include "devid.h"

struct proc;
extern int copyin(const user_addr_t uaddr, void *kaddr, size_t len);
extern int copyout(const void *kaddr, user_addr_t udaddr, size_t len);
extern int proc_issetugid(struct proc *p);
extern int csproc_hardened_runtime(struct proc *p);
extern int csproc_get_platform_binary(struct proc *p);
extern int proc_pid(struct proc *p);
extern void proc_name(int pid, char *buf, int size);
extern int printf(const char *, ...);

/* struct mac_policy_conf, the part every xnu has had since 10.5 */
struct anx_policy_conf {
    const char *name, *fullname;
    const char *const *labelnames;
    unsigned int labelname_count;
    const void *ops;
    int loadtime_flags;
    int *field_off;
    int runtime_flags;
    void *list, *data;
};
extern int mac_policy_register(struct anx_policy_conf *conf, unsigned int *handle, void *xd);

/* dyld's flags (dyld's own names, from its open source) */
enum {
    IN_HAS_RESTRICT_SEG = 1 << 1,
    OUT_AT_PATH = 1 << 0, OUT_PATH_VARS = 1 << 1, OUT_CUSTOM_SHARED_CACHE = 1 << 2, OUT_FALLBACK_PATHS = 1 << 3,
    OUT_PRINT_VARS = 1 << 4, OUT_FAILED_LIBRARY_INSERTION = 1 << 5, OUT_LIBRARY_INTERPOSING = 1 << 6,
    OUT_EMBEDDED_VARS = 1 << 7,
};
#define AMFI_SYSCALL_CHECK_DYLD_POLICY_SELF 0x5a
#define ANX_ENOPOLICY 103 /* sys/errno.h hides ENOPOLICY from kexts */

uint64_t anx_dyld_policy(uint64_t in, int setugid, int hardened_or_platform) {
    /* a set-id program or one with a __RESTRICT segment: nothing, as Apple's AMFI answers and as before */
    if (setugid || (in & IN_HAS_RESTRICT_SEG)) return 0;
    /* paths relative to the program itself are no way in from outside: every other program gets them */
    if (hardened_or_platform) return OUT_AT_PATH | OUT_FALLBACK_PATHS;
    return OUT_AT_PATH | OUT_PATH_VARS | OUT_CUSTOM_SHARED_CACHE | OUT_FALLBACK_PATHS | OUT_PRINT_VARS |
           OUT_FAILED_LIBRARY_INSERTION | OUT_LIBRARY_INTERPOSING | OUT_EMBEDDED_VARS;
}

/* kern.anx_dyld_flags, and the boot argument of the same name: -1 (default) is the policy above; any other value
 * is the answer every program gets that is not set-id and has no __RESTRICT segment (0 = the old deny-all). */
static int anx_dyld_flags = -1;
SYSCTL_INT(_kern, OID_AUTO, anx_dyld_flags, CTLFLAG_RW | CTLFLAG_LOCKED, &anx_dyld_flags, 0, "dyld policy answer, -1 = by program");
extern boolean_t PE_parse_boot_argn(const char *arg, void *ptr, int size);

/* the build-time trust cache: tc_data.c (build.sh) holds the list, or room for the installer to put one in; checked
 * once at start */
extern const struct anx_tc_room anx_tc_room;
static struct anx_tc anx_tc;
static int anx_tc_entries, anx_tc_status_code;
static char anx_tc_uuid[37];
static uint64_t anx_tc_hits, anx_tc_misses;
SYSCTL_INT(_kern, OID_AUTO, anx_tc_entries, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_entries, 0, "trust cache entries");
SYSCTL_INT(_kern, OID_AUTO, anx_tc_status, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_status_code, 0, "trust cache load status, 0 = ok");
SYSCTL_STRING(_kern, OID_AUTO, anx_tc_uuid, CTLFLAG_RD | CTLFLAG_LOCKED, anx_tc_uuid, sizeof anx_tc_uuid, "trust cache build uuid");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_hits, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_hits, "call 0x5f answered 1");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_misses, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_misses, "call 0x5f answered 0");

static int anx_copyin(uint64_t u, void *k, size_t n, void *ctx) { return copyin((user_addr_t)u, k, n); }
static int anx_copyout(const void *k, uint64_t u, size_t n, void *ctx) { return copyout(k, (user_addr_t)u, n); }

static void anx_tc_init(void) {
    static const char hx[] = "0123456789ABCDEF";
    int i, j = 0;
    anx_tc_load_slot(&anx_tc, anx_tc_room.slot, anx_tc_room.size);
    anx_tc_entries = (int)anx_tc.count;
    anx_tc_status_code = anx_tc.status;
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) anx_tc_uuid[j++] = '-';
        anx_tc_uuid[j++] = hx[anx_tc.uuid[i] >> 4];
        anx_tc_uuid[j++] = hx[anx_tc.uuid[i] & 15];
    }
    anx_tc_uuid[j] = 0;
    if (anx_tc.status == ANX_TC_OK)
        printf("AnathemaAMFI: trust cache: %u entries, build %s\n", anx_tc.count, anx_tc_uuid);
    else /* fail closed: no entries, call 0x5f answers 0 for everything and no program is marked */
        printf("AnathemaAMFI: no trust cache (%s): no program is marked platform\n", anx_tc_reason(anx_tc.status));
}

static int anx_trust_cache_query(struct proc *p, user_addr_t arg) {
    static int said;
    uint8_t h[ANX_TC_CDHASH];
    int found = 0, e = anx_tc_call95(&anx_tc, arg, anx_copyin, anx_copyout, 0, h, &found);
    if (!e) __atomic_fetch_add(found ? &anx_tc_hits : &anx_tc_misses, 1, __ATOMIC_RELAXED);
    if (said < 24) {
        char name[32] = "";
        said++;
        proc_name(proc_pid(p), name, sizeof name);
        if (e) printf("AnathemaAMFI: call 0x5f from %s: error %d\n", name, e);
        else printf("AnathemaAMFI: call 0x5f from %s: cdhash %02x%02x%02x%02x%02x%02x... %s\n", name, h[0], h[1], h[2], h[3],
                    h[4], h[5], found ? "in the trust cache" : "not in the trust cache");
    }
    return e;
}

static int anx_policy_syscall(struct proc *p, int call, user_addr_t arg) {
    struct { uint64_t in; user_addr_t out; } a;
    uint64_t out;
    int e;
    if (call == ANX_AMFI_CALL_TRUST_CACHE_QUERY) return anx_trust_cache_query(p, arg);
    if (call != AMFI_SYSCALL_CHECK_DYLD_POLICY_SELF) {
        /* every other AMFI call gets what it got while no policy of this name existed (__mac_syscall's
         * ENOPOLICY): the callers are written for that answer */
        static int said;
        if (said < 24) {
            char name[32] = "";
            said++;
            proc_name(proc_pid(p), name, sizeof name);
            printf("AnathemaAMFI: call 0x%x from %s: not answered (ENOPOLICY, as without a policy)\n", call, name);
        }
        return ANX_ENOPOLICY;
    }
    if ((e = copyin(arg, &a, sizeof a))) return e;
    out = anx_dyld_policy(a.in, proc_issetugid(p), csproc_hardened_runtime(p) || csproc_get_platform_binary(p));
    if (out && anx_dyld_flags != -1) out = (uint64_t)(unsigned int)anx_dyld_flags;
    return copyout(&out, a.out, sizeof out);
}

/* struct mac_policy_ops is a table of hook pointers whose slots move between xnu versions. 27.3's __mac_syscall
 * (26C5056a and 26C60, x86_64) finds the policy by name and calls `[ops + 0x3a8](proc, call, arg)`: slot 117,
 * mpo_policy_syscall. (Its two earlier `call [ops + 0x388]` are a check hook it runs on every policy for every
 * policy call: a function there that answers for the wrong hook denies all of them, and nothing starts.)
 * Every other slot stays null (no hook). 512 slots is more than the kernel's table, so no hook lookup of any 27
 * kernel reads past it. */
#define ANX_SLOT_POLICY_SYSCALL (0x3a8 / 8)

/* Kernel platform marking (trust-cleanroom design P4, owner decision D2: behind a boot argument).
 * ubc_cs_blob_add (and ubc_cs_blob_revalidate) call mpo_vnode_check_signature with a copy of the code-signing flags
 * of the blob being attached and take back what the policy leaves there; CS_PLATFORM_BINARY in it makes the blob, and
 * so the process that execs it, a platform binary, and CS_SIGNED (which exec copies to the process) is what lets the
 * kernel's csproc_get_blob / cs_identity_get see that blob at all (xnu-12377 bsd/kern/ubc_subr.c, kern_cs.c,
 * security/mac_vfs.c). The hook writes a fatal description only with an error (0 would panic), for a refusal (this
 * one and the entitlement refusal below), and only adds those bits and CS_HARD | CS_KILL, so a changed copy that keeps
 * the signature dies on its first changed page (anx_devid_attach above adds Developer ID / App Store bits and the
 * category for code it verifies). It refuses
 * one kind of signature only, as a Mac does: Developer ID code holding restricted entitlements that no provisioning
 * profile allows (EPERM and a fatal description, so the exec fails: with the error alone xnu ran it on as unsigned
 * code; with anx_devid_refuse=0 and anx_ent_refuse=0 it runs unverified instead).
 * Slot: 304 (0x980) in xnu-12377's struct mac_policy_ops. 27.3 keeps that layout here: AnathemaSandbox's hooks at
 * the neighbouring slots 303 (vnode_notify_create), 305 (vnode_check_uipc_bind) and 306 (vnode_check_uipc_connect)
 * are called for exactly those operations on 27.3, and this hook sees real blobs (kern.anx_tc_sig_* below). */
struct cs_blob;
extern const uint8_t *csblob_get_cdhash(struct cs_blob *blob);
extern unsigned int csblob_get_flags(struct cs_blob *blob);
extern const char *csblob_get_identity(struct cs_blob *blob);
static int anx_tc_platform;
static uint64_t anx_tc_sig_calls, anx_tc_sig_marked, anx_tc_sig_odd;
SYSCTL_INT(_kern, OID_AUTO, anx_tc_platform, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_platform, 0, "platform marking from the trust cache, boot argument anx_tc_platform");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_sig_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_sig_calls, "vnode_check_signature calls");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_sig_marked, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_sig_marked, "signatures marked platform");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_sig_odd, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_sig_odd, "calls not of the expected shape, left alone");

/* Developer ID and Mac App Store code (devid.c, sec-cleanroom spec 13): when the CMS signs this CodeDirectory under one
 * of Apple's roots, the chain is Developer ID (0x20) or Mac App Store (0x40), the CodeDirectory's team id is the leaf's OU
 * and the entitlements are ones such code holds without a provisioning profile, or that its bundle's profile allows
 * (anx_devid_profile below; then also CS_ENTITLEMENTS_VALIDATED | CS_KILL), the signature gets what AMFI gives it on
 * a Mac: CS_SIGNED (so csops answers its team id and identity), the entitlement
 * bits (CS_KILL, CS_RESTRICT), validation category 6 or 4 (kept by the loader's setter) and, for the App Store, signer
 * type 6. Everything else stays exactly as before: no CS_SIGNED, category NONE, no team id from csops. Only adds bits.
 * The roots are Apple's public ones, fetched and pinned by SHA-256 at build time (build.sh, roots_data.c); a build
 * without them verifies nothing. anx_devid=0 turns it off. */
extern const unsigned char anx_apple_roots[];
extern const unsigned int anx_apple_roots_len;
extern int csblob_set_validation_category(struct cs_blob *blob, unsigned int category);
extern const uint8_t *csblob_get_addr(struct cs_blob *blob);
extern unsigned long csblob_get_size(struct cs_blob *blob);
extern const uint8_t *csblob_get_code_directory(struct cs_blob *blob);
extern void *IOMallocData(unsigned long size);
extern void IOFreeData(void *p, unsigned long size);
static struct anx_roots anx_roots;
static int anx_devid = 1, anx_devid_refuse = 1;
static uint64_t anx_devid_verified, anx_devid_refused, anx_devid_profiled, anx_devid_denied;
SYSCTL_INT(_kern, OID_AUTO, anx_devid, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_devid, 0, "Developer ID / App Store check, boot argument anx_devid");
SYSCTL_QUAD(_kern, OID_AUTO, anx_devid_verified, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_devid_verified, "signatures verified as Developer ID or App Store");
SYSCTL_QUAD(_kern, OID_AUTO, anx_devid_refused, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_devid_refused, "CMS signatures left unverified");
SYSCTL_QUAD(_kern, OID_AUTO, anx_devid_profiled, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_devid_profiled, "Developer ID code whose entitlements a provisioning profile validated");
SYSCTL_QUAD(_kern, OID_AUTO, anx_devid_denied, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_devid_denied, "Developer ID code refused: restricted entitlements no profile allows");

/* Provisioning profiles (sec-cleanroom spec 15). On a Mac amfid asks taskgated-helper, which reads
 * <bundle>/Contents/embedded.provisionprofile, then <bundle>/embedded.provisionprofile, with the bundle being the code's
 * path. Here the kernel reads it, in this hook: the verdict then lives on the cs_blob as a Mac's does (spec 15, 1.8),
 * nothing in userspace has to be trusted or kept running, and our amfid is Apple's (translated), which we do not change.
 * The bundle is the one whose Contents/MacOS holds the executable; anything else has no profile. The read uses the
 * kernel's context with IO_NOAUTH, so the exec'ing process's sandbox does not decide whether its profile is seen.
 * Installed profiles (ConfigurationProfiles' flag file) are not looked at: the device has no profile store. */
struct vnode;
struct vfs_context;
struct ucred;
extern int vn_getpath(struct vnode *vp, char *pathbuf, int *len);
extern int vnode_lookup(const char *path, int flags, struct vnode **vpp, struct vfs_context *ctx);
extern int vnode_put(struct vnode *vp);
extern int vnode_isreg(struct vnode *vp);
extern struct vfs_context *vfs_context_kernel(void);
extern struct ucred *vfs_context_ucred(struct vfs_context *ctx);
extern struct proc *vfs_context_proc(struct vfs_context *ctx);
extern int vn_rdwr(int rw, struct vnode *vp, char *base, int len, long long offset, int segflg, int ioflg,
                   struct ucred *cred, int *aresid, struct proc *p);
extern void clock_get_calendar_microtime(unsigned long *secs, unsigned int *microsecs);
#define ANX_UIO_READ 0
#define ANX_UIO_SYSSPACE 2
#define ANX_IO_NOAUTH 0x8000
#define ANX_PATH_MAX 1024
#define ANX_PROFILE_MAX (256 * 1024)

/* the whole regular file at path into buf (at most max bytes; a bigger one is refused), or 0 */
static size_t anx_read_file(const char *path, char *buf, size_t max) {
    struct vfs_context *ctx = vfs_context_kernel();
    struct vnode *vp;
    int resid = 0, e;
    if (vnode_lookup(path, 0, &vp, ctx)) return 0;
    e = !vnode_isreg(vp) || vn_rdwr(ANX_UIO_READ, vp, buf, (int)max, 0, ANX_UIO_SYSSPACE, ANX_IO_NOAUTH,
                                    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
    vnode_put(vp);
    return e || resid <= 0 ? 0 : max - (size_t)resid;
}

/* judges the code by its bundle's profile: r is anx_devid_check's result with want_profile set */
static void anx_devid_profile(struct vnode *vp, struct cs_blob *blob, void *w, struct anx_devid_result *r) {
    static const char *const where[] = {"Contents/embedded.provisionprofile", "embedded.provisionprofile"};
    struct anx_devid_profile pf = {0, 0, 0, 0};
    unsigned long secs = 0;
    unsigned int usecs = 0;
    char *path = IOMallocData(ANX_PATH_MAX), *buf = 0;
    int len = ANX_PATH_MAX, i, cut = -1, tried = 0;
    clock_get_calendar_microtime(&secs, &usecs);
    pf.now = (int64_t)secs;
    if (path && vp && !vn_getpath(vp, path, &len)) {
        /* .../X.app/Contents/MacOS/exe -> .../X.app/ (the last such, with no / in exe) */
        static const char mac[] = "/Contents/MacOS/";
        int n = 0, k;
        while (n < ANX_PATH_MAX && path[n]) n++;
        for (k = n - (int)sizeof mac + 1; k >= 0 && cut < 0; k--) {
            int j, m = 1;
            for (j = 0; mac[j] && m; j++) m = path[k + j] == mac[j];
            if (m) {
                for (j = k + (int)sizeof mac - 1; j < n && path[j] != '/'; j++) {}
                if (j == n && k + (int)sizeof mac - 1 < n) cut = k + 1;
                else break; /* a deeper path: not the bundle's executable */
            }
        }
    }
    if (cut > 0 && (buf = IOMallocData(ANX_PROFILE_MAX))) {
        for (i = 0; i < 2; i++) {
            const char *s = where[i];
            int k = cut, j;
            for (j = 0; s[j] && k < ANX_PATH_MAX - 1; j++) path[k++] = s[j];
            if (s[j]) break;
            path[k] = 0;
            size_t got = anx_read_file(path, buf, ANX_PROFILE_MAX);
            if (!got) continue;
            pf.data = (const uint8_t *)buf, pf.len = got, tried = 1;
            anx_devid_check_profile(csblob_get_addr(blob), csblob_get_size(blob), csblob_get_code_directory(blob),
                                    &anx_roots, w, &pf, r);
            /* a profile refused for what it is lets the next place be looked at (spec 15, 1.3) */
            if (r->profile >= ANX_PF_LEAF || r->profile == ANX_PF_OK) break;
        }
    }
    if (!tried) {
        pf.data = 0, pf.len = 0;
        anx_devid_check_profile(csblob_get_addr(blob), csblob_get_size(blob), csblob_get_code_directory(blob), &anx_roots,
                                w, &pf, r);
    }
    if (buf) IOFreeData(buf, ANX_PROFILE_MAX);
    if (path) IOFreeData(path, ANX_PATH_MAX);
}

/* A refusal has to stop the exec, not only the signature: the hook's fatal description (devid.h, anx_devid_exec_verdict
 * says why). The kernel frees it with kfree_data(desc, len) (security/mac_vfs.c), so it is allocated with kalloc_data,
 * as AMFI's is, and it must come with an error (with 0 the kernel panics). Without memory for it only the signature is
 * refused and the program runs on as unsigned code (no CS_SIGNED, no entitlements). */
extern void *kalloc_data_external(unsigned long size, int flags);
#define ANX_Z_WAITOK_ZERO 0x4

static void anx_fatal(char **desc, size_t *desc_len, const char *text) {
    size_t n = 0;
    char *d;
    if (!desc || !desc_len || *desc_len || !text[0]) return;
    while (text[n]) n++;
    if (!(d = kalloc_data_external(n + 1, ANX_Z_WAITOK_ZERO))) return;
    for (size_t i = 0; i <= n; i++) d[i] = text[i];
    *desc = d, *desc_len = n + 1;
}

/* 0, or EPERM (with a fatal description) when a Mac would refuse the exec (Developer ID code whose restricted
 * entitlements no profile allows); ENOMEM (also fatal) when there is no memory to check what could be Developer ID */
static int anx_devid_attach(struct vnode *vp, struct cs_blob *blob, unsigned int *cs_flags, unsigned int *signer_type,
                            char **fatal_desc, size_t *fatal_desc_len, int *kind) {
    static int said;
    const uint8_t *sb = csblob_get_addr(blob);
    unsigned long n = csblob_get_size(blob), wn = anx_devid_work_size();
    struct anx_devid_result r;
    char why[ANX_REFUSAL_MAX];
    const char *id;
    void *w;
    int e;
    if (!anx_devid || !anx_roots.count || !anx_devid_has_cms(sb, n)) return 0;
    /* no memory for the check: anx_devid_oom_verdict (refuses Apple-chained CMS only); anx_devid_refuse=0 runs both */
    if (!(w = IOMallocData(wn))) {
        id = csblob_get_identity(blob);
        e = anx_devid_oom_verdict(sb, n, anx_devid_refuse, id, why, sizeof why);
        if (e) __atomic_fetch_add(&anx_devid_denied, 1, __ATOMIC_RELAXED);
        printf("AnathemaAMFI: CMS signature %s: no memory to verify it%s\n", id ? id : "(no identifier)",
               e ? ", EXEC REFUSED" : ", runs unverified");
        if (e) anx_fatal(fatal_desc, fatal_desc_len, why);
        return e ? ENOMEM : 0;
    }
    anx_devid_check(sb, n, csblob_get_code_directory(blob), &anx_roots, w, &r);
    if (r.want_profile) anx_devid_profile(vp, blob, w, &r);
    IOFreeData(w, wn);
    id = csblob_get_identity(blob);
    *kind = r.kind;
    if (r.kind != ANX_DEVID_NONE) {
        *cs_flags |= r.cs_add;
        if (r.signer_type && signer_type) *signer_type = r.signer_type;
        csblob_set_validation_category(blob, r.category);
        __atomic_fetch_add(&anx_devid_verified, 1, __ATOMIC_RELAXED);
        if (r.cs_add & ANX_DV_CS_ENTITLEMENTS_VALIDATED) __atomic_fetch_add(&anx_devid_profiled, 1, __ATOMIC_RELAXED);
    } else
        __atomic_fetch_add(&anx_devid_refused, 1, __ATOMIC_RELAXED);
    if (said < 48 || (r.refuse && anx_devid_refuse)) {
        said++;
        printf("AnathemaAMFI: %s %s: %s%s%s, team %s, category %u, adds %x%s%s%s\n", r.kind == ANX_DEVID_APP_STORE ? "App Store" :
               r.kind ? "Developer ID" : "CMS signature", id ? id : "(no identifier)", anx_devid_reason(r.status),
               r.key[0] ? " " : "", r.key, r.team[0] ? r.team : "-", r.category, r.cs_add,
               r.want_profile ? ", provisioning profile: " : "", r.want_profile ? anx_pf_reason(r.profile) : "",
               r.refuse ? (anx_devid_refuse ? ", EXEC REFUSED" : ", would be refused (anx_devid_refuse=0)") : "");
    }
    if (!(e = anx_devid_exec_verdict(&r, anx_devid_refuse, id, why, sizeof why))) return 0;
    __atomic_fetch_add(&anx_devid_denied, 1, __ATOMIC_RELAXED);
    anx_fatal(fatal_desc, fatal_desc_len, why);
    return EPERM;
}

/* Restricted entitlements on code that is not platform code (devid.h, anx_ents_check): the exec is refused, as AMFI on a
 * Mac kills a program that claims one its signature does not allow (spec 13, 3.1). Every signature that is not in the
 * trust cache is judged. Platform-only keys: refused whatever kind it is (ad hoc, linker-signed, self-signed, Developer
 * ID, App Store), only Apple's own code may hold these, and here that is the trust cache. Other restricted keys (any
 * AMFI does not list as open): refused unless the signature
 * verifies as App Store code or as Developer ID code whose profile allows them (anx_devid_attach).
 * Tools Apple ships outside the system (Xcode, the Command Line Tools: lldb's debugserver has com.apple.private.cs.debugger)
 * are in no list: Apple's own signature, checked up to an Apple root, allows them both kinds of keys (anx_apple_tool). They
 * run, but are not marked as platform code, so amfi_rules.c still withholds the families it gates. An OS's own program with
 * such a signature that the list lacks (an old version, say) is refused.
 * Only while the mark is on (anx_rules_platform_mark: anx_tc_platform not off and a list whose checksum held): without
 * it no program is platform and Apple's own daemons, which hold these keys, would be refused too. THIS TIGHTENS A CHECK:
 * such a program used to run and hold what it declared. anx_ent_refuse=0 logs instead of refusing. */
extern int anx_rules_platform_mark;
static int anx_ent_refuse = 1;
static uint64_t anx_ent_refused;
SYSCTL_INT(_kern, OID_AUTO, anx_ent_refuse, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_ent_refuse, 0, "refuse non-platform code claiming restricted entitlements its signature does not allow, boot argument anx_ent_refuse");
SYSCTL_QUAD(_kern, OID_AUTO, anx_ent_refused, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_ent_refused, "execs refused for restricted entitlements");

/* The refusal stops the exec with a fatal description, as #269's Developer ID refusal does (anx_fatal above; devid.h
 * anx_devid_exec_verdict says why the error alone would let it run on as unsigned code). `what` ends in a space when a
 * key follows it. */
static int anx_ents_refusal(struct vnode *vp, struct cs_blob *blob, const char *what, const char *key, int err,
                            char **fatal_desc, size_t *fatal_desc_len) {
    static int said;
    const char *id = csblob_get_identity(blob);
    char why[ANX_REFUSAL_MAX], *path;
    int len = ANX_PATH_MAX;
    __atomic_fetch_add(&anx_ent_refused, 1, __ATOMIC_RELAXED);
    if (said < 64) {
        said++;
        path = IOMallocData(ANX_PATH_MAX);
        if (path && (!vp || vn_getpath(vp, path, &len))) path[0] = 0;
        printf("AnathemaAMFI: %s (%s): not platform code, %s%s: %s\n", id ? id : "(no identifier)",
               path && path[0] ? path : "?", what, key, anx_ent_refuse ? "EXEC REFUSED" : "would be refused (anx_ent_refuse=0)");
        if (path) IOFreeData(path, ANX_PATH_MAX);
    }
    if (!anx_ent_refuse) return 0;
    anx_refusal_text(why, sizeof why, id, what, key);
    anx_fatal(fatal_desc, fatal_desc_len, why);
    return err;
}

/* Xcode's and the Command Line Tools' programs: Apple's signature on code that is not part of an OS (devid.h, apple_tool) */
static int anx_apple_tool(struct cs_blob *blob, void *w) {
    const uint8_t *sb = csblob_get_addr(blob);
    unsigned long n = csblob_get_size(blob);
    struct anx_devid_result r;
    if (!anx_devid || !anx_roots.count || !anx_devid_has_cms(sb, n)) return 0;
    anx_devid_check(sb, n, csblob_get_code_directory(blob), &anx_roots, w, &r);
    return r.apple_tool;
}

/* What code outside the trust cache may do: refused here, or judged by its certificate, or left as it is. */
static int anx_other_code_attach(struct vnode *vp, struct cs_blob *blob, unsigned int *cs_flags, unsigned int *signer_type,
                                 char **fatal_desc, size_t *fatal_desc_len) {
    const uint8_t *sb = csblob_get_addr(blob);
    unsigned long n = csblob_get_size(blob), wn = anx_devid_work_size();
    int v = ANX_DV_OK, e, kind = ANX_DEVID_NONE;
    char key[64] = "";
    void *w;
    if (anx_rules_platform_mark && anx_devid_has_ents(sb, n)) {
        /* no memory to read them: code that declares entitlements does not run with ones nobody judged */
        v = (w = IOMallocData(wn)) ? anx_ents_check(sb, n, w, key) : -1;
        if ((v == ANX_DV_ENT_PLATFORM || v == ANX_DV_ENT_PROFILE) && anx_apple_tool(blob, w)) v = ANX_DV_OK;
        if (w) IOFreeData(w, wn);
        if (v < 0)
            e = anx_ents_refusal(vp, blob, "no memory to read its entitlements", "", ENOMEM, fatal_desc, fatal_desc_len);
        else if (v == ANX_DV_ENT_PLATFORM)
            e = anx_ents_refusal(vp, blob, "claims the platform-only entitlement ", key, EPERM, fatal_desc, fatal_desc_len);
        else if (v != ANX_DV_OK && v != ANX_DV_ENT_PROFILE)
            e = anx_ents_refusal(vp, blob, anx_devid_reason(v), "", EPERM, fatal_desc, fatal_desc_len);
        else
            e = 0;
        if (e) return e;
    }
    e = anx_devid_attach(vp, blob, cs_flags, signer_type, fatal_desc, fatal_desc_len, &kind);
    if (e || v != ANX_DV_ENT_PROFILE || kind != ANX_DEVID_NONE) return e;
    /* the certificate check is off or has no roots (a build or a boot argument says so): then nobody can tell Developer ID
     * code from a certificate somebody made, and refusing would stop every signed app that holds such a key */
    if ((!anx_devid || !anx_roots.count) && anx_devid_has_cms(sb, n)) return 0;
    return anx_ents_refusal(vp, blob, "claims the restricted entitlement ", key, EPERM, fatal_desc, fatal_desc_len);
}

static int anx_vnode_check_signature(void *vp, void *label, int cpu_type, struct cs_blob *blob, unsigned int *cs_flags,
                                     unsigned int *signer_type, int flags, unsigned int platform, char **fatal_desc,
                                     size_t *fatal_desc_len) {
    static int said, said_odd;
    const uint8_t *h;
    uint32_t f;
    __atomic_fetch_add(&anx_tc_sig_calls, 1, __ATOMIC_RELAXED);
    /* both callers start *cs_flags as a copy of the blob's flags: if that does not hold, the arguments are not where
     * this expects them (another kernel's hook order) and nothing is touched */
    if (!blob || !cs_flags || (cpu_type != ANX_CPU_TYPE_X86_64 && cpu_type != ANX_CPU_TYPE_ANY) ||
        *cs_flags != csblob_get_flags(blob)) {
        __atomic_fetch_add(&anx_tc_sig_odd, 1, __ATOMIC_RELAXED);
        if (said_odd < 4) {
            said_odd++;
            printf("AnathemaAMFI: vnode_check_signature: unexpected call (cpu type %x), left alone\n", cpu_type);
        }
        return 0;
    }
    h = csblob_get_cdhash(blob);
    f = *cs_flags;
    if (!anx_tc_platform_mark(&anx_tc, cpu_type, h, &f)) {
        return anx_other_code_attach((struct vnode *)vp, blob, cs_flags, signer_type, fatal_desc, fatal_desc_len);
    }
    *cs_flags = f;
    __atomic_fetch_add(&anx_tc_sig_marked, 1, __ATOMIC_RELAXED);
    if (said < 16) {
        const char *id = csblob_get_identity(blob);
        said++;
        printf("AnathemaAMFI: platform binary by trust cache: %s, cdhash %02x%02x%02x%02x%02x%02x... flags %x\n",
               id ? id : "(no identifier)", h[0], h[1], h[2], h[3], h[4], h[5], f);
    }
    return 0;
}
#define ANX_SLOT_VNODE_CHECK_SIGNATURE (0x980 / 8)

/* Two tables, chosen once before registering: with anx_tc_platform=0 the signature hook is not even installed.
 * The two open hooks are screen.cpp's: slots 201 and 317 in the published mac_policy.h, whose order gives 27.3's slots 117, 122 and 304 too. */
#define ANX_SLOT_IOKIT_CHECK_OPEN_SERVICE (0x648 / 8)
#define ANX_SLOT_IOKIT_CHECK_OPEN (0x9e8 / 8)
extern int anx_screen_check_open_service(void *cred, void *service, unsigned int type), anx_screen_check_open(void *cred, void *client, unsigned int type);
static const void *const anx_ops[512] = {
    [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_policy_syscall,
    [ANX_SLOT_IOKIT_CHECK_OPEN_SERVICE] = (const void *)anx_screen_check_open_service,
    [ANX_SLOT_IOKIT_CHECK_OPEN] = (const void *)anx_screen_check_open,
};
static const void *const anx_ops_platform[512] = {
    [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_policy_syscall,
    [ANX_SLOT_IOKIT_CHECK_OPEN_SERVICE] = (const void *)anx_screen_check_open_service,
    [ANX_SLOT_IOKIT_CHECK_OPEN] = (const void *)anx_screen_check_open,
    [ANX_SLOT_VNODE_CHECK_SIGNATURE] = (const void *)anx_vnode_check_signature,
};
static struct anx_policy_conf anx_conf = { "AMFI", "Anathema dyld policy and trust cache (AMFI stand-in)", 0, 0, anx_ops, 0, 0, 0, 0, 0 };
static unsigned int anx_handle;

/* mac_policy_register sleeps while any thread is inside a hook of an already loaded policy, so it runs on its
 * own thread: driver matching never waits on it. launchd does, in xcp3 (launchd_wait.c, anx_launchd_go). */
extern kern_return_t kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *out);
extern void thread_deallocate(thread_t t);

extern void anx_launchd_go(void); /* launchd_wait.c */
extern void anx_screen_expect_policy(void), anx_screen_policy(int error); /* screen.cpp: it has another way to refuse if this fails */

static void anx_register_thread(void *arg, int wr) {
    int e = mac_policy_register(&anx_conf, &anx_handle, 0);
    printf("AnathemaAMFI: dyld policy and trust cache \"AMFI\" %s (%d): relaxes the deny-all a missing AMFI gives\n",
           e ? "not registered" : "registered", e);
    /* before launchd is let go on */
    anx_screen_policy(e);
    anx_launchd_go();
}

extern int anx_amfi_take_over(void);
extern int anx_rules_platform_mark;

int anx_amfi_register(void) {
    thread_t t;
    PE_parse_boot_argn("anx_dyld_flags", &anx_dyld_flags, sizeof anx_dyld_flags);
    sysctl_register_oid(&sysctl__kern_anx_dyld_flags);
    /* before the policy exists: no query is ever answered from a table that was not checked */
    anx_tc_init();
    sysctl_register_oid(&sysctl__kern_anx_tc_entries);
    sysctl_register_oid(&sysctl__kern_anx_tc_status);
    sysctl_register_oid(&sysctl__kern_anx_tc_uuid);
    sysctl_register_oid(&sysctl__kern_anx_tc_hits);
    sysctl_register_oid(&sysctl__kern_anx_tc_misses);
    {
        int v = 0, found = PE_parse_boot_argn("anx_tc_platform", &v, sizeof v);
        anx_tc_platform = anx_tc_platform_on(found, v);
    }
    if (anx_tc_platform) {
        anx_conf.ops = anx_ops_platform;
        printf("AnathemaAMFI: programs in the trust cache (%u entries) are marked platform binaries (anx_tc_platform=0 "
               "turns it off); relaxes a security check\n", anx_tc.count);
    } else
        printf("AnathemaAMFI: anx_tc_platform=0: no platform marking\n");
    /* the AMFI interface's answers (amfi_rules.c), before any program runs: the category and team id rules follow the
     * mark; with no list loaded nothing is marked, so they keep every signature as it is, as with the mark off */
    anx_rules_platform_mark = anx_tc_platform && anx_tc.count > 0;
    anx_amfi_take_over();
    {
        int v = 1;
        PE_parse_boot_argn("anx_devid", &v, sizeof v);
        anx_devid = v != 0;
        v = 1;
        PE_parse_boot_argn("anx_devid_refuse", &v, sizeof v);
        anx_devid_refuse = v != 0;
        if (anx_roots_load(&anx_roots, anx_apple_roots, anx_apple_roots_len) < 0 || !anx_roots.count)
            printf("AnathemaAMFI: no Apple roots built in: Developer ID and App Store code stays unverified\n");
        else if (!anx_tc_platform)
            printf("AnathemaAMFI: anx_tc_platform=0: Developer ID and App Store code stays unverified\n");
        else
            printf("AnathemaAMFI: Developer ID / App Store check %s, %d Apple roots (anx_devid=0 turns it off)\n",
                   anx_devid ? "on" : "off", anx_roots.count);
    }
    {
        int v = 1;
        PE_parse_boot_argn("anx_ent_refuse", &v, sizeof v);
        anx_ent_refuse = v != 0;
        if (anx_rules_platform_mark)
            printf("AnathemaAMFI: code outside the trust cache claiming restricted entitlements is %s (anx_ent_refuse)\n",
                   anx_ent_refuse ? "refused at exec" : "only logged");
        else
            printf("AnathemaAMFI: no platform mark: restricted entitlements are not checked at exec\n");
    }
    sysctl_register_oid(&sysctl__kern_anx_ent_refuse);
    sysctl_register_oid(&sysctl__kern_anx_ent_refused);
    sysctl_register_oid(&sysctl__kern_anx_devid);
    sysctl_register_oid(&sysctl__kern_anx_devid_verified);
    sysctl_register_oid(&sysctl__kern_anx_devid_refused);
    sysctl_register_oid(&sysctl__kern_anx_devid_profiled);
    sysctl_register_oid(&sysctl__kern_anx_devid_denied);
    sysctl_register_oid(&sysctl__kern_anx_tc_platform);
    sysctl_register_oid(&sysctl__kern_anx_tc_sig_calls);
    sysctl_register_oid(&sysctl__kern_anx_tc_sig_marked);
    sysctl_register_oid(&sysctl__kern_anx_tc_sig_odd);
    anx_screen_expect_policy();
    kern_return_t kr = kernel_thread_start(anx_register_thread, 0, &t);
    if (kr == KERN_SUCCESS) thread_deallocate(t);
    else anx_screen_policy(kr);
    return kr;
}
