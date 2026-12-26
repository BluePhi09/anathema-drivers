/* AnathemaSandbox: our own (MIT) "Sandbox" MAC policy, bundle id com.apple.security.sandbox, so Apple's real x86_64
 * Quarantine.kext can link and load (27.3's KDK has Sandbox.kext for arm64 only). Written from the clean room's spec
 * (sec-cleanroom spec/01, 03) and public xnu; no Apple code.
 *
 * Step 1 of the plan (spec/DECISIONS.md): it REPLACES A SECURITY STAND-IN (xcp3's "Sandbox" policy in
 * tools/xcp/loadkexts.c) and answers exactly what that stand-in answered, so nothing is looser than before:
 *  - nothing is enforced; no profile is applied (calls 0 and 1 only record that the process asked for one);
 *  - sandbox_check (call 2) with no operation says "sandboxed" for a process that asked for a profile or carries an
 *    embedded profile entitlement, and allows every operation;
 *  - with the evaluator off, 5 and 6 (extension issue / consume) hand out placeholders (with it on they are real, ext.h);
 *    the numbers the real dispatcher has no handler for are ENOTSUP as there (spec/05 Q5), every other number 0;
 *  - security.mac.sandbox.sentinel holds the same string.
 * Containers are real (spec/10): a process that entered a sandbox stays recorded with its fork children until it exits
 * (procs.h); its container path comes with the profile in call 0 (from secinitd, through libsecinit) or from call 66
 * (containermanagerd only: com.apple.private.security.container-manager);
 * call 4 reads the path back (root, the same user, or com.apple.private.sandbox.container-query.all-users; ENOTSUP when
 * there is none) and call 67 tells a process whether it has one. The container is not a wall yet: without the profile
 * evaluator nothing stops a process from reaching files outside it.
 * Profiles are evaluated (spec/14, phase 1; sbeval.h): call 0's compiled profile is parsed and kept per process (the
 * same bytes again = 0; a second, different one is EPERM when enforcing), and the file hooks (open, create, unlink,
 * rename, exec, truncate) and call 2's queries (mach-lookup, preferences, notifications: the daemons that own them
 * ask) ask the process's profile. THIS TIGHTENS CHECKS, but by default only in words: REPORT-ONLY, a denial is logged
 * ("would deny", sysctl security.mac.sandbox.denies) and allowed. Boot args: ansb_enforce=1 returns the denials
 * (ansb_enforce_proc=NAME[,NAME...]: only for processes of these names); programs that test their own sandbox and exit without it
 * (siriactionsd, calls.h anx_self_checker) are enforced from the start, ansb_enforce_self=0 leaves them in report mode;
 * ansb_eval=0 turns the evaluator off (the behaviour before it); ansb_off=1 also leaves out every hook, for a PC that does
 * not start (NO PROTECTION, see anx_ops_off). There is no platform profile and no built-in profile (both live inside Apple's Sandbox.kext; README.md).
 * Call 21 (many files at once, for search hits; bulk.h) answers as opening the file would: by the target's profile where
 * it is enforced, "allowed" where nothing is. It does not know the places a Mac closes to programs without Full Disk Access.
 * Everything it answers without implementing it is logged (unimpl.c): the syscall calls, the MAC hooks it registers
 * logging stubs for (hooks.h; each returns 0, what the kernel computes when no policy has the hook) and the five
 * functions Quarantine imports (real signatures, spec/05 Q1/Q2; the responsibility label carries Quarantine's
 * persistent identifier). `sysctl security.mac.sandbox.unimpl` dumps the log.
 *
 * Real Sandbox's start first calls AMFI's amfi_register_mac_policy. Here AMFI is linked codeless and AnathemaAMFI
 * holds the "AMFI" name, so the call is built only with -DANX_SBX_REAL_AMFI (with AMFI as a library in Info.plist),
 * for when the real AMFI runs. */
#include <mach/mach_types.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <kern/locks.h>
#include <sys/kauth.h>
#include <sys/vnode.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include "unimpl.h"
#include "calls.h"
#include "bulk.h"
#include "sbops.h"

struct proc;
struct vnode;
extern int copyin(const user_addr_t uaddr, void *kaddr, size_t len);
extern int copyout(const void *kaddr, user_addr_t udaddr, size_t len);
extern int copyinstr(const user_addr_t uaddr, void *kaddr, size_t len, size_t *done);
extern struct proc *proc_find(int pid);
extern int proc_rele(struct proc *p);
extern int proc_pid(struct proc *p);
extern int proc_selfpid(void);
extern void proc_selfname(char *buf, int size);
extern uint64_t proc_uniqueid(struct proc *p);
extern int proc_pidversion(struct proc *p);
extern int proc_exiting(struct proc *p);
extern int proc_issignal(int pid, sigset_t mask);
extern int vfs_getbyid(fsid_t *fsid, ino64_t ino, vnode_t *vpp, vfs_context_t ctx);
extern int vn_getpath_fsenter(struct vnode *vp, char *pathbuf, int *len);
extern struct proc *current_proc(void);
extern int proc_suser(struct proc *p);
extern kauth_cred_t kauth_cred_proc_ref(struct proc *p);
extern void kauth_cred_unref(kauth_cred_t *cred);
extern uid_t kauth_cred_getuid(kauth_cred_t cred);
extern boolean_t IOTaskHasEntitlement(task_t task, const char *entitlement);
extern void *IOMallocZero_external(vm_size_t size);
extern void IOFree(void *ptr, vm_size_t size);
extern task_t proc_task(struct proc *p);
extern char *IOTaskGetEntitlement(task_t task, const char *entitlement);
extern void kfree_data_external(void *ptr, vm_size_t size);
extern void *IOMallocZeroData_external(vm_size_t size);
extern void *IOMallocData_external(vm_size_t size);
extern void IOFreeData(void *ptr, vm_size_t size);
extern uint64_t mach_absolute_time(void);
extern int printf(const char *, ...);
extern void kprintf(const char *, ...);
extern void panic(const char *, ...) __attribute__((noreturn));
extern void IOSleep(unsigned ms);
extern int switch_to_video_console(void); /* xnu osfmk/console/serial_console.c; no KPI, the linker takes it from the kernel */
/* A log line that a user's program can cause as often as it likes is written ANX_SAY times per start, then no more: each
 * place counts for itself. */
#define ANX_SAY 1000
static inline int anx_left(int *left) { return __atomic_load_n(left, __ATOMIC_RELAXED) > 0 && __atomic_fetch_sub(left, 1, __ATOMIC_RELAXED) > 0; }
#define anx_say(f, ...) do { static int left_ = ANX_SAY; if (anx_left(&left_)) f(__VA_ARGS__); } while (0)
extern boolean_t PE_parse_boot_argn(const char *arg, void *ptr, int size);
extern unsigned long strlen(const char *);
/* for the filters (spec/14 appendix F; public xnu-12377 headers, exported in Private / BSDKernel / Unsupported) */
extern int utf8_normalizeOptCaseFoldToUTF8ForPath(const char *str, size_t str_len, bool case_sens, char *ustr,
                                                  size_t ustr_size, size_t *ustr_len);
extern uint32_t cs_entitlement_flags(struct proc *p);
extern int cs_restricted(struct proc *p);
extern int proc_isinitproc(struct proc *p);
extern int csproc_get_platform_binary(struct proc *p);
extern boolean_t proc_is_translated(struct proc *p);
extern bool proc_is_rsr(struct proc *p);
extern const char *cs_identity_get(struct proc *p);
extern struct vnode *proc_getexecutablevnode(struct proc *p);
extern boolean_t vnode_is_rsr(struct vnode *vp);
extern int csr_check(uint32_t mask);
extern bool developer_mode_state(void);
extern bool research_mode_state(void);
extern bool extended_research_mode_state(void);
extern int restricted_execution_mode_state(void);
extern int vnode_getfromfd(vfs_context_t ctx, int fd, struct vnode **vpp);
extern void read_random(void *buffer, unsigned int numBytes);
struct cs_blob;
struct fileglob;
extern struct vnode *fg_get_vnode(struct fileglob *fg); /* NULL: not a file (a socket, shared memory) */
extern struct cs_blob *csvnode_get_blob(struct vnode *vp, off_t offset);
extern int csblob_get_entitlements(struct cs_blob *csblob, void **out_start, size_t *out_length);
extern unsigned int csblob_get_size(struct cs_blob *csblob);
extern off_t proc_getexecutableoffset(struct proc *p);
extern char *proc_best_name(struct proc *p);
extern int copyoutstr(const void *from, user_addr_t to, size_t maxlen, size_t *lencopied);

/* struct mac_policy_conf, the part every xnu has had since 10.5 (as AnathemaAMFI's policy.c) */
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

/* ---- the log ---- */
static struct anx_log anx_L;
static lck_spin_t *anx_lock;

/* a process name as proc_selfname gives it (p_name, 2 * MAXCOMLEN + 1). The name decides who is enforced, so it is never
 * cut; the log's column is shorter */
#define ANX_WHO 33

static uint64_t anx_now(void) { return mach_absolute_time() / 1000000000ull; /* x86 timebase is 1 ns */ }

/* Records one unimplemented answer whose key was not seen yet; prints it (rate-limited) when new. */
static void anx_new(uint64_t key, int kind, int id, const char *who, const char *what, const char *args, int answer,
                    const char *ans) {
    if (!anx_lock) return;
    lck_spin_lock(anx_lock);
    int print = anx_log_add(&anx_L, key, kind, id, who, proc_selfpid(), what, args, answer, ans, anx_now());
    lck_spin_unlock(anx_lock);
    if (print) {
        /* printf reaches the kernel log (dmesg, log show); after early boot only kprintf still reaches the serial
         * port, and only where the boot-args ask for it (debug & 0x8, our test machines) */
        printf("AnathemaSandbox: unimplemented %s %s from %d %s -> %s%s%s\n", anx_kind_name(kind), what, proc_selfpid(),
               who, ans, args[0] ? " | " : "", args);
        kprintf("AnathemaSandbox: unimplemented %s %s from %d %s -> %s%s%s\n", anx_kind_name(kind), what,
                proc_selfpid(), who, ans, args[0] ? " | " : "", args);
    }
}

static void anx_note(int kind, int id, uint64_t sub, const char *what, const char *args, int answer, const char *ans) {
    char who[ANX_WHO];
    proc_selfname(who, sizeof who);
    uint64_t key = anx_log_key(who, kind, id, sub);
    if (!anx_log_seen(&anx_L, key) && !anx_log_full(&anx_L, kind)) anx_new(key, kind, id, who, what, args, answer, ans);
}

/* appends " name=value" pieces to a summary */
static size_t anx_cat(char *b, size_t cap, size_t at, const char *s) { return at + anx_strlcpy(b + at, s, cap - at); }

/* ---- MAC hooks: logging stubs (hooks.h) ---- */
static void anx_hook_args(const char *desc, const uint64_t *a, char *out, size_t cap) {
    char t[64];
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; desc[i] && i < 6 && at + 8 < cap; i++) {
        t[0] = 0;
        switch (desc[i]) {
        case 'v': {
            int len = sizeof t;
            if (!a[i] || vn_getpath((struct vnode *)a[i], t, &len)) anx_strlcpy(t, a[i] ? "?" : "-", sizeof t);
            /* keep the end of a long path: that is the part that tells files apart */
            size_t n = strlen(t);
            if (n > 40) anx_strlcpy(t, t + n - 40, sizeof t);
            break;
        }
        case 'p':
            anx_fmt_i(t, sizeof t, a[i] ? proc_pid((struct proc *)a[i]) : -1);
            break;
        case 'i':
            anx_fmt_x(t, sizeof t, a[i]);
            break;
        case 's':
            anx_strlcpy(t, a[i] ? (const char *)a[i] : "-", 32);
            break;
        default: continue;
        }
        if (at) at = anx_cat(out, cap, at, " ");
        at = anx_cat(out, cap, at, t);
    }
}

static int anx_hook(int slot, const char *name, const char *desc, const uint64_t *a) {
    char who[ANX_WHO], args[72];
    proc_selfname(who, sizeof who);
    uint64_t key = anx_log_key(who, ANX_HOOK, slot, 0);
    if (anx_log_seen(&anx_L, key) || anx_log_full(&anx_L, ANX_HOOK)) return 0;
    anx_hook_args(desc, a, args, sizeof args);
    anx_new(key, ANX_HOOK, slot, who, name, args, 0, "0 allow (no profile)");
    return 0;
}

/* One stub per hook: it takes the six register arguments (the rest of a longer hook's are on the caller's stack,
 * untouched) and returns 0. A void hook ignores the return value. */
#define H(slot, name, desc)                                                                                 \
    static int anx_h_##name(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) { \
        uint64_t a[6] = { a0, a1, a2, a3, a4, a5 };                                                         \
        return anx_hook(slot, #name, desc, a);                                                              \
    }
#include "hooks.h"
#undef H

/* ---- __mac_syscall("Sandbox", call, arg) ---- */

/* Which processes entered a sandbox (calls 0 and 1) and their containers. "Sandboxed" means only "asked for a
 * profile": nothing is confined yet. */
#define anx_mem_alloc(n) IOMallocZero_external(n)
#define anx_mem_free(p, n) IOFree(p, n)
#include "procs.h"
static struct anx_procs anx_P;
static lck_mtx_t *anx_Pl;
static lck_mtx_t *anx_Wl[2];
#define anx_ws_alloc(n) IOMallocData_external((n) * 4ul)
#define anx_ws_free(p, n) IOFreeData(p, (n) * 4ul)
#define anx_ws_lock(i) lck_mtx_lock(anx_Wl[i])
#define anx_ws_unlock(i) lck_mtx_unlock(anx_Wl[i])
#include "rews.h"
_Static_assert(sizeof anx_Wl / sizeof anx_Wl[0] == ANX_WS_BIG, "a lock per shared workspace");

static void anx_sys_note(int call, uint64_t sub, const char *what, const char *args, int e, const char *ans);
static int anx_profile_container(struct proc *p, user_addr_t upath, uint64_t len, int new);
static int anx_sbx_record(struct proc *p);
static int anx_sbx_is_sandboxed(struct proc *q);

/* ---- the evaluator's settings, counters and its log ---- */
static int anx_eval_on = 1;     /* ansb_eval=0: no profile is parsed or asked */
static int anx_enforce;         /* ansb_enforce=1: denials are returned */
static char anx_enforce_proc[64]; /* ansb_enforce_proc=NAME[,NAME...]: ... only to processes of these names */
static struct {
    uint32_t profiles, parse_failed, applied, same, reinit, evals, would_deny, denied, unsure, no_path, call2, ext_full;
    uint32_t bulk, bulk_files, bulk_refused; /* call 21: calls, files asked about, files refused */
} anx_st;
static struct anx_log anx_D; /* one entry per (process name, operation, subject): sysctl security.mac.sandbox.denies */
#define anx_inc(f) __atomic_fetch_add(&anx_st.f, 1, __ATOMIC_RELAXED)

static int anx_streq0(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
static int anx_enforce_self = 1; /* ansb_enforce_self=0: programs that test their own sandbox stay in report mode */
/* ansb_enforce_own, a sum: whose profile, put on by the program itself, is enforced and not only reported.
 * 1: programs that are not the system's (sandbox_init: the page, GPU and network helpers of Chromium and Electron, Firefox's
 *    content processes). They were written to live inside it and trust it to hold a taken-over page back.
 * 2: the system's own programs that take in what strangers made (anx_hostile_input in calls.h: WebKit's). */
static int anx_enforce_own = 3; /* ansb_enforce_own=0 in the boot arguments: only reported, as in 0.1.2 */
static void anx_read_enforce_own(void) {
    PE_parse_boot_argn("ansb_enforce_own", &anx_enforce_own, sizeof anx_enforce_own);
    if (!anx_eval_on) anx_enforce_own = 0; /* a sum of bits, not a yes or no */
}
static int anx_own(struct proc *p) {
    if (!anx_enforce_own) return 0;
    lck_mtx_lock(anx_Pl);
    struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(p));
    int own = e && e->own;
    lck_mtx_unlock(anx_Pl);
    return own;
}
/* Does the rule hold for p, which hands in a profile of its own now? Not for the system's programs: platform code, known by
 * its hash in the trust list, never by a name, except those of rule 2. Without that list nobody is platform code, launchd neither, and then the
 * rule holds for nobody. Not for an app with the app sandbox: secinitd wrote that profile, and it brings a container. */
static int anx_own_rule(struct proc *p, int container) {
    if (!anx_enforce_own) return 0;
    if (csproc_get_platform_binary(p)) {
        /* by the identifier its signature carries; the hash of that signature is in the trust list */
        const char *id = cs_identity_get(p);
        return (anx_enforce_own & 2) && id && anx_hostile_input(id);
    }
    if (!(anx_enforce_own & 1) || container) return 0;
    struct proc *init = proc_find(1);
    int marks = init && csproc_get_platform_binary(init);
    if (init) proc_rele(init);
    return marks && !IOTaskHasEntitlement(proc_task(p), "com.apple.security.app-sandbox");
}
/* One line for each program that puts a sandbox on itself, the first time it does in this boot: held to it, or only
 * reported and why. The list of whom ansb_enforce_own reaches, and for a user whose program misbehaves the first look. */
static uint64_t anx_own_seen[256];
static int anx_own_first(uint64_t h) {
    int first = 0;
    lck_mtx_lock(anx_Pl);
    for (unsigned i = 0; i < sizeof anx_own_seen / sizeof *anx_own_seen; i++) {
        if (anx_own_seen[i] == h) break;
        if (!anx_own_seen[i]) {
            anx_own_seen[i] = h, first = 1;
            break;
        }
    }
    lck_mtx_unlock(anx_Pl);
    return first; /* the table is full: silent */
}
static void anx_own_log(struct proc *p, const char *who, int own, int container) {
    const char *id = cs_identity_get(p);
    unsigned n = 0, m = 0;
    while (who[n]) n++;
    while (id && id[m]) m++;
    uint64_t h = anx_prof_hash((const uint8_t *)who, n) * 31 + (m ? anx_prof_hash((const uint8_t *)id, m) : 0);
    if (!anx_own_first((h << 1 | (uint64_t)own) ?: 1)) return;
    printf("AnathemaSandbox: %s (%s) puts a sandbox on itself: %s\n", who, id ? id : "no identifier",
           own ? "held to it" : csproc_get_platform_binary(p) ? "reported only, the system's" : container ? "reported only, app container" : "reported only");
}
static int anx_enforcing(struct proc *p, const char *who) {
    return anx_own(p) || (anx_enforce && (!anx_enforce_proc[0] || anx_in_names(anx_enforce_proc, who))) || (anx_enforce_self && anx_self_checker(who));
}

/* the profile process p runs, with a reference on it and on its container (anx_prof_put), or NULL */
static struct anx_prof *anx_prof_get(struct proc *p, struct anx_ctr **ctr) {
    *ctr = 0;
    if (!anx_eval_on || !__atomic_load_n(&anx_P.with_prof, __ATOMIC_RELAXED)) return 0;
    lck_mtx_lock(anx_Pl);
    struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(p));
    struct anx_prof *f = e ? e->prof : 0;
    if (f) {
        f->refs++;
        if ((*ctr = e->ctr)) (*ctr)->refs++;
    }
    lck_mtx_unlock(anx_Pl);
    return f;
}
static void anx_prof_put(struct anx_prof *f, struct anx_ctr *c) {
    lck_mtx_lock(anx_Pl);
    anx_prof_drop(&anx_P, f);
    anx_ctr_drop(c);
    lck_mtx_unlock(anx_Pl);
}

/* what the evaluator asks the kext about the process and the file: the filters sbeval.h does not compute itself */
struct anx_cx {
    struct proc *p;
    const struct anx_ctr *ctr;
    const char *path; /* the derived subject path (R.4), or NULL */
    uint32_t plen;
    struct vnode *vp; /* the file, or (parent) the directory it is created in; NULL: no file */
    int parent;
    const char *name; /* the name subject (q->name), its filter id */
    uint32_t nlen;
    int name_id;
    const char *iclass; /* issue / consume checks: the extension class asked for (0x18), else NULL */
    const char *ent;  /* the entitlement %entitlement-load named last (0x1e) */
    struct anx_rews *ws; /* the question's (struct anx_sbq) */
    uint32_t *work;
    /* asked from the file system at most once a question */
    int attr_got, attr_e, role_got, role_e;
    struct { uint64_t nlink, dirlinkcount, extflags; uint32_t flags, mode; uint8_t has_flags, has_mode, has_nlink, has_dirlinkcount, has_extflags; } at;
    uint16_t role;
    uint32_t ents; /* the size of the process's XML entitlements + 1, 0: not looked up yet */
};
#define ANX_COST_ENT_PARSE 16 /* steps a byte when a string entitlement is held: the whole XML is parsed for its value */
#define ANX_PATH_MAX 1024
#define ANX_DPATH_MAX (3 * ANX_PATH_MAX) /* a folded path: NFD may be longer than its input */

/* entitlement name's string value into buf (cap bytes; buf NULL: only asked): its length, -1 when it is not a string */
static int anx_ent_string(struct anx_cx *cx, const char *name, char *buf, size_t cap) {
    char *v = IOTaskGetEntitlement(proc_task(cx->p), name);
    if (!v) return -1;
    uint64_t c = (uint64_t)cx->ents * ANX_COST_ENT_PARSE; /* it was there */
    anx_sb_spend(cx->work, c > ~0u ? ~0u : (uint32_t)c);
    size_t l = strlen(v);
    if (buf) anx_strlcpy(buf, v, cap);
    kfree_data_external(v, l + 1);
    return (int)(buf && l >= cap ? cap - 1 : l);
}

/* the R.4 subject of string s (n bytes, may be changed): data volume prefix removed, case-folded NFD (EILSEQ: as is).
 * out holds ANX_DPATH_MAX bytes. Its length. */
static uint32_t anx_fold(char *s, uint32_t n, char *out) {
    size_t ol = 0;
    n = anx_path_strip_data(s, n);
    if (utf8_normalizeOptCaseFoldToUTF8ForPath(s, n, 0, out, ANX_DPATH_MAX - 1, &ol) || ol >= ANX_DPATH_MAX) {
        for (uint32_t i = 0; i < n; i++) out[i] = s[i];
        ol = n;
    }
    out[ol] = 0;
    return (uint32_t)ol;
}

/* string s against a filter's pattern program or regex (types 5-7): 1, 0, ANX_FERR. The workspace and the steps left are
 * the question's: the walk runs one filter at a time. */
static int anx_cx_str(const struct anx_cx *cx, const struct anx_sbp *p, int rx, uint16_t arg, const char *s, uint32_t n,
                      uint32_t *unsure) {
    struct anx_sbq q = { 0 };
    q.ws = cx->ws, q.ws_get = anx_ws_get, q.ws_put = anx_ws_put, q.work = cx->work;
    return anx_sb_string_filter(p, &q, rx, arg, s, n, 5, unsure);
}

/* cx's vnode's attributes into cx->at: 0 or an errno. Its own function: struct vnode_attr is large */
static __attribute__((noinline)) int anx_cx_getattr(struct anx_cx *cx) {
    if (cx->attr_got) return cx->attr_e;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_flags);
    VATTR_WANTED(&va, va_mode);
    VATTR_WANTED(&va, va_nlink);
    VATTR_WANTED(&va, va_dirlinkcount);
    VATTR_WANTED(&va, va_extflags);
    cx->attr_got = 1;
    if ((cx->attr_e = vnode_getattr(cx->vp, &va, vfs_context_current()))) return cx->attr_e;
#define ANX_AT(f) if ((cx->at.has_##f = !!VATTR_IS_SUPPORTED(&va, va_##f))) cx->at.f = va.va_##f
    ANX_AT(flags);
    ANX_AT(mode);
    ANX_AT(nlink);
    ANX_AT(dirlinkcount);
    ANX_AT(extflags);
#undef ANX_AT
    return 0;
}

/* What a filter costs beyond ANX_SB_ASK_COST, in the question's steps (about 3 ns each). Measured in a VM: making a
 * path 0.3 to 1.3 us; an entitlement 1 ns a byte of the program's XML (AnathemaAMFI reads it from the start); everything
 * else below 0.4 us. */
#define ANX_COST_PATH 400 /* a vnode's or a mount's path, folded */
static uint32_t anx_ents_size(struct proc *p) {
    const uint32_t ver = (uint32_t)proc_pidversion(p) + 1;
    uint32_t n = 0;
    lck_mtx_lock(anx_Pl);
    struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(p));
    int known = e && ver && e->ents_ver == ver;
    if (known) n = e->ents_len;
    lck_mtx_unlock(anx_Pl);
    if (known) return n;
    struct vnode *vp = proc_getexecutablevnode(p);
    struct cs_blob *csb = vp ? csvnode_get_blob(vp, proc_getexecutableoffset(p)) : 0;
    void *b = 0;
    size_t l = 0;
    if (csb && csblob_get_entitlements(csb, &b, &l)) l = csblob_get_size(csb); /* no more than that */
    if (vp) vnode_put(vp);
    n = l > 0x100000 ? 0x100000 : (uint32_t)l;
    lck_mtx_lock(anx_Pl);
    if ((e = anx_proc_get(&anx_P, proc_uniqueid(p)))) e->ents_len = n, e->ents_ver = ver;
    lck_mtx_unlock(anx_Pl);
    return n;
}
static uint32_t anx_cx_cost(struct anx_cx *cx, int id) {
    switch (id) {
    case 0x1e: case 0x1f: case 0x20: case 0x57: case 0x58:
        if (!cx->ents) cx->ents = anx_ents_size(cx->p) + 1;
        return id == 0x1e || id == 0x58 ? cx->ents : cx->ents / 2; /* those two: asked as a boolean, then as a string */
    case 0x27: case 0x02: case 0x5b: return ANX_COST_PATH;
    default: return 0;
    }
}

static int anx_hv_present(void) { /* CPUID.1:ECX bit 31, what kern.hv_vmm_present reports */
#ifdef __x86_64__
    uint32_t a = 1, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (int)(c >> 31);
#else
    return 0; /* the host test on another machine */
#endif
}

/* file-attribute (F.1-F.3) of cx's vnode: 1, 0, -1 not known, ANX_FERR */
static int anx_file_attr(struct anx_cx *cx, uint16_t v) {
    struct vnode *vp = cx->vp;
    mount_t mp = vnode_mount(vp);
    if (!mp) return ANX_FERR(ENOENT); /* recycled */
    uint64_t mf = vfs_flags(mp);
    int dev = vnode_vtype(vp) == VBLK || vnode_vtype(vp) == VCHR;
    int e;
    switch (v) {
    case 0: case 1: { /* sip-protected / datavault (F.2): the root filesystem is the one protected mount here */
        uint32_t ef = cs_entitlement_flags(cx->p);
        if ((ef & 0x8) || (v == 1 && (ef & 0x80000000u))) return 0; /* CS_INSTALLER, CS_DATAVAULT_CONTROLLER */
        if (!(mf & MNT_ROOTFS) || cx->parent) return 0;
        if (v == 0 && (mf & MNT_SNAPSHOT)) return 1; /* the sealed system snapshot: every file is restricted */
        if ((e = anx_cx_getattr(cx))) return ANX_FERR(e);
        if (!cx->at.has_flags) return 0;
        return v == 1 ? !!(cx->at.flags & UF_DATAVAULT) : !!(cx->at.flags & (SF_RESTRICTED | SF_NOUNLINK));
    }
    case 4: return !!(mf & MNT_LOCAL);
    case 5: return !!(mf & MNT_ROOTFS);
    case 6: return !!(mf & MNT_SNAPSHOT);
    case 7: return !!(mf & MNT_REMOVABLE);
    case 8: return (mf & MNT_REMOVABLE) ? -1 : 0; /* disk-image: no disk-image device set is kept here */
    case 9: return !!(mf & MNT_ROOTFS);           /* the mount's protect state is not 0 */
    case 10: case 11: case 12: return dev ? -1 : 0;
    case 13: case 19:
        if (cx->parent) return 0;
        if ((e = anx_cx_getattr(cx))) return ANX_FERR(e);
        if (v == 13) return cx->at.has_extflags && (cx->at.extflags & 0x20); /* EF_IS_SYNTHETIC */
        if (vnode_vtype(vp) == VDIR) return cx->at.has_dirlinkcount && cx->at.dirlinkcount >= 2;
        return cx->at.has_nlink && cx->at.nlink >= 2;
    case 14: case 15: case 16: { /* APFS volume role (ioctl 0x40024a6c) */
        char fs[MFSNAMELEN];
        vfs_name(mp, fs);
        if (!anx_streq0(fs, "apfs")) return 0;
        if (!cx->role_got) cx->role_got = 1, cx->role_e = VNOP_IOCTL(vp, 0x40024a6c, (caddr_t)&cx->role, 0, vfs_context_current());
        if (cx->role_e) return ANX_FERR(cx->role_e);
        return !!(cx->role & (v == 14 ? 0x10 : v == 15 ? 0x04 : 0x240));
    }
    case 17: return !!(mf & MNT_UNION);
    case 18: return cx->parent ? 0 : !!vnode_is_rsr(vp);
    case 24: return -1; /* sealed volume: is_volume_authenticated is not exported */
    default: return 0; /* 2/3/23 Time Machine and disk images, 20-22 sync roots, 224-234 sandcastle: every registry is
                        * empty here (nobody registers through calls 0x45 / 31), and values outside the table */
    }
}

static int anx_cx_filter(void *v, const struct anx_sbp *p, int id, int rx, uint16_t arg, uint32_t *unsure) {
    struct anx_cx *cx = v;
    uint32_t n;
    const char *s;
    if (!anx_sb_spend(cx->work, anx_cx_cost(cx, id))) {
        *unsure |= ANX_UNSURE_WORK;
        return ANX_FERR(ENOMEM);
    }
    switch (id) {
    case 0x2c: { /* uid */
        kauth_cred_t c = kauth_cred_proc_ref(cx->p);
        uid_t u = kauth_cred_getuid(c);
        kauth_cred_unref(&c);
        return rx ? anx_sbp_bitmask(p, arg, u) : arg == u;
    }
    case 0x1e: /* %entitlement-load: later 0x1f / 0x20 test what it loaded */
        if (rx || !(s = anx_sbp_str(p, arg, &n))) return -1;
        cx->ent = s;
        return IOTaskHasEntitlement(proc_task(cx->p), s) || anx_ent_string(cx, s, 0, 0) >= 0;
    case 0x1f: /* %entitlement-boolean: the loaded value is true (arg 1) or not (arg 0) */
        if (!cx->ent) return 0;
        return (IOTaskHasEntitlement(proc_task(cx->p), cx->ent) ? 1 : 0) == (arg ? 1 : 0);
    case 0x20: { /* %entitlement-string: the loaded string value against the pattern */
        char val[256];
        int l = cx->ent ? anx_ent_string(cx, cx->ent, val, sizeof val) : -1;
        return l < 0 ? 0 : anx_cx_str(cx, p, rx, arg, val, (uint32_t)l, unsure);
    }
    case 0x57: /* %entitlement-is-bool-true */
        if (rx || !(s = anx_sbp_str(p, arg, &n))) return -1;
        return IOTaskHasEntitlement(proc_task(cx->p), s) ? 1 : 0;
    case 0x58: /* %entitlement-is-present */
        if (rx || !(s = anx_sbp_str(p, arg, &n))) return -1;
        return IOTaskHasEntitlement(proc_task(cx->p), s) || anx_ent_string(cx, s, 0, 0) >= 0;
    case 0x1a: /* system-attribute (F.4) */
        if (rx) return -1;
        switch (arg) {
        case 6: return !!developer_mode_state();
        case 7: return anx_hv_present();
        case 10: return restricted_execution_mode_state() == 0;
        case 12: return !!research_mode_state();
        case 13: return !!extended_research_mode_state();
        case 14: return 1;
        default: return 0; /* apple-internal 0 and debug 1 are constant false; no release-type bit is set */
        }
    case 0x2e: return rx ? -1 : csr_check(arg) == 0; /* csr: that CSR_ALLOW bit is allowed */
    case 0x2b: /* process-attribute (F.5) of the acting process */
        if (rx) return -1;
        switch (arg) {
        case 1: return !!(cs_entitlement_flags(cx->p) & 0x8);
        case 2: return !!cs_restricted(cx->p);
        case 3: return !!proc_isinitproc(cx->p);
        case 4: case 9: return csproc_get_platform_binary(cx->p) != 0;
        case 5: return 1; /* it runs this profile */
        case 6: return !!(cs_entitlement_flags(cx->p) & 0x8000);
        case 8: return !!(cs_entitlement_flags(cx->p) & 0x80000000u);
        case 10: return proc_platform(cx->p) == 6;
        case 11: return !!proc_is_translated(cx->p);
        case 13: return !!proc_is_rsr(cx->p);
        case 16: case 17: return -1; /* csflags: no exported reader */
        default: return 0; /* plugin, sandcastle, protobox, autobox, persona, sanitizers: none here */
        }
    case 0x33: /* signing-identifier (not normalized) */
        s = cs_identity_get(cx->p);
        return s ? anx_cx_str(cx, p, rx, arg, s, (uint32_t)strlen(s), unsure) : 0;
    case 0x27: { /* process-path: the executable's derived path */
        struct vnode *ev = proc_getexecutablevnode(cx->p);
        char *b = ev ? IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX) : 0;
        int len = ANX_PATH_MAX, m;
        if (!ev) return ANX_FERR(ENOENT);
        if (!b) m = ANX_FERR(ENOMEM);
        else if (vn_getpath(ev, b, &len)) m = ANX_FERR(ENOENT);
        else {
            uint32_t fl = anx_fold(b, (uint32_t)strlen(b), b + ANX_PATH_MAX);
            m = anx_cx_str(cx, p, rx, arg, b + ANX_PATH_MAX, fl, unsure);
        }
        if (b) IOFreeData(b, ANX_PATH_MAX + ANX_DPATH_MAX);
        vnode_put(ev);
        return m;
    }
    /* ---- the file ---- */
    case 0x39: return rx || !cx->vp ? -1 : anx_file_attr(cx, arg);
    case 0x30: { /* filesystem-name: the type name of the vnode's own mount (F.6) */
        char fs[MFSNAMELEN];
        mount_t mp = cx->vp ? vnode_mount(cx->vp) : 0;
        if (!mp) return cx->vp ? ANX_FERR(ENOENT) : -1;
        vfs_name(mp, fs);
        return anx_cx_str(cx, p, rx, arg, fs, (uint32_t)strlen(fs), unsure);
    }
    case 0x6b: { /* mount-flag: arg is the MNT_* bit number */
        mount_t mp = cx->vp ? vnode_mount(cx->vp) : 0;
        if (!mp) return cx->vp ? ANX_FERR(ENOENT) : -1;
        return !rx && arg < 64 && ((vfs_flags(mp) >> arg) & 1);
    }
    case 0x04: { /* file-mode: every bit of arg set in the mode (choice: Q24) */
        int e;
        if (rx || !cx->vp || cx->parent) return -1;
        if ((e = anx_cx_getattr(cx))) return ANX_FERR(e);
        return cx->at.has_mode && (cx->at.mode & arg) == arg;
    }
    case 0x14: case 0x15: case 0x16: case 0x28: case 0x29: case 0x37: {
        int dev = cx->vp && !cx->parent && (vnode_vtype(cx->vp) == VBLK || vnode_vtype(cx->vp) == VCHR);
        if (!dev) return 0; /* device filters on a file that is not a device */
        if (id > 0x15 || rx) return -1;
        dev_t r = vnode_specrdev(cx->vp);
        return arg == (id == 0x14 ? major(r) : minor(r));
    }
    case 0x5a: case 0x6c: return 0; /* no sync roots registered; a vnode path traverses no ".." */
    case 0x02: case 0x5b: { /* mount-relative-path / mount-root-path */
        mount_t mp = cx->vp ? vnode_mount(cx->vp) : 0;
        struct vfsstatfs *st = mp ? vfs_statfs(mp) : 0;
        if (!st || !cx->path) return cx->vp ? ANX_FERR(ENOENT) : -1;
        char *b = IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX);
        if (!b) return ANX_FERR(ENOMEM);
        anx_strlcpy(b, st->f_mntonname, ANX_PATH_MAX);
        uint32_t ol = anx_fold(b, (uint32_t)strlen(b), b + ANX_PATH_MAX), rl = cx->plen;
        const char *on = b + ANX_PATH_MAX, *rel = cx->path;
        int m;
        if (id == 0x5b) m = anx_cx_str(cx, p, rx, arg, on, ol, unsure);
        else {
            if (ol > 1 && ol <= rl && (ol == rl || rel[ol] == '/')) {
                uint32_t i = 0;
                while (i < ol && on[i] == rel[i]) i++;
                if (i == ol) rel += ol, rl -= ol;
            }
            if (!rl) rel = "/", rl = 1;
            m = anx_cx_str(cx, p, rx, arg, rel, rl, unsure);
        }
        IOFreeData(b, ANX_PATH_MAX + ANX_DPATH_MAX);
        return m;
    }
    case ANX_F_EXTENSION: { /* the process's consumed extensions of the class (spec/14 §3.4) */
        if (rx || !(s = anx_sbp_str(p, arg, &n))) return -1;
        int type = ANX_EXT_FILE;
        const char *subj = cx->path;
        uint32_t sl = cx->plen;
        if (!subj && cx->name) {
            subj = cx->name, sl = cx->nlen;
            type = anx_ext_kind_of(cx->name_id);
        }
        if (!anx_sb_spend(cx->work, n + (subj ? sl : 0))) { /* the lookup reads the subject once */
            *unsure |= ANX_UNSURE_WORK;
            return ANX_FERR(ENOMEM);
        }
        lck_mtx_lock(anx_Pl);
        struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(cx->p));
        int m = e ? anx_ext_match(&e->ext, s, n, type, subj, sl) : 0;
        lck_mtx_unlock(anx_Pl);
        return m;
    }
    case 0x18: /* extension-class: the class an issue / consume check is about (F.0: false elsewhere) */
        return cx->iclass ? anx_cx_str(cx, p, rx, arg, cx->iclass, (uint32_t)strlen(cx->iclass), unsure) : 0;
    case 0x38: case 0x3b: case 0x44: {
        /* extension-path-ancestor (F.8); storage-class-extension and user-intent-extension: we keep no storage
         * classes, so they are a certain no only while no extension could carry one */
        if (id == 0x38 && !cx->path) return 0;
        lck_mtx_lock(anx_Pl);
        struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(cx->p));
        int m = !e ? 0 : id == 0x38 ? anx_ext_ancestor(&e->ext, cx->path, cx->plen)
                   : anx_ext_any_file(&e->ext, id == 0x44) ? -1 : 0;
        lck_mtx_unlock(anx_Pl);
        return m;
    }
    default: return -1;
    }
}

static size_t anx_unsure_text(char *b, size_t cap, const struct anx_sbr *r) {
    static const char *const names[] = { "regex", "ext", "filter", "ctx", "var", "base", "pattern", "invalid", "work" };
    size_t at = 0;
    b[0] = 0;
    for (int i = 0; i < 9; i++)
        if (r->unsure & (1u << i)) {
            if (at) at += anx_strlcpy(b + at, ",", cap - at);
            at += anx_strlcpy(b + at, names[i], cap - at);
            if (i == 2 && r->unknown_filter) {
                at += anx_fmt_x(b + at, cap - at, r->unknown_filter);
                if (r->unknown_arg != 0xffff) {
                    at += anx_strlcpy(b + at, "=", cap - at);
                    at += anx_fmt_u(b + at, cap - at, r->unknown_arg);
                }
            }
        }
    return at;
}

/* a denial: counted, and the first of each (process name, operation, deciding rule) logged once, on serial only
 * through kprintf (printf's console copy interleaved with it), so the table does not fill and late denials show */
static void anx_report(const char *who, int pid, int op, const char *subj, const struct anx_sbr *r, int enf,
                       const char *asker) {
    char ans[32], uns[64], tail[72];
    if (enf) anx_inc(denied);
    else anx_inc(would_deny);
    if (r->unsure) anx_inc(unsure);
    size_t sl = strlen(subj);
    uint64_t key = anx_log_key(who, ANX_EVAL, op, (uint64_t)(uint32_t)r->node << 8 | (uint64_t)r->which << 1 | (r->unsure != 0));
    if (anx_log_seen(&anx_D, key) || !anx_lock || anx_log_full(&anx_D, ANX_EVAL)) return;
    size_t at = anx_strlcpy(ans, enf ? "deny " : "would deny ", sizeof ans);
    at += anx_fmt_i(ans + at, sizeof ans - at, r->err);
    at += anx_strlcpy(ans + at, r->unsure ? " ?" : "", sizeof ans - at);
    anx_strlcpy(tail, sl > 71 ? subj + sl - 71 : subj, sizeof tail);
    anx_unsure_text(uns, sizeof uns, r);
    lck_spin_lock(anx_lock);
    int print = anx_log_add(&anx_D, key, ANX_EVAL, op, who, pid, anx_sb_op_names[op], tail, r->err, ans, anx_now());
    lck_spin_unlock(anx_lock);
    if (!print) return;
    kprintf("AnathemaSandbox: %s(%d) %s(%d) %s %s | node %d of %s flags 0x%x%s%s%s%s%s\n", enf ? "deny" : "would deny",
            r->err, who, pid, anx_sb_op_names[op], subj, r->node, r->which == 1 ? "own" : r->which ? "base" : "platform",
            r->flags, (r->flags & ANX_A_REPORT) ? "" : " silent", uns[0] ? " unsure " : "", uns,
            asker ? " asked by " : "", asker ? asker : "");
}

/* asks f (process p's profile) question q about subject subj; who is p's name. The errno to return: 0 unless
 * enforcing (enf: 1 yes, -1 as p is set). */
static int anx_decide_as(int enf, struct proc *p, const char *who, struct anx_prof *f, const struct anx_ctr *c, struct anx_sbq *q,
                         const char *subj, const char *asker, struct vnode *vp, int parent, const char *iclass) {
    struct anx_cx cx = { .p = p, .ctr = c, .path = q->path, .plen = q->plen, .vp = vp, .parent = parent, .name = q->name,
                         .nlen = q->nlen, .name_id = q->name_id, .iclass = iclass };
    struct anx_sbr r;
    struct anx_rews ws = { 0 };
    uint32_t work = ANX_SB_WORK;
    q->filter = anx_cx_filter;
    q->cx = &cx;
    q->ws = &ws, q->ws_get = anx_ws_get, q->ws_put = anx_ws_put; /* no memory: a regex denies with ENOMEM, as the kernel's */
    q->work = &work;
    cx.ws = &ws, cx.work = &work;
    anx_inc(evals);
    int d = anx_sb_check(0, &f->sbp, q, &r);
    anx_ws_end(&ws);
    if (!d) return 0;
    if (enf < 0) enf = anx_enforcing(p, who);
    anx_report(who, proc_pid(p), q->op, subj, &r, enf, asker);
    return enf ? r.err : 0;
}
static int anx_decide(struct proc *p, const char *who, struct anx_prof *f, const struct anx_ctr *c, struct anx_sbq *q,
                      const char *subj, const char *asker, struct vnode *vp, int parent, const char *iclass) {
    return anx_decide_as(-1, p, who, f, c, q, subj, asker, vp, parent, iclass);
}

/* vp's path, and "/name" after it when name is given; its length, or -1 */
static int anx_path_of(struct vnode *vp, char *buf, const char *name, int nlen) {
    int len = ANX_PATH_MAX;
    if (!vp || vn_getpath(vp, buf, &len)) return -1;
    size_t n = strlen(buf);
    if (name) {
        if (nlen <= 0 || n + 1 + (size_t)nlen >= ANX_PATH_MAX) return -1;
        if (n != 1 || buf[0] != '/') buf[n++] = '/';
        for (int i = 0; i < nlen; i++) buf[n++] = name[i];
        buf[n] = 0;
    }
    return (int)n;
}

static int anx_vtype(struct vnode *vp) {
    int t = vp ? (int)vnode_vtype(vp) : 0;
    return t >= 1 && t <= 7 ? t : 0; /* xnu's VREG..VFIFO are spec/14's 1..7 */
}

/* The file hooks: operations op[0..n) on vp's path (+ "/name"), for the current process. The first denial wins. */
static int anx_file(const int *ops, int nops, struct vnode *vp, const char *name, int nlen, int vtype) {
    struct proc *p = current_proc();
    struct anx_ctr *c;
    struct anx_prof *f = anx_prof_get(p, &c);
    if (!f) return 0;
    int e = 0;
    char who[ANX_WHO];
    proc_selfname(who, sizeof who);
    char *buf = IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX);
    int n = buf ? anx_path_of(vp, buf, name, nlen) : -1;
    struct anx_sbq q = { 0 };
    q.file = 1;
    q.vtype = name ? vtype : anx_vtype(vp);
    if (n < 0) {
        /* a path filter on the walk then denies with this errno (F.0) */
        anx_inc(no_path);
        q.path_err = buf ? ENOENT : ENOMEM;
    } else {
        q.plen = anx_fold(buf, (uint32_t)n, buf + ANX_PATH_MAX);
        q.path = buf + ANX_PATH_MAX;
    }
    for (int k = 0; k < nops && !e; k++) {
        q.op = ops[k];
        e = anx_decide(p, who, f, c, &q, q.path ? q.path : "(no path)", 0, vp, name != 0, 0);
    }
    if (buf) IOFreeData(buf, ANX_PATH_MAX + ANX_DPATH_MAX);
    anx_prof_put(f, c);
    return e;
}

#define ANX_FREAD 0x1
#define ANX_FWRITE 0x2
#define ANX_O_CREAT 0x200
#define ANX_O_TRUNC 0x400
static int anx_v_open(kauth_cred_t cred, struct vnode *vp, void *label, int acc) {
    if (!anx_eval_on) return anx_h_vnode_check_open((uint64_t)cred, (uint64_t)vp, (uint64_t)label, (uint64_t)acc, 0, 0);
    int ops[2], n = 0;
    if (acc & ANX_FREAD) ops[n++] = ANX_OP_FILE_READ_DATA;
    if (acc & (ANX_FWRITE | ANX_O_CREAT | ANX_O_TRUNC)) ops[n++] = ANX_OP_FILE_WRITE_DATA;
    return n ? anx_file(ops, n, vp, 0, 0, 0) : 0;
}
static int anx_v_create(kauth_cred_t cred, struct vnode *dvp, void *dlabel, struct componentname *cnp,
                        struct vnode_attr *vap) {
    if (!anx_eval_on) return anx_h_vnode_check_create((uint64_t)cred, (uint64_t)dvp, (uint64_t)dlabel, (uint64_t)cnp, (uint64_t)vap, 0);
    static const int ops[] = { ANX_OP_FILE_WRITE_CREATE };
    int t = vap && VATTR_IS_ACTIVE(vap, va_type) ? (int)vap->va_type : 1;
    return cnp ? anx_file(ops, 1, dvp, cnp->cn_nameptr, cnp->cn_namelen, t >= 1 && t <= 7 ? t : 0) : 0;
}
static int anx_v_unlink(kauth_cred_t cred, struct vnode *dvp, void *dlabel, struct vnode *vp, void *label,
                        struct componentname *cnp) {
    if (!anx_eval_on) return anx_h_vnode_check_unlink((uint64_t)cred, (uint64_t)dvp, (uint64_t)dlabel, (uint64_t)vp, (uint64_t)label, (uint64_t)cnp);
    static const int ops[] = { ANX_OP_FILE_WRITE_UNLINK };
    return anx_file(ops, 1, vp, 0, 0, 0);
}
/* rename: the source goes away (unlink), the destination is created, and replaced (unlink) when it exists */
static int anx_v_rename(kauth_cred_t cred, struct vnode *dvp, void *dlabel, struct vnode *vp, void *label,
                        struct componentname *cnp, struct vnode *tdvp, void *tdlabel, struct vnode *tvp, void *tlabel,
                        struct componentname *tcnp) {
    if (!anx_eval_on) return anx_h_vnode_check_rename((uint64_t)cred, (uint64_t)dvp, (uint64_t)dlabel, (uint64_t)vp, (uint64_t)label, (uint64_t)cnp);
    static const int src[] = { ANX_OP_FILE_WRITE_UNLINK }, dst[] = { ANX_OP_FILE_WRITE_CREATE, ANX_OP_FILE_WRITE_UNLINK };
    int e = anx_file(src, 1, vp, 0, 0, 0);
    if (!e && tcnp) e = anx_file(dst, tvp ? 2 : 1, tdvp, tcnp->cn_nameptr, tcnp->cn_namelen, anx_vtype(vp));
    return e;
}
/* ---- exec: the posix_spawn "Sandbox" attribute (spec/17 §1) ----
 * xpcproxy passes it when it starts a launchd job that has a sandbox profile or container (app extensions:
 * "application", "plugin", an extension point's name; the container id is the bundle id). An app-sandboxed process
 * keeps name and id for secinitd (call 51) and runs unsandboxed until libsecinit's call 0; any other process gets the
 * built-in of that name, and a name that is no built-in kills the exec with EINVAL, as on a Mac.
 * ansb_spawnattr=0: nothing is refused (the decision is only logged). */
static int anx_spawnattr_on = 1;
static int anx_sa_lines = 1500; /* every exec with an attribute is printed, up to this many */
static const char anx_ent_spawnattrs[] = "com.apple.private.security.sandbox-spawnattrs";
static const char anx_ent_prof_macos[] = "com.apple.private.sandbox.profile:macos";
static const char anx_ent_prof[] = "com.apple.private.sandbox.profile";

static void anx_scopy(char *d, size_t cap, const char *s, uint32_t n) {
    size_t i = 0;
    for (; i < n && i + 1 < cap; i++) d[i] = (s[i] >= 0x20 && s[i] < 0x7f) ? s[i] : '?';
    d[i] = 0;
}
static void anx_exec_line(struct proc *p, struct vnode *vp, const struct anx_spawnattr *a, const char *name, uint32_t nlen,
                          const char *ent, int app, int plat, const char *what, int e) {
    if (__atomic_fetch_sub(&anx_sa_lines, 1, __ATOMIC_RELAXED) <= 0) return;
    char path[160], an[ANX_SA_NAME_MAX + 1], ac[100], pn[ANX_SA_NAME_MAX + 1];
    int pl = sizeof path;
    if (!vp || vn_getpath(vp, path, &pl)) anx_strlcpy(path, "?", sizeof path);
    size_t n = strlen(path);
    const char *tail = n > 100 ? path + n - 100 : path;
    anx_scopy(an, sizeof an, a ? a->name : "", a ? a->nlen : 0);
    anx_scopy(ac, sizeof ac, a ? a->ctr : "", a ? a->clen : 0);
    anx_scopy(pn, sizeof pn, name ? name : "", name ? nlen : 0);
    anx_say(printf, "AnathemaSandbox: exec pid %d %s: spawn attribute name \"%s\" container \"%s\"; profile \"%s\"%s%s%s, app-sandbox %d, platform %d -> %s%s\n",
           proc_pid(p), tail, an, ac, pn, ent ? " (" : "", ent ? ent : "", ent ? ")" : "", app, plat, what,
           e ? (anx_spawnattr_on ? ": exec killed (EINVAL)" : ": would kill the exec (EINVAL), ansb_spawnattr=0") : "");
    anx_say(kprintf, "AnathemaSandbox: exec pid %d %s: spawn attribute name \"%s\" container \"%s\"; profile \"%s\"%s%s%s, app-sandbox %d, platform %d -> %s%s\n",
            proc_pid(p), tail, an, ac, pn, ent ? " (" : "", ent ? ent : "", ent ? ")" : "", app, plat, what,
            e ? (anx_spawnattr_on ? ": exec killed (EINVAL)" : ": would kill the exec (EINVAL), ansb_spawnattr=0") : "");
}

/* mpo_cred_check_label_update_execve: an exec with our attribute changes the label (the kernel then calls the hook
 * below); every other exec does not, as before */
static int anx_c_check_execve(kauth_cred_t old, struct vnode *vp, off_t off, struct vnode *svp, void *vl, void *sl, void *el,
                              struct proc *p, void *attr, size_t attrlen) {
    if (attr && attrlen && anx_eval_on) return 1;
    return anx_h_cred_check_label_update_execve((uint64_t)old, (uint64_t)vp, (uint64_t)off, (uint64_t)svp, (uint64_t)vl, (uint64_t)sl);
}

/* mpo_cred_label_update_execve for the new image p (spec/17 §1.3 a-e); its errno kills the exec */
static int anx_c_update_execve(kauth_cred_t old, kauth_cred_t cnew, struct proc *p, struct vnode *vp, off_t off,
                               struct vnode *svp, void *vl, void *sl, void *el, u_int *csflags, void *attr, size_t attrlen,
                               int *disjointp) {
    if (!attr || !attrlen || !anx_eval_on) return 0;
    struct anx_spawnattr a;
    if (anx_spawnattr_parse(attr, attrlen, &a)) {
        anx_say(printf, "AnathemaSandbox: exec pid %d: invalid spawn attributes (%lu bytes)%s\n", proc_pid(p), (unsigned long)attrlen,
               anx_spawnattr_on ? ", exec killed (EINVAL)" : ", report only");
        anx_say(kprintf, "AnathemaSandbox: exec pid %d: invalid spawn attributes (%lu bytes)%s\n", proc_pid(p), (unsigned long)attrlen,
                anx_spawnattr_on ? ", exec killed (EINVAL)" : ", report only");
        return anx_spawnattr_on ? EINVAL : 0;
    }
    struct anx_exec_in in = { 0 };
    in.sa = &a;
    /* the new image's XML entitlements, from its code signature (calls.h says why not the task's) */
    struct cs_blob *csb = vp ? csvnode_get_blob(vp, off) : 0;
    void *eb = 0;
    size_t elen = 0;
    const char *x = 0, *ev = 0;
    uint32_t evl = 0;
    /* an error is no "none": the blob is there and its hash is not the signed one, or the other way round */
    int unread = csb && csblob_get_entitlements(csb, &eb, &elen);
    if (!unread && eb && elen > 8) x = (const char *)eb + 8, elen -= 8;
    else elen = 0;
    struct ptree *tr = 0;
    int root = -1;
    if (x) {
        if (!(tr = IOMallocData_external(sizeof *tr))) return ENOMEM;
        root = anx_ents_read(tr, x, elen);
    }
    const char *ename = anx_ent_prof_macos, *ent = 0;
    int t = root >= 0 ? anx_ent_get(tr, root, ename, &ev, &evl) : ANX_XE_ABSENT;
    if (t == ANX_XE_ABSENT) {
        ename = anx_ent_prof;
        t = root >= 0 ? anx_ent_get(tr, root, ename, &ev, &evl) : ANX_XE_ABSENT;
    }
    if (t == ANX_XE_STRING && anx_ent_name_ok(ev, evl)) in.ent_name = ent = ev, in.ent_len = evl;
    else if (t != ANX_XE_ABSENT) in.ent_bad = 1;
    in.app_sandbox = root >= 0 && anx_ent_get(tr, root, "com.apple.security.app-sandbox", &ev, &evl) == ANX_XE_TRUE;
    in.no_sandbox = root >= 0 && anx_ent_get(tr, root, "com.apple.private.security.no-sandbox", &ev, &evl) == ANX_XE_TRUE;
    if (x && root < 0) unread = 1;
    if (unread) in.ent_bad = 1;
    in.platform = proc_platform(p);
    const char *name;
    uint32_t nlen;
    int d = anx_exec_decide(&in, &name, &nlen), e = 0;
    lck_mtx_lock(anx_Pl);
    if (d == ANX_SX_STASH) {
        e = anx_proc_stash(&anx_P, proc_uniqueid(p), proc_pid(p), name, nlen, a.ctr, a.clen);
    } else {
        struct anx_proc *ent0 = anx_proc_get(&anx_P, proc_uniqueid(p));
        if (ent0) anx_proc_unstash(ent0); /* an earlier image's */
    }
    lck_mtx_unlock(anx_Pl);
    if (d == ANX_SX_BUILTIN && anx_sbx_record(p) < 0) e = ENOMEM;
    /* a built-in is recorded like call 1 (its compiled profile is Apple's and not here); its container id is not a
     * path, and call 4 answers paths, so it is not kept as the container. A runtime profile (call 59) is not kept
     * here either: nothing is applied. */
    anx_exec_line(p, vp, &a, name, nlen, ent ? ename : x ? 0 : "no entitlements", in.app_sandbox, in.platform,
                  e == ENOMEM ? "no memory" : unread ? "entitlements cannot be read" : in.ent_bad ? "entitlement is no profile name" : anx_exec_what(d), d == ANX_SX_EINVAL);
    if (tr) IOFreeData(tr, sizeof *tr); /* name may point into it */
    if (e) return e;
    return d == ANX_SX_EINVAL && anx_spawnattr_on ? EINVAL : 0;
}

static int anx_v_exec(kauth_cred_t cred, struct vnode *vp, struct vnode *scriptvp, void *vl, void *sl, void *el,
                      void *cnp, void *csflags, void *attr, size_t attrlen) {
    if (attr && attrlen && anx_eval_on) {
        /* a sandboxed spawner may pass the attribute only with the entitlement (spec/17 §1.3 1) */
        struct proc *sp = current_proc();
        if (anx_sbx_is_sandboxed(sp) && !IOTaskHasEntitlement(proc_task(sp), anx_ent_spawnattrs)) {
            char who[ANX_WHO];
            proc_selfname(who, sizeof who);
            anx_say(printf, "AnathemaSandbox: %s(%d): forbidden-sandbox-spawnattrs%s\n", who, proc_pid(sp), anx_spawnattr_on ? " (EPERM)" : ", report only");
            anx_say(kprintf, "AnathemaSandbox: %s(%d): forbidden-sandbox-spawnattrs%s\n", who, proc_pid(sp), anx_spawnattr_on ? " (EPERM)" : ", report only");
            if (anx_spawnattr_on) return EPERM;
        }
    }
    if (!anx_eval_on) return anx_h_vnode_check_exec((uint64_t)cred, (uint64_t)vp, (uint64_t)scriptvp, (uint64_t)vl, (uint64_t)sl, (uint64_t)el);
    static const int ops[] = { ANX_OP_PROCESS_EXEC };
    return anx_file(ops, 1, vp, 0, 0, 0);
}
static int anx_v_truncate(kauth_cred_t active, kauth_cred_t file, struct vnode *vp, void *label) {
    if (!anx_eval_on) return anx_h_vnode_check_truncate((uint64_t)active, (uint64_t)file, (uint64_t)vp, (uint64_t)label, 0, 0);
    if (file) return 0; /* ftruncate: the open was asked. 27.3 lets a program that may only create files size the one it made */
    static const int ops[] = { ANX_OP_FILE_WRITE_DATA };
    return anx_file(ops, 1, vp, 0, 0, 0);
}

/* mmap of a file. dyld maps a library's code this way, so this is what stops one from a folder the profile does not name.
 * As on 27.3, only a map that asks for PROT_EXEC is a question: read first and mprotect later is none there either. */
#define ANX_PROT_EXEC 0x4
static int anx_f_mmap(kauth_cred_t cred, struct fileglob *fg, void *label, int prot, int flags, uint64_t pos, int *maxprot) {
    if (!anx_eval_on) return anx_h_file_check_mmap((uint64_t)cred, (uint64_t)fg, (uint64_t)label, (uint64_t)prot, (uint64_t)flags, pos);
    struct vnode *vp = (prot & ANX_PROT_EXEC) && fg ? fg_get_vnode(fg) : 0;
    static const int ops[] = { ANX_OP_FILE_MAP_EXECUTABLE };
    return vp ? anx_file(ops, 1, vp, 0, 0, 0) : 0;
}

/* ---- call 0: load a profile ---- */
static struct anx_prof *anx_last; /* the last profile loaded, for sysctl security.mac.sandbox.profile */
static int anx_profile_pid;

/* the user a process runs as */
static uint32_t anx_uid(struct proc *p) {
    kauth_cred_t c = kauth_cred_proc_ref(p);
    const uint32_t u = kauth_cred_getuid(c);
    kauth_cred_unref(&c);
    return u;
}

/* copies in and parses len bytes at ub, or finds the loaded profile with the same bytes; one reference for the
 * caller. NULL with *err (and why for EINVAL). */
static struct anx_prof *anx_prof_load(struct proc *p, user_addr_t ub, uint32_t len, struct anx_sbp_why *why, int *err) {
    int acct;
    const uint32_t uid = anx_uid(p);
    lck_mtx_lock(anx_Pl);
    *err = anx_prof_pay(uid, len, &acct); /* first: many threads may be here at once */
    lck_mtx_unlock(anx_Pl);
    if (*err) return 0;
    struct anx_prof *f = IOMallocZero_external(sizeof *f + len), *old = 0;
    if (!f) *err = ENOMEM;
    else if (!(*err = copyin(ub, f->blob, len))) {
        f->len = len, f->refs = 1, f->acct = acct;
        anx_prof_name(f);
        lck_mtx_lock(anx_Pl);
        old = anx_prof_find(&anx_P, f);
        lck_mtx_unlock(anx_Pl);
        if (!old) *err = anx_sbp_parse(&f->sbp, f->blob, len, why);
    }
    if (*err) {
        if (f) IOFree(f, sizeof *f + len);
        lck_mtx_lock(anx_Pl);
        anx_prof_unpay(acct, len);
        lck_mtx_unlock(anx_Pl);
        return 0;
    }
    if (!old) {
        lck_mtx_lock(anx_Pl);
        if (!(old = anx_prof_find(&anx_P, f))) {
            anx_prof_insert(&anx_P, f);
            f->refs++; /* anx_last's */
            struct anx_prof *prev = anx_last;
            anx_last = f;
            anx_prof_drop(&anx_P, prev);
        }
        lck_mtx_unlock(anx_Pl);
    }
    if (old) {
        IOFree(f, sizeof *f + len);
        lck_mtx_lock(anx_Pl);
        anx_prof_unpay(acct, len);
        lck_mtx_unlock(anx_Pl);
        return old;
    }
    anx_inc(profiles);
    const char *base = anx_sbp_base_name(&f->sbp);
    anx_say(printf, "AnathemaSandbox: profile %llx loaded: %u bytes, %u nodes, %u regex (workspace %u), flags 0x%x%s%s%s\n", f->hash, len,
           f->sbp.nodes, f->sbp.nregex, f->sbp.re_ws, f->sbp.flags, base ? ", base " : "", base ? base : "",
           base ? " (not available: no built-in profiles yet; its delegations deny, unsure base)" : "");
    return f;
}

/* call 0 with the evaluator on (spec/14 §1.8). r = the 0x20-byte request. */
static int anx_set_profile(struct proc *p, const uint64_t *r) {
    char who[ANX_WHO], args[72];
    struct anx_sbp_why why = { 0, 0 };
    int e = 0, what = ANX_APPLY_NEW;
    proc_selfname(who, sizeof who);
    int own = anx_own_rule(p, r[2] && r[3]), enf = own || anx_enforcing(p, who);
    struct anx_prof *f = r[0] && r[1] ? anx_prof_load(p, r[0], (uint32_t)r[1], &why, &e) : 0;
    if (!f && e != EINVAL) {
        /* no bytes, unreadable bytes, no memory: as before the evaluator in report mode */
        anx_sys_note(0, 7, "set_profile_unread", e ? "copyin or memory" : "no profile bytes", enf ? (e ? e : EINVAL) : 0,
                     enf ? "error" : "0 (report mode, not evaluated)");
        if (enf) return e ? e : EINVAL;
    } else if (!f) {
        anx_inc(parse_failed);
        size_t at = anx_strlcpy(args, why.msg, sizeof args);
        at = anx_cat(args, sizeof args, at, " at ");
        anx_fmt_x(args + at, sizeof args - at, why.at);
        anx_say(printf, "AnathemaSandbox: pid %d %s: profile refused (%s)%s\n", proc_pid(p), who, args, enf ? "" : ", report mode: allowed unevaluated");
        anx_sys_note(0, 3, "set_profile_invalid", args, enf ? EINVAL : 0, enf ? "EINVAL" : "0 (report mode, not evaluated)");
        if (enf) return EINVAL;
    }
    if (f && (f->sbp.flags & 0x5000)) {
        /* autobox (0x1000) and message filters (0x4000) need an entitlement (spec/14 §1.2) */
        const char *ent = (f->sbp.flags & 0x1000) ? "com.apple.private.security.allow-autobox" : "com.apple.private.security.message-filter";
        if (!IOTaskHasEntitlement(proc_task(p), ent)) {
            anx_sys_note(0, 4, "set_profile_entitlement", ent, enf ? EPERM : 0, enf ? "EPERM" : "0 (report mode)");
            if (enf) {
                lck_mtx_lock(anx_Pl);
                anx_prof_drop(&anx_P, f);
                lck_mtx_unlock(anx_Pl);
                return EPERM;
            }
        }
    }
    const int evaluated = f != 0;
    const uint64_t hash = f ? f->hash : 0;
    lck_mtx_lock(anx_Pl);
    e = anx_proc_apply(&anx_P, proc_uniqueid(p), proc_pid(p), f, enf, own, &what);
    anx_prof_drop(&anx_P, f);
    f = 0; /* gone by now when the process kept another profile */
    lck_mtx_unlock(anx_Pl);
    if (what == ANX_APPLY_SAME) {
        anx_inc(same);
        return 0;
    }
    if (what == ANX_APPLY_REINIT) {
        anx_inc(reinit);
        anx_say(printf, "AnathemaSandbox: pid %d %s: forbidden-sandbox-reinit%s\n", proc_pid(p), who, e ? " (EPERM)" : ", report mode: first profile kept");
    } else if (evaluated) {
        anx_inc(applied);
    }
    if (what == ANX_APPLY_NEW) anx_own_log(p, who, own && !e, r[2] && r[3]);
    if (e) return e;
    if ((e = anx_profile_container(p, r[2], r[3], what == ANX_APPLY_NEW))) return e;
    size_t at = anx_strlcpy(args, what == ANX_APPLY_NEW ? "applied" : "reinit", sizeof args);
    at = anx_cat(args, sizeof args, at, evaluated ? ", profile " : ", not evaluated");
    if (evaluated) anx_fmt_x(args + at, sizeof args - at, hash);
    anx_sys_note(0, what == ANX_APPLY_NEW ? 5 : 6, "set_profile", args, 0, "0");
    return 0;
}

/* call 0/1: 1 new, 0 already recorded (a second profile, or a fork child of a sandboxed process), -1 no memory */
static int anx_sbx_record(struct proc *p) {
    lck_mtx_lock(anx_Pl);
    struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(p));
    int r = e ? 0 : (e = anx_proc_add(&anx_P, proc_uniqueid(p), proc_pid(p))) ? 1 : -1;
    if (e) e->sbx = 1;
    lck_mtx_unlock(anx_Pl);
    return r;
}

/* mpo_proc_check_fork: every fork and posix_spawn asks it first and it may refuse, so the child's entry is made here */
static int anx_fork_check(kauth_cred_t cred, struct proc *p) {
    if (!anx_eval_on) return anx_h_proc_check_fork((uint64_t)cred, (uint64_t)p, 0, 0, 0, 0);
    lck_mtx_lock(anx_Pl);
    int e = anx_proc_reserve(&anx_P, proc_uniqueid(p));
    lck_mtx_unlock(anx_Pl);
    if (e) anx_say(printf, "AnathemaSandbox: no memory, pid %d may not fork (its child would lose the sandbox)\n", proc_pid(p));
    return e;
}

/* MAC hooks. The fork one runs in the parent, after the child has its pid and unique id and before it runs, also for
 * posix_spawn. An exec, or a posix_spawn in place, calls neither it nor the exit one and keeps the unique id (seen on
 * 26C62: tests/in_macos.c). */
static void anx_fork(void *cred, struct proc *child) {
    lck_mtx_lock(anx_Pl);
    int e = anx_proc_fork(&anx_P, proc_uniqueid(current_proc()), proc_uniqueid(child), proc_pid(child));
    lck_mtx_unlock(anx_Pl);
    if (e) anx_say(printf, "AnathemaSandbox: no memory, pid %d does not inherit its parent's sandbox\n", proc_pid(child));
}
static void anx_exit(struct proc *p) {
    lck_mtx_lock(anx_Pl);
    anx_proc_del(&anx_P, proc_uniqueid(p));
    lck_mtx_unlock(anx_Pl);
}

/* The target of calls 2, 4 and 66: pid, and when asked, the id next to it must be this process's (a reused pid is no
 * match). Callers that start from an audit token hold the pid version, others the unique id; both name one process.
 * The caller releases it with proc_rele. */
static struct proc *anx_find(int pid, uint64_t id, int check_id) {
    struct proc *q = proc_find(pid);
    if (q && check_id && id != proc_uniqueid(q) && id != (uint32_t)proc_pidversion(q)) {
        proc_rele(q);
        return 0;
    }
    return q;
}

/* The per-boot sentinel (spec/14 §3.2). Foundation names its atomic-save temp files "<file><sentinel>-XXXXXX" (seen in
 * the boot proof), and §3.4 lets a file extension cover them: so it is ".sb-" and 8 hex digits drawn at start (ext.h,
 * anx_ext_temp). The old fixed string made those temp files fall outside the extension. */
static const char anx_sentinel[] = ".sb-00000000";
static const char anx_sentinel_off[] = "anathema-sandbox-sentinel-0001"; /* evaluator off: the placeholder, as before */
static const char anx_embedded[] = "com.apple.private.sandbox.profile:embedded";
static const char anx_ent_manager[] = "com.apple.private.security.container-manager";
static const char anx_ent_query_all[] = "com.apple.private.sandbox.container-query.all-users";

/* the stand-in's view of "is this process sandboxed": it asked for a profile, or its signature embeds one (the real
 * kext applies that one at exec; wifip2pd never enters one itself) */
static int anx_sbx_is_sandboxed(struct proc *q) {
    lck_mtx_lock(anx_Pl);
    struct anx_proc *e = anx_proc_get(&anx_P, proc_uniqueid(q));
    int hit = e && (e->sbx || e->ctr || e->prof); /* an entry that only holds extensions is not a sandbox */
    lck_mtx_unlock(anx_Pl);
    if (hit) return 1;
    char *s = IOTaskGetEntitlement(proc_task(q), anx_embedded);
    if (!s) return 0;
    kfree_data_external(s, strlen(s) + 1);
    return 1;
}

static void anx_sys_note(int call, uint64_t sub, const char *what, const char *args, int e, const char *ans) {
    char a[24];
    if (!ans) {
        anx_strlcpy(a, e ? "errno " : "0", sizeof a);
        if (e) anx_fmt_i(a + 6, sizeof a - 6, e);
        ans = a;
    }
    anx_note(ANX_SYSCALL, call, sub, what, args, e, ans);
}

/* call 4: the container path of a process (spec/10). ENOTSUP is the ordinary "it has none". */
static int anx_container_path(struct proc *p, user_addr_t arg) {
    struct anx_call4 r;
    char args[72];
    int e = copyin(arg, &r, sizeof r);
    if (e) return e;
    struct proc *q = anx_find((int)r.pid, r.id, r.flags & 1);
    if (!q) return ESRCH;
    if (q != p) {
        kauth_cred_t a = kauth_cred_proc_ref(p), b = kauth_cred_proc_ref(q);
        int same = kauth_cred_getuid(a) == kauth_cred_getuid(b);
        kauth_cred_unref(&a);
        kauth_cred_unref(&b);
        if (!same && proc_suser(p) && !IOTaskHasEntitlement(proc_task(p), anx_ent_query_all)) {
            proc_rele(q);
            return EPERM;
        }
        /* the real one also asks the caller's own profile (container query); there is no evaluator yet */
        anx_sys_note(4, 1, "container_path_other", "caller's profile not asked", 0, "allow (no profile)");
    }
    struct anx_ctr *c = 0;
    lck_mtx_lock(anx_Pl);
    struct anx_proc *ent = anx_proc_get(&anx_P, proc_uniqueid(q));
    if (ent && (c = ent->ctr)) c->refs++;
    lck_mtx_unlock(anx_Pl);
    proc_rele(q);
    if (!c) {
        size_t at = anx_strlcpy(args, q == p ? "own, none" : "pid ", sizeof args);
        if (q != p) anx_fmt_i(args + at, sizeof args - at, (int)r.pid);
        anx_sys_note(4, 3 + (q == p), "container_path", args, ANX_ENOTSUP, "ENOTSUP (no container)");
        return ANX_ENOTSUP;
    }
    e = anx_call4_answer(&r, c->path, c->len, copyout);
    lck_mtx_lock(anx_Pl);
    anx_ctr_drop(c);
    lck_mtx_unlock(anx_Pl);
    if (e) {
        size_t at = anx_strlcpy(args, "pid ", sizeof args);
        at += anx_fmt_i(args + at, sizeof args - at, (int)r.pid);
        at = anx_cat(args, sizeof args, at, " room ");
        anx_fmt_x(args + at, sizeof args - at, r.size);
        anx_sys_note(4, 2, "container_path_copy", args, e, 0);
    }
    return e;
}

/* Gives process q its container unless it has one: 0, EEXIST or ENOMEM. */
static int anx_give_container(struct proc *q, const char *path) {
    struct anx_ctr *c = 0;
    int e = 0;
    lck_mtx_lock(anx_Pl);
    /* a process with an embedded profile is sandboxed from exec on and gets its entry here */
    struct anx_proc *ent = anx_proc_add(&anx_P, proc_uniqueid(q), proc_pid(q));
    if (ent && ent->ctr) e = EEXIST;
    else if (!ent || !(c = anx_ctr_new(path, (uint32_t)strlen(path)))) e = ENOMEM;
    else ent->ctr = c;
    lck_mtx_unlock(anx_Pl);
    return e;
}

/* call 66: gives a sandboxed process its container, once (spec/10) */
static int anx_set_container(struct proc *p, user_addr_t arg) {
    struct anx_call66 r;
    if (!IOTaskHasEntitlement(proc_task(p), anx_ent_manager)) {
        anx_sys_note(66, 0, "set_container", "caller has no container-manager entitlement", EPERM, 0);
        return EPERM;
    }
    int e = copyin(arg, &r, sizeof r);
    if (e) return e;
    struct proc *q = anx_find((int)r.pid, r.id, 1);
    if (!q) {
        anx_say(printf, "AnathemaSandbox: set container: no process %d with id %llu\n", (int)r.pid, r.id);
        return ESRCH;
    }
    size_t done = 0;
    char *path = IOMallocZeroData_external(ANX_CTR_PATH_MAX);
    if (!path) e = ENOMEM;
    else if ((e = copyinstr(r.path, path, ANX_CTR_PATH_MAX, &done))) path[0] = 0;
    const char *why = "";
    if (!e && !anx_sbx_is_sandboxed(q)) e = ANX_ENOTSUP, why = " (not sandboxed)";
    if (!e && (e = anx_give_container(q, path)) == EEXIST) e = ANX_ENOTSUP, why = " (container already set)";
    anx_say(printf, "AnathemaSandbox: container of pid %d: %s -> %d%s\n", (int)r.pid, path ? path : "?", e, why);
    anx_say(kprintf, "AnathemaSandbox: container of pid %d: %s -> %d%s\n", (int)r.pid, path ? path : "?", e, why);
    if (path) IOFreeData(path, ANX_CTR_PATH_MAX);
    proc_rele(q);
    return e;
}

/* Call 0's second half: the container path libsecinit got from secinitd and its length with the NUL (seen in every
 * call 0 of an app-sandboxed process on 27.3; NULL and 0 for a profile without a container). The process names it
 * itself, so it says where the process's files are, not what it may reach. The first container stays. */
static int anx_profile_container(struct proc *p, user_addr_t upath, uint64_t len, int new) {
    if (!upath || !len) return 0;
    if (len > ANX_CTR_PATH_MAX) return EINVAL;
    char *path = IOMallocZeroData_external(ANX_CTR_PATH_MAX + 1);
    if (!path) return ENOMEM;
    int e = copyin(upath, path, len), r = 0;
    if (!e && path[0] != '/') {
        anx_sys_note(0, 2, "profile_container", "not an absolute path", 0, "ignored");
    } else if (!e && (r = anx_give_container(p, path)) != EEXIST) {
        e = r;
    }
    if (e || r || !new) {
        anx_say(printf, "AnathemaSandbox: pid %d container %s -> %d%s\n", proc_pid(p), path, e, r == EEXIST ? " (has one already, kept)" : "");
        anx_say(kprintf, "AnathemaSandbox: pid %d container %s -> %d%s\n", proc_pid(p), path, e, r == EEXIST ? " (has one already, kept)" : "");
    }
    IOFreeData(path, ANX_CTR_PATH_MAX + 1);
    return e;
}

/* call 67: is this process supposed to have a container, has it one */
static int anx_container_expected(struct proc *p, user_addr_t arg) {
    uint64_t out[2], expected, present;
    int e = copyin(arg, out, sizeof out);
    if (e) return e;
    lck_mtx_lock(anx_Pl);
    struct anx_proc *ent = anx_proc_get(&anx_P, proc_uniqueid(p));
    present = ent && ent->ctr;
    lck_mtx_unlock(anx_Pl);
    /* the real bit comes from the profile, which nothing reads yet: an app-sandboxed process always has a container */
    expected = present || (ent && IOTaskHasEntitlement(proc_task(p), "com.apple.security.app-sandbox"));
    if (out[0]) e = copyout(&expected, out[0], 8);
    if (!e && out[1]) e = copyout(&present, out[1], 8);
    anx_sys_note(67, expected * 2 + present, "container_expected", present ? "has one" : "has none", e,
                 expected ? "expected (from the entitlement, not the profile)" : "not expected (profile not read)");
    return e;
}

static int anx_op_number(const char *op) {
    for (int i = 0; i < ANX_SB_OPS; i++)
        if (anx_streq0(op, anx_sb_op_names[i])) return i;
    return -1;
}

/* Call 2 with an operation (spec/14 §2.7): the TARGET's profile is asked, as a hook would. a = the request's first
 * 0x38 bytes: +0x00 answer pointer, +0x08 pid, +0x18 filter type (a kernel filter id in the low byte), +0x20 filter
 * value (a string pointer for path and name filters, the number for integer filters), +0x28 flags, +0x30 id. In
 * report mode the answer stays "allowed", as before; when enforcing a denial writes 1. */
static int anx_check_op(const uint64_t *a, const char *op) {
    int opn = anx_op_number(op);
    if (opn < 0) {
        anx_sys_note(2, anx_log_key(op, 0, 0, 2), "check_unknown_op", op, 0, "0 allow (not evaluated)");
        return 0;
    }
    struct proc *t = anx_find((int)a[1], a[6], !!(a[5] & 0x80000000));
    if (!t) {
        anx_sys_note(2, anx_log_key(op, 0, 0, 5), "check", "no such target", 0, "0 allow (as before)");
        return 0;
    }
    struct anx_ctr *c;
    struct anx_prof *f = anx_prof_get(t, &c);
    if (!f) {
        proc_rele(t);
        char nb[72];
        size_t at = anx_strlcpy(nb, op, 40);
        anx_cat(nb, sizeof nb, at, ": target runs no profile");
        anx_sys_note(2, anx_log_key(op, 0, 0, 3), "check", nb, 0, "0 allow");
        return 0;
    }
    anx_inc(call2);
    int ft = (int)(a[3] & 0xff), ty = anx_sb_type(ft), e = 0, le = 0;
    struct vnode *vp = 0;
    char *val = IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX);
    struct anx_sbq q = { 0 };
    q.op = opn;
    /* A process asking about itself, with no second process named (flags bit 24): the target filter's target is
     * that process (spec/17 §5: siriactionsd's (allow mach-task-name (target self)) lets it ask about itself). Who
     * the target is when another process asks is not settled, so the filter stays false there, as before. */
    if (t == current_proc() && !(a[5] & 0x01000000)) q.target_rel = ANX_TGT_SELF(proc_pid(t) == 1);
    const char *subj = op;
    if (!val) e = ENOMEM;
    else if (ft == ANX_F_PATH || ft == 0xf0) {
        /* a path (or fd) is looked up to a vnode and the subject derived from that vnode, like a hook's (F.9):
         * symlinks followed unless flags bit 3; a failed lookup is no evaluation, the answer is its errno */
        size_t done = 0;
        vfs_context_t ctx = vfs_context_current();
        if (ft == 0xf0) le = vnode_getfromfd(ctx, (int)a[4], &vp);
        else if (!a[4] || copyinstr(a[4], val, ANX_PATH_MAX, &done)) e = EINVAL;
        else le = vnode_lookup(val, (a[5] & 0x8) ? VNODE_LOOKUP_NOFOLLOW : 0, &vp, ctx);
        subj = val;
        if (!e && !le) {
            int len = ANX_PATH_MAX;
            q.file = 1;
            q.vtype = anx_vtype(vp);
            if (vn_getpath(vp, val, &len)) q.path_err = ENOENT;
            else {
                q.plen = anx_fold(val, (uint32_t)strlen(val), val + ANX_PATH_MAX);
                q.path = subj = val + ANX_PATH_MAX;
            }
        } else if (!e) {
            vp = 0;
            if (ft == 0xf0) anx_fmt_i(val, ANX_PATH_MAX, (int64_t)a[4]);
        }
    } else if (ft && ft <= ANX_SB_FILTER_MAX && (ty == 4 || ty == 5 || ty == 6 || ty == 7)) {
        size_t done = 0;
        if (!a[4] || copyinstr(a[4], val, ANX_PATH_MAX, &done)) e = EINVAL;
        else anx_sb_fold_name(ft, val), q.name = val, q.name_id = ft, q.nlen = (uint32_t)strlen(val);
        subj = val;
    } else if (ft && ty == 3) {
        q.num_id = ft;
        q.num = a[4];
        anx_fmt_u(val, ANX_PATH_MAX, a[4]);
        subj = val;
    } else if (ft) {
        /* path by fd / file id (0xf0, 0xf1) and the rest: not built yet */
        anx_fmt_x(val, ANX_PATH_MAX, (uint64_t)ft);
        anx_sys_note(2, anx_log_key(op, 0, ft, 4), "check_filter_not_built", val, 0, "0 allow (not evaluated)");
        e = -1;
    }
    char who[ANX_WHO], asker[ANX_WHO];
    anx_strlcpy(who, proc_best_name(t), sizeof who); /* the name the hooks go by, not the shorter p_comm of proc_name */
    proc_selfname(asker, sizeof asker);
    if (!e && le) {
        /* lookup failed: denied with that errno, logged once per (target, operation) like a rule */
        struct anx_sbr r = { ANX_A_DENY | ANX_A_REPORT, le, -2, 1, 0, 0, 0, 0 };
        int enf = anx_enforcing(t, who);
        anx_report(who, proc_pid(t), opn, subj, &r, enf, asker);
        uint64_t rv = (uint64_t)le;
        if (enf) e = copyout(&rv, a[0], 8);
    } else if (!e) {
        int d = anx_decide_as(c && anx_settings_op(op) ? 1 : -1, t, who, f, c, &q, subj, asker, vp, 0, 0);
        uint64_t one = 1;
        if (d) e = copyout(&one, a[0], 8);
    }
    if (vp) vnode_put(vp);
    if (val) IOFreeData(val, ANX_PATH_MAX + ANX_DPATH_MAX);
    anx_prof_put(f, c);
    int held = anx_enforcing(t, who);
    proc_rele(t);
    /* report mode answers as before: 0, the answer left "allowed" */
    return e > 0 && held ? e : 0;
}

/* ---- call 21, sandbox_check_bulk (bulk.h) ----
 * The answer for a file is what the target would get if it opened the file now: its own profile's where that is enforced
 * (rules this kext can't ask are allowed, as in the hooks), "allowed" where nothing is. So a search hides neither more nor
 * less than the file hooks. Unix rights and ACLs are not looked at, as on a Mac: mds does that itself. */
struct anx_bulk_cx {
    struct proc *t; /* the target, held */
    uint32_t ver;
    struct anx_prof *f; /* its profile and container as they were at the start, held; NULL: nothing is enforced for it */
    struct anx_ctr *c;
    char *buf; /* path, then the folded path */
    uint32_t n, refused;
    char who[ANX_WHO], asker[ANX_WHO];
};

static int anx_bulk_copyin(uint64_t u, void *k, unsigned long n) { return copyin(u, k, n); }
static int anx_bulk_copyinstr(uint64_t u, char *k, unsigned long cap) {
    size_t done = 0;
    return copyinstr(u, k, cap, &done);
}
static int anx_bulk_copyout(const void *k, uint64_t u, unsigned long n) { return copyout(k, u, n); }
static void *anx_bulk_alloc(unsigned long n) { return IOMallocZeroData_external(n); }
static void anx_bulk_free(void *p, unsigned long n) { IOFreeData(p, n); }
static int anx_bulk_stop(void *v) { return proc_issignal(proc_selfpid(), sigmask(SIGKILL)) != 0; }
static int anx_bulk_enforced(void *v) { return ((struct anx_bulk_cx *)v)->f != 0; }

static void anx_bulk_done(void *v) {
    struct anx_bulk_cx *x = v;
    if (x->f) anx_prof_put(x->f, x->c);
    if (x->buf) IOFreeData(x->buf, ANX_PATH_MAX + ANX_DPATH_MAX);
    proc_rele(x->t);
}

static int anx_bulk_target(void *v, int pid, uint32_t ver) {
    struct anx_bulk_cx *x = v;
    if (!(x->t = proc_find(pid))) return ESRCH;
    if ((uint32_t)proc_pidversion(x->t) != ver) return proc_rele(x->t), ESRCH;
    x->ver = ver;
    anx_strlcpy(x->who, proc_best_name(x->t), sizeof x->who);
    x->f = anx_prof_get(x->t, &x->c);
    if (x->f && !anx_enforcing(x->t, x->who)) anx_prof_put(x->f, x->c), x->f = 0;
    if (x->f && !(x->buf = IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX))) return anx_bulk_done(x), ENOMEM;
    return 0;
}

/* an exec changes the pid version, an exit takes the sandbox away */
static int anx_bulk_still(void *v) {
    struct anx_bulk_cx *x = v;
    return !proc_exiting(x->t) && (uint32_t)proc_pidversion(x->t) == x->ver;
}

/* the caller's own sandbox is asked for "sandbox-check" (27.3: a profile that denies it makes the call fail with EPERM) */
static int anx_bulk_may_ask(void *v) {
    struct anx_bulk_cx *x = v;
    struct proc *p = current_proc();
    struct anx_ctr *c;
    struct anx_prof *f = anx_prof_get(p, &c);
    if (!f) return 0;
    struct anx_sbq q = { 0 };
    q.op = anx_op_number("sandbox-check");
    int e = anx_decide(p, x->asker, f, c, &q, x->who, 0, 0, 0, 0);
    anx_prof_put(f, c);
    return e;
}

static int anx_bulk_item(void *v, int op, const struct anx_bulk_item *it) {
    struct anx_bulk_cx *x = v;
    x->n++;
    if (!x->f) return 0;
    struct vnode *vp = 0;
    fsid_t fs;
    fs.val[0] = it->fsid[0], fs.val[1] = it->fsid[1];
    int len = ANX_PATH_MAX, e = vfs_getbyid(&fs, it->oid, &vp, vfs_context_current());
    if (e || !vp) return x->refused++, e ? e : ENOENT;
    struct anx_sbq q = { 0 };
    q.op = op;
    q.file = 1;
    q.vtype = anx_vtype(vp);
    /* vn_getpath only looks in the name cache, and a file just loaded by its number often has no parent there: that would
     * be "no such file" about files that exist. This one asks the file system. Not for a hook inside a file operation (it
     * can deadlock with a forced unmount); this call holds no other vnode. */
    if (vn_getpath_fsenter(vp, x->buf, &len)) {
        anx_inc(no_path);
        q.path_err = ENOENT;
    } else {
        q.plen = anx_fold(x->buf, (uint32_t)strlen(x->buf), x->buf + ANX_PATH_MAX);
        q.path = x->buf + ANX_PATH_MAX;
    }
    e = anx_decide(x->t, x->who, x->f, x->c, &q, q.path ? q.path : "(no path)", x->asker, vp, 0, 0);
    vnode_put(vp);
    if (e) x->refused++;
    return e;
}

static int anx_check_bulk(user_addr_t arg) {
    static const struct anx_bulk_io io = { anx_bulk_copyin, anx_bulk_copyinstr, anx_bulk_copyout, anx_bulk_alloc, anx_bulk_free,
                                           anx_bulk_target, anx_bulk_still, anx_bulk_enforced, anx_op_number, anx_bulk_may_ask,
                                           anx_bulk_item, anx_bulk_stop, anx_bulk_done };
    struct anx_bulk_cx x = { 0 };
    proc_selfname(x.asker, sizeof x.asker);
    int e = anx_bulk_run(&io, &x, arg);
    anx_inc(bulk);
    __atomic_fetch_add(&anx_st.bulk_files, x.n, __ATOMIC_RELAXED);
    __atomic_fetch_add(&anx_st.bulk_refused, x.refused, __ATOMIC_RELAXED);
    return e;
}

/* ---- extensions (spec/14 §3): calls 5, 6, 7 / 80 with the evaluator on ---- */
static uint8_t anx_ext_key[ANX_EXT_KEY]; /* drawn from the kernel's random source once per boot, at start */
static const char anx_ent_user_intent[] = "com.apple.private.security.user-intent-authority";
static const char anx_ent_access_learning[] = "com.apple.private.security.access-learning";

static void anx_ext_note(int call, const char *who, const char *cls, int type, const char *what, const char *data, int e) {
    char args[72];
    size_t at = anx_strlcpy(args, cls, sizeof args);
    if (data) {
        size_t dl = strlen(data);
        at = anx_cat(args, sizeof args, at, " ");
        anx_cat(args, sizeof args, at, dl > 40 ? data + dl - 40 : data);
    }
    char ans[24];
    anx_strlcpy(ans, e ? "error " : "0", sizeof ans);
    if (e) anx_fmt_i(ans + 6, sizeof ans - 6, e);
    anx_note(ANX_EXTENSION, call, anx_log_key(cls, type, e, (uint64_t)(uintptr_t)what[0]), what, args, e, ans);
    (void)who;
}

/* the resolved (real) path of a file to issue for into out (ANX_PATH_MAX): an existing file's vnode path; a file not
 * there yet: its directory's real path and the last name (a save panel issues before the file exists). vpp gets the
 * file's vnode (or the directory's) with a reference. 0 or an errno. */
static int anx_ext_resolve(char *path, char *out, struct vnode **vpp, int *parent) {
    vfs_context_t ctx = vfs_context_current();
    int len = ANX_PATH_MAX, e = vnode_lookup(path, 0, vpp, ctx);
    *parent = 0;
    if (!e) {
        if (vn_getpath(*vpp, out, &len)) e = ENOENT, vnode_put(*vpp), *vpp = 0;
        return e;
    }
    *vpp = 0;
    size_t n = strlen(path), k = n;
    while (k > 0 && path[k - 1] != '/') k--;
    const char *last = path + k; /* never empty, "." or "..": what is issued for lies below the directory */
    if (e != ENOENT || k == 0 || k == n || anx_streq0(last, ".") || anx_streq0(last, "..")) return e;
    /* the directory with its '/', which is "/" itself for a name right under it; the path is whole again afterwards */
    char c0 = path[k];
    path[k] = 0;
    e = vnode_lookup(path, 0, vpp, ctx);
    path[k] = c0;
    if (e) return *vpp = 0, e;
    if (vn_getpath(*vpp, out, &len)) return vnode_put(*vpp), *vpp = 0, ENOENT;
    size_t ol = strlen(out), ll = strlen(last);
    if (ol + 1 + ll >= ANX_PATH_MAX) return vnode_put(*vpp), *vpp = 0, ENAMETOOLONG;
    if (ol != 1) out[ol++] = '/';
    for (size_t i = 0; i <= ll; i++) out[ol + i] = last[i];
    *parent = 1;
    return 0;
}

/* Every refused extension call is printed on serial (the log table's per-second limit hid them in a boot burst), up to
 * a cap. What 27.3 refuses every process, sandboxed or not (tried there), is refused in report mode too: a token for a process that does not exist or
 * has another pid version (ESRCH), one for a file whose directory is not there (ENOENT), consuming a token that is no
 * token of this boot (EINVAL) or another process's (EPERM). The rest (flags whose meaning is not settled, the issuer's own
 * profile) is only reported there ("would"). */
static int anx_xlog_left = 600;
/* pid binding (spec/14 §3.1, §3.3): a token issued for a process is refused by every other one, and none is issued for a
 * process that does not exist, whether the processes are enforced or not. This needs m27aot to pass an audit_token_t by
 * value (#432): without it secinitd names pid 32764 for every app's container. ansb_ext_bind=0 TURNS THE CHECK OFF (it
 * only logs): for a system volume translated before #432. */
static int anx_ext_bind = 1;
#define anx_xlog(...) do { if (anx_left(&anx_xlog_left)) kprintf(__VA_ARGS__); } while (0)

/* call 5: copyin 0x38 = {+0 class, +8 type, +0x10 path / name, +0x18 flags, +0x20 token buffer (0x3ff0 bytes,
 * libsandbox 27.3), +0x28 pid, +0x30 pid version} */
static int anx_ext_issue_call(struct proc *p, const uint64_t *a) {
    char who[ANX_WHO], cls[ANX_EXT_CLASS_MAX + 1];
    size_t done = 0;
    proc_selfname(who, sizeof who);
    int enf = anx_enforcing(p, who), pid0 = proc_pid(p);
    if (!a[4]) return EINVAL;
    if (!a[0] || copyinstr(a[0], cls, sizeof cls, &done) || done < 2) anx_strlcpy(cls, "?", sizeof cls);
    uint64_t fl = a[3];
    int type = (int)a[1];
    struct anx_xreq r = anx_ext_issue_request(a[1], fl, a[5], a[6],
                                              (fl & ANX_XI_INTENT) && IOTaskHasEntitlement(proc_task(p), anx_ent_user_intent),
                                              (fl & ANX_XI_LEARN) && IOTaskHasEntitlement(proc_task(p), anx_ent_access_learning));
    int e = cls[0] == '?' ? EINVAL : r.e, why = cls[0] == '?' ? 0 : r.why;
    if (!e && (fl & ANX_XI_PID)) {
        struct proc *t = proc_find((int)a[5]);
        if (!t && anx_ext_bind) e = ESRCH, why = 3;
        else if (t && (fl & ANX_XI_PIDVER) && (uint32_t)proc_pidversion(t) != r.pidver) {
            if (anx_ext_bind) e = ESRCH, why = 4;
            else anx_xlog("AnathemaSandbox: %d %s: extension issue bound to pid %llu version %llu, which has version %d (binding off)\n", pid0, who, a[5], a[6], proc_pidversion(t));
        }
        else if (!t) anx_xlog("AnathemaSandbox: %d %s: extension issue bound to pid %llu, no such process (binding off)\n", pid0, who, a[5]);
        if (t) proc_rele(t);
    }
    if (e) {
        int refuse = enf || e == ESRCH || type < 0 || type > ANX_EXT_GENERIC;
        anx_xlog("AnathemaSandbox: %s %d %s: extension issue refused %d (type %llu flags 0x%llx class %s why %d pid %llu)\n",
                 refuse ? "" : "would:", pid0, who, e, a[1], fl, cls, why, a[5]);
        if (refuse) return e;
        e = 0;
        r.flags &= ANX_XI_KNOWN;
    }
    if (r.unmarked) anx_xlog("AnathemaSandbox: %d %s: ignoring user intent of an issuer without the entitlement (pid %llu)\n", pid0, who, a[5]);
    /* data: path (file) or name; a generic one may have none */
    size_t dcap = type == ANX_EXT_FILE ? ANX_TOKEN_MAX : 0x400;
    char *b = IOMallocZeroData_external(2 * ANX_TOKEN_MAX + ANX_DPATH_MAX);
    if (!b) return ENOMEM;
    char *data = b, *tok = b + ANX_TOKEN_MAX, *fold = tok + ANX_TOKEN_MAX;
    const char *dp = 0;
    struct vnode *vp = 0;
    int parent = 0;
    if (a[2] && copyinstr(a[2], data, dcap, &done)) e = EINVAL;
    else if (!a[2] && type != ANX_EXT_GENERIC) e = EINVAL;
    else if (a[2]) dp = data;
    if (!e && type == ANX_EXT_FILE) {
        /* file tokens name the resolved path (§3.1); tok is free until the token is made */
        int le = anx_ext_resolve(data, tok, &vp, &parent);
        if (!le) anx_strlcpy(data, tok, ANX_TOKEN_MAX);
        else {
            anx_xlog("AnathemaSandbox: %d %s: extension issue for %s: lookup %d\n", pid0, who, data, le);
            e = le;
        }
        dp = data;
    }
    /* the issuer must be allowed by its own sandbox (file-issue / mach-issue / iokit-issue / generic-issue) */
    struct anx_ctr *c;
    struct anx_prof *f = e ? 0 : anx_prof_get(p, &c);
    if (f) {
        struct anx_sbq q = { 0 };
        uint32_t plen = 0;
        if (type == ANX_EXT_FILE) {
            anx_strlcpy(fold, dp, ANX_PATH_MAX);
            plen = anx_fold(fold, (uint32_t)strlen(fold), tok);
        }
        anx_ext_issue_question(&q, type, tok, plen, type != ANX_EXT_FILE ? 0 : parent ? 1 : anx_vtype(vp), dp);
        e = anx_decide(p, who, f, c, &q, q.path ? q.path : dp ? dp : cls, 0, vp, parent, cls);
        anx_prof_put(f, c);
    }
    if (vp) vnode_put(vp);
    size_t n = 0;
    if (!e) {
        n = anx_token_make(anx_ext_key, tok, ANX_TOKEN_MAX, type, anx_ext_token_flags(r.flags), r.pid, r.pidver, cls, strlen(cls),
                           dp, dp ? strlen(dp) : 0);
        if (!n) e = ENAMETOOLONG;
        else if (copyout(tok, a[4], n + 1)) e = EFAULT;
    }
    if (e) anx_xlog("AnathemaSandbox: %d %s: extension issue failed %d (class %s)\n", pid0, who, e, cls);
    anx_ext_note(5, who, cls, type, "extension_issue", dp, e);
    IOFreeData(b, 2 * ANX_TOKEN_MAX + ANX_DPATH_MAX);
    return e;
}

#define ANX_EXT_HANDLE_NONE 0x7fffffffull
/* call 6: copyin 0x18 = {+0 token, +8 its length (0: nothing to do), +0x10 where the handle goes} */
static int anx_ext_consume_call(struct proc *p, const uint64_t *a) {
    char who[ANX_WHO];
    proc_selfname(who, sizeof who);
    int pid0 = proc_pid(p);
    if (!a[1]) return 0;
    char *b = IOMallocZeroData_external(ANX_TOKEN_MAX + ANX_DPATH_MAX);
    if (!b) return ENOMEM;
    size_t done = 0;
    struct anx_token k;
    uint64_t h = 0;
    struct anx_proc *x;
    int e = !a[0] || a[1] >= ANX_TOKEN_MAX || copyinstr(a[0], b, (size_t)a[1] + 1, &done) ? EINVAL : 0;
    if (!e) e = anx_token_parse(anx_ext_key, b, strlen(b), &k);
    if (e) {
        anx_xlog("AnathemaSandbox: %d %s: extension consume refused %d: invalid token (length %llu: %.100s)\n", pid0, who, e, a[1], b);
        anx_ext_note(6, who, "?", -1, "extension_consume_invalid", 0, e);
        goto out;
    }
    char cls[ANX_EXT_CLASS_MAX + 1];
    for (uint32_t i = 0; i < k.cl; i++) cls[i] = k.cls[i];
    cls[k.cl] = 0;
    /* A process without a sandbox keeps nothing (27.3, tried there). Only a file's token is checked for its process first. */
    const int boxed = anx_sbx_is_sandboxed(p);
    if (!boxed && k.type != ANX_EXT_FILE) goto unboxed;
    if ((e = anx_token_bound_ok(&k, (uint32_t)proc_pid(p), (uint32_t)proc_pidversion(p)))) {
        anx_xlog("AnathemaSandbox: %s %d %s: forbidden-extension-process-mismatch (%s; token pid %u version %u flags 0x%x, "
                 "own version %d)%s\n", anx_ext_bind ? "" : "would:", pid0, who, cls, k.pid, k.pidver, k.flags,
                 proc_pidversion(p), anx_ext_bind ? "" : " binding off");
        anx_ext_note(6, who, cls, k.type, "extension_consume_mismatch", 0, e);
        if (anx_ext_bind) goto out;
        e = 0;
    }
    if (!boxed) {
    unboxed:
        /* 27.3 says handle 0 here. Some programs take 0 for a failure (sharingd asks again and again): they get a handle
         * that names nothing instead. No set counts up to it */
        h = ANX_EXT_HANDLE_NONE;
        anx_ext_note(6, who, cls, k.type, "extension_consume", "no sandbox, nothing kept", 0);
        goto out;
    }
    struct anx_ctr *c;
    struct anx_prof *f = anx_prof_get(p, &c);
    if (f) {
        struct anx_sbq q = { 0 };
        q.op = 6; /* consume-extension */
        e = anx_decide(p, who, f, c, &q, cls, 0, 0, 0, cls);
        anx_prof_put(f, c);
        if (e) goto out;
    }
    /* a file's path is kept folded like the subject paths it is compared with */
    char *d = b + ANX_TOKEN_MAX;
    const char *data = k.data;
    uint32_t dl = k.dl;
    if (k.type == ANX_EXT_FILE) {
        char tmp[ANX_PATH_MAX];
        if (dl >= sizeof tmp) {
            e = ENAMETOOLONG;
            goto out;
        }
        for (uint32_t i = 0; i < dl; i++) tmp[i] = k.data[i];
        tmp[dl] = 0;
        dl = anx_fold(tmp, dl, d);
        data = d;
    }
    const uint32_t uid = anx_uid(p);
    lck_mtx_lock(anx_Pl);
    if ((x = anx_proc_add(&anx_P, proc_uniqueid(p), proc_pid(p)))) x->ext.uid = uid;
    h = x ? anx_ext_add(&x->ext, k.type, k.flags, k.sig, cls, k.cl, data ? data : "", data ? dl : 0) : 0;
    lck_mtx_unlock(anx_Pl);
    if (!h) e = ENOMEM, anx_inc(ext_full); /* or more than a process may hold (ext.h) */
    anx_ext_note(6, who, cls, k.type, "extension_consume", data, e);
out:
    if (e) anx_xlog("AnathemaSandbox: %d %s: extension consume failed %d\n", pid0, who, e);
    if (!e && a[2] && copyout(&h, a[2], 8)) e = EFAULT;
    IOFreeData(b, ANX_TOKEN_MAX + ANX_DPATH_MAX);
    return e;
}

/* calls 7 / 80: copyin 0x18 = {+0 handle, +8 a 0x40-byte descriptor (the token's hex signature), +0x10 a path} */
static int anx_ext_release_call(struct proc *p, const uint64_t *a, int call) {
    char who[ANX_WHO];
    proc_selfname(who, sizeof who);
    lck_mtx_lock(anx_Pl);
    struct anx_proc *x = anx_proc_get(&anx_P, proc_uniqueid(p));
    int has = x && !anx_ext_none(&x->ext);
    lck_mtx_unlock(anx_Pl);
    if (!has) return 0; /* nothing consumed: nothing to release (as before) */
    uint8_t sig[32], *sp = 0;
    char *b = 0, *path = 0;
    uint32_t pl = 0;
    int e = 0, last = 0;
    if (!a[0] && a[1]) {
        char hex[0x40];
        uint64_t v;
        if (copyin(a[1], hex, sizeof hex)) return EFAULT;
        for (int i = 0; i < 32 && !e; i++) {
            if (anx_unhex(hex + 2 * i, 2, &v)) e = EINVAL;
            sig[i] = (uint8_t)v;
        }
        sp = sig;
    } else if (!a[0] && a[2]) {
        size_t done = 0;
        struct vnode *vp = 0;
        if (!(b = IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX))) return ENOMEM;
        if (copyinstr(a[2], b, ANX_PATH_MAX, &done)) e = EINVAL;
        else if (!vnode_lookup(b, 0, &vp, vfs_context_current())) {
            int len = ANX_PATH_MAX;
            char tmp[ANX_PATH_MAX];
            if (!vn_getpath(vp, tmp, &len)) anx_strlcpy(b, tmp, ANX_PATH_MAX);
            vnode_put(vp);
        }
        if (!e) {
            pl = anx_fold(b, (uint32_t)strlen(b), b + ANX_PATH_MAX);
            path = b + ANX_PATH_MAX;
        }
    }
    if (!e) {
        lck_mtx_lock(anx_Pl);
        x = anx_proc_get(&anx_P, proc_uniqueid(p));
        e = x ? anx_ext_release(&x->ext, a[0], sp, path, pl, &last) : 0;
        lck_mtx_unlock(anx_Pl);
    }
    if (b) IOFreeData(b, ANX_PATH_MAX + ANX_DPATH_MAX);
    anx_ext_note(call, who, a[0] ? "by handle" : sp ? "by signature" : "by path", 0, "extension_release", 0, e);
    if (e) {
        /* an extension we do not hold (a report-mode handle that names nothing, or one released already) */
        anx_xlog("AnathemaSandbox: %d %s: extension release %llu: %d\n", proc_pid(p), who, a[0], e);
        if (!anx_enforcing(p, who)) e = 0;
    }
    return e;
}

/* ---- call 51: what the exec's attribute named (spec/17 §2.1); secinitd asks for the profile name ---- */
static int anx_spawnattrs_query(struct proc *p, user_addr_t arg) {
    struct anx_call51 r;
    char args[72], val[ANX_SA_CTR_MAX];
    uint64_t room = 0;
    const char *s = 0;
    int e = copyin(arg, &r, sizeof r);
    if (e) return e;
    if (r.selector > 1) return EINVAL;
    struct proc *q = proc_find((int)r.pid);
    if (q && q != p && proc_suser(p) && !csproc_get_platform_binary(p)) {
        kauth_cred_t a = kauth_cred_proc_ref(p), b = kauth_cred_proc_ref(q);
        int same = kauth_cred_getuid(a) == kauth_cred_getuid(b);
        kauth_cred_unref(&a);
        kauth_cred_unref(&b);
        if (!same) {
            proc_rele(q);
            anx_sys_note(51, anx_log_key("other user", 0, 0, r.selector), "spawnattrs_query", "another user's process", EPERM, "EPERM");
            return EPERM;
        }
    }
    if (q && (uint32_t)proc_pidversion(q) != (uint32_t)r.pidversion) {
        proc_rele(q);
        q = 0;
    }
    size_t at = anx_strlcpy(args, r.selector ? "container id of pid " : "profile name of pid ", sizeof args);
    at += anx_fmt_i(args + at, sizeof args - at, (int64_t)r.pid);
    if (!q) {
        at = anx_cat(args, sizeof args, at, " version ");
        anx_fmt_x(args + at, sizeof args - at, r.pidversion);
        anx_sys_note(51, anx_log_key("esrch", 0, 0, r.selector), "spawnattrs_query", args, ESRCH, "ESRCH (no such pid + version)");
        return ESRCH;
    }
    lck_mtx_lock(anx_Pl);
    e = anx_call51_pick(anx_proc_get(&anx_P, proc_uniqueid(q)), r.selector, &s);
    if (!e) anx_strlcpy(val, s, sizeof val);
    lck_mtx_unlock(anx_Pl);
    proc_rele(q);
    if (!e && !(e = copyin(r.size, &room, sizeof room))) {
        size_t done = 0;
        if (!(e = copyoutstr(val, r.buf, room, &done))) {
            uint64_t d = done;
            e = copyout(&d, r.size, sizeof d);
        }
    }
    if (!e) {
        at = anx_cat(args, sizeof args, at, ": ");
        anx_cat(args, sizeof args, at, val);
    }
    anx_sys_note(51, anx_log_key(e ? "" : val, 0, e, r.selector), "spawnattrs_query", args, e, e == ANX_ENODATA ? "ENODATA (none)" : 0);
    return e;
}

/* ---- call 75: register a protected app container (spec/17 §2.3) ----
 * The index is kept in memory only: writing /private/var/db/Sandbox/containers is not done. Nothing here reads it
 * yet (filters process/vnode-in-app-container, call 77). */
static struct anx_pac *anx_pacs;
static int anx_npac, anx_pac_persist_noted;
static int anx_register_app_container(struct proc *p, user_addr_t arg) {
    int64_t v;
    int fd, e;
    struct vnode *vp = 0;
    if (!IOTaskHasEntitlement(proc_task(p), "com.apple.private.security.appcontainer-authority")) {
        anx_sys_note(75, 1, "app_container_register", "no appcontainer-authority entitlement", EPERM, 0);
        return EPERM;
    }
    if ((e = copyin(arg, &v, sizeof v))) return e;
    if ((e = anx_call75_fd(v, &fd))) return e;
    if ((e = vnode_getfromfd(vfs_context_current(), fd, &vp))) return e;
    char *b = IOMallocZeroData_external(ANX_PATH_MAX + ANX_DPATH_MAX);
    int len = ANX_PATH_MAX;
    if (vnode_vtype(vp) != VDIR) e = ANX_ENOTSUP;
    else if (!b) e = ENOMEM;
    else if (vn_getpath(vp, b, &len)) e = ENOENT;
    vnode_put(vp);
    if (!e) {
        uint32_t fl = anx_fold(b, (uint32_t)strlen(b), b + ANX_PATH_MAX);
        lck_mtx_lock(anx_Pl);
        e = anx_pac_add(&anx_pacs, &anx_npac, b + ANX_PATH_MAX, fl);
        lck_mtx_unlock(anx_Pl);
        if (!e) printf("AnathemaSandbox: registered app container for %s%s\n", b + ANX_PATH_MAX,
                       anx_pac_persist_noted++ ? "" : " (index kept in memory, not written to /private/var/db/Sandbox/containers)");
        else if (e != EEXIST) printf("AnathemaSandbox: failed to register app container for %s: %d\n", b + ANX_PATH_MAX, e);
    }
    anx_sys_note(75, (uint64_t)e << 1, "app_container_register", e == ANX_ENOTSUP ? "not a directory" : "", e,
                 !e ? "0 registered" : e == EEXIST ? "EEXIST (registered already)" : 0);
    if (b) IOFreeData(b, ANX_PATH_MAX + ANX_DPATH_MAX);
    return e;
}

int anx_sbx_syscall(struct proc *p, int call, user_addr_t arg) {
    uint64_t a[7], one = 1;
    char args[72], t[24];
    size_t at;
    int e;
    if (call == 22 || call == 1) {
        /* a built-in by name (spec/14 §4): +0x00 of the request is the name */
        uint64_t np = 0;
        char name[ANX_BUILTIN_NAME_MAX];
        size_t done = 0;
        if ((e = copyin(arg, &np, sizeof np))) return e;
        if ((e = copyinstr(np, name, sizeof name, &done))) return e == ENAMETOOLONG ? EINVAL : e;
        int known = anx_builtin_known(name);
        if (call == 22) {
            e = anx_eval_on ? anx_call22_answer(name) : 0;
            anx_sys_note(22, anx_log_key(name, 0, 0, 22), "builtin_query", name, e,
                         known ? "0 (a 27.3 built-in)" : e ? "ENOENT (not a 27.3 built-in)" : "0 (evaluator off)");
            return e;
        }
        if (!known && anx_eval_on) {
            anx_sys_note(1, anx_log_key(name, 0, 0, 1), "set_builtin_profile", name, EINVAL, "EINVAL (not a 27.3 built-in)");
            return EINVAL;
        }
    }
    if (call == 0 || call == 1) {
        /* set userland profile (0) / kext built-in profile (1): nothing is applied, the process is only recorded */
        uint64_t r[4] = { 0, 0, 0, 0 };
        if (!call) {
            if ((e = copyin(arg, r, sizeof r))) return e;
            if (r[1] > ANX_PROFILE_MAX) return EINVAL;
            if (anx_eval_on) return anx_set_profile(p, r);
        }
        int new = anx_sbx_record(p);
        if (new < 0) return ENOMEM;
        at = anx_strlcpy(args, new ? "recorded" : "already sandboxed", sizeof args);
        if (!call) {
            at = anx_cat(args, sizeof args, at, ", bytes ");
            at += anx_fmt_i(args + at, sizeof args - at, r[1]);
            if ((e = anx_profile_container(p, r[2], r[3], new))) return e;
        }
        anx_sys_note(call, new, call ? "set_builtin_profile" : "set_profile", args, 0, "0 (profile not applied)");
        return 0;
    }
    if (call == 4) return anx_container_path(p, arg);
    if (call == 51 && anx_eval_on) return anx_spawnattrs_query(p, arg);
    if (call == 75 && anx_eval_on) return anx_register_app_container(p, arg);
    if (call == 66) return anx_set_container(p, arg);
    if (call == 67) return anx_container_expected(p, arg);
    if (call == 21) return anx_check_bulk(arg);
    /* the numbers the real dispatcher has no handler for answer ENOTSUP, as there (spec/05 Q5) */
    if (anx_call_unsupported(call)) {
        at = anx_strlcpy(args, "unsupported n ", sizeof args);
        at += anx_fmt_i(args + at, sizeof args - at, call);
        anx_fmt_x(t, sizeof t, arg);
        at = anx_cat(args, sizeof args, at, " arg ");
        anx_strlcpy(args + at, t, sizeof args - at);
        anx_sys_note(call, 0, "call", args, ANX_ENOTSUP, 0);
        return ANX_ENOTSUP;
    }
    /* calls 2 and 5 pass 0x38 bytes, 6, 7 and 80 only 0x18: copy in no more than was passed */
    int ext = anx_eval_on && (call == 5 || call == 6 || call == 7 || call == 80);
    if (call != 2 && call != 5 && call != 6 && !ext) {
        at = anx_strlcpy(args, "n ", sizeof args);
        at += anx_fmt_i(args + at, sizeof args - at, call);
        anx_fmt_x(t, sizeof t, arg);
        at = anx_cat(args, sizeof args, at, " arg ");
        anx_strlcpy(args + at, t, sizeof args - at);
        anx_sys_note(call, 0, "call", args, 0, 0);
        return 0;
    }
    if ((e = copyin(arg, a, call == 6 || call == 7 || call == 80 ? 0x18 : sizeof a))) {
        anx_sys_note(call, 0, "copyin_failed", "", 0, "0 (as the stand-in)");
        return 0;
    }
    if (ext) return call == 5 ? anx_ext_issue_call(p, a) : call == 6 ? anx_ext_consume_call(p, a) : anx_ext_release_call(p, a, call);
    /* evaluator off (ansb_eval=0), as before it: extension issue (5): the sentinel string serves as the token, written to the 0x3ff0-byte buffer libsandbox
     * (27.3) always passes at +0x20; consume (6): handle 1 at +0x10. Nothing is enforced, so the access an extension
     * would grant is already there. An unwritable buffer is EFAULT, a NULL one EINVAL, so libsandbox reports it. */
    if (call == 5) {
        e = !a[4] ? EINVAL : copyout(anx_sentinel_off, a[4], sizeof anx_sentinel_off) ? EFAULT : 0;
        anx_note(ANX_EXTENSION, 5, 0, "extension_issue", "", e, e ? "error" : "0 placeholder token");
        return e;
    }
    if (call == 6) {
        e = !a[2] ? EINVAL : copyout(&one, a[2], 8) ? EFAULT : 0;
        anx_note(ANX_EXTENSION, 6, 0, "extension_consume", "", e, e ? "error" : "0 handle 1");
        return e;
    }
    /* call 2, sandbox_check: +0x00 answer pointer (u64, nonzero = denied), +0x08 pid, +0x10 operation (NULL = is
     * it sandboxed at all), +0x18 filter type, +0x20 filter value, +0x28 flags (0x80000000: +0x30 is a unique id).
     * libsandbox reads the answer only when the call returns 0. */
    if (a[2]) {
        char op[64];
        size_t done = 0;
        if (copyinstr(a[2], op, sizeof op, &done)) anx_strlcpy(op, "?", sizeof op);
        at = anx_strlcpy(args, "pid ", sizeof args);
        at += anx_fmt_i(args + at, sizeof args - at, (int)a[1]);
        at = anx_cat(args, sizeof args, at, " op ");
        anx_cat(args, sizeof args, at, op);
        if (anx_call2_is_approval(a)) {
            /* approval-policy query: the OUT length pointer is at +0x48, past the 0x38 bytes read above */
            uint64_t r[ANX_CALL2_REQ_LEN / 8];
            e = copyin(arg, r, sizeof r);
            if (!e) e = anx_call2_approval_unrestricted(r, copyout);
            /* the same form carries the question where an app's settings are: that one is for its profile */
            if (!e && anx_eval_on && anx_settings_op(op)) return anx_check_op(a, op);
            anx_sys_note(2, anx_log_key(op, 0, 0, 1), "approval_query", args, e,
                         e ? "copy error" : "0, not restricted, no category (no profile)");
            return e;
        }
        if (anx_eval_on) return anx_check_op(a, op);
        anx_sys_note(2, anx_log_key(op, 0, 0, 0), "check", args, 0, "0 allow (no profile)");
        return 0;
    }
    struct proc *q = anx_find((int)a[1], a[6], !!(a[5] & 0x80000000));
    if (!q) {
        anx_sys_note(2, 1, "check_sandboxed", "no such pid", 0, "0 (answer left as is)");
        return 0;
    }
    int hit = anx_sbx_is_sandboxed(q);
    proc_rele(q);
    if (hit) copyout(&one, a[0], 8);
    anx_sys_note(2, 2 + hit, "check_sandboxed", hit ? "recorded or embedded profile" : "not recorded", 0,
                 hit ? "0, answer 1 (sandboxed)" : "0, answer left 0");
    return 0;
}

/* ---- the five functions Quarantine imports, with the real signatures (spec/05 Q1, Q2) ---- */
static void anx_export_note(int id, uint64_t sub, const char *name, const char *args, int answer, const char *ans) {
    anx_note(ANX_EXPORT, id, sub, name, args, answer, ans);
}

typedef void *(*anx_resp_ptr_fn)(void *identity);
typedef void *(*anx_resp_pid_fn)(void *identity, int which);
static void *anx_resp[ANX_RESP_SLOTS];
static int anx_resp_set;

/* Called once, from Quarantine's policy_init, with a 16-pointer table on its stack: the first 15 are copied (the
 * table itself does not outlive the call), and only the first registration counts. */
__attribute__((visibility("default"))) void sandbox_set_responsibility_functions(void *const *table) {
    char args[72];
    size_t at;
    int n = 0;
    if (!table || !__sync_bool_compare_and_swap(&anx_resp_set, 0, 1)) {
        anx_export_note(1, 1, "sandbox_set_responsibility_functions", table ? "second call" : "NULL table", 0,
                        "ignored (first registration kept)");
        return;
    }
    for (int i = 0; i < ANX_RESP_SLOTS; i++) n += !!(anx_resp[i] = table[i]);
    at = anx_strlcpy(args, "slots copied, non-NULL ", sizeof args);
    anx_fmt_i(args + at, sizeof args - at, n);
    printf("AnathemaSandbox: Quarantine's responsibility functions: %d of %d set\n", n, ANX_RESP_SLOTS);
    anx_export_note(1, 0, "sandbox_set_responsibility_functions", args, 0, "kept (first 15 slots)");
}

/* Quarantine asks whether the subject may do operation index op (0..4) on vp; name is e.g. an xattr name. There is
 * no profile evaluator yet, so every valid index is allowed, as before; an index past the table is EINVAL, as the
 * real one answers. */
__attribute__((visibility("default"))) int sandbox_check_vnode(void *cred, unsigned int op, void *vp, void *ctx,
                                                              const char *name) {
    char args[72];
    size_t at = anx_strlcpy(args, "op ", sizeof args);
    int e = op >= ANX_CHECK_VNODE_OPS ? EINVAL : 0;
    at += anx_fmt_i(args + at, sizeof args - at, op);
    at = anx_cat(args, sizeof args, at, (cred == 0 || cred == (void *)-1) ? " no cred" : " cred");
    if (name) {
        at = anx_cat(args, sizeof args, at, " ");
        anx_strlcpy(args + at, name, sizeof args - at < 40 ? sizeof args - at : 40);
    }
    anx_export_note(2, op < ANX_CHECK_VNODE_OPS ? op : ANX_CHECK_VNODE_OPS, "sandbox_check_vnode", args, e,
                    e ? "EINVAL (op index)" : "0 allow (no profile)");
    return e;
}

/* True only for a Trash or TemporaryItems storage class on a volume without native xattrs (spec/05 Q1.3); which
 * name is meant by "storage class" is not known yet (QUESTIONS.md Q9), so it says false, as before. */
__attribute__((visibility("default"))) int sandbox_requires_quarantine_for_vnode(void *vp) {
    anx_export_note(3, 0, "sandbox_requires_quarantine_for_vnode", "", 0, "false (storage class not checked)");
    return 0;
}

/* Quarantine calls it at exec with the responsibility identity it built and a pointer into that identity; the label
 * goes into *out (NULL when there is no memory), the return is always 0. */
__attribute__((visibility("default"))) int sandbox_responsibility_label_alloc(void *identity, void **out) {
    const uint8_t *pid = 0;
    uint8_t *label = IOMallocZeroData_external(ANX_LABEL_LEN);
    if (identity && anx_resp[ANX_RESP_GET_PERSISTENT_IDENTIFIER])
        pid = ((anx_resp_pid_fn)anx_resp[ANX_RESP_GET_PERSISTENT_IDENTIFIER])(identity, 0);
    if (label) anx_label_fill(label, pid);
    if (out) *out = label;
    anx_export_note(4, label ? (pid ? 0 : 1) : 2, "sandbox_responsibility_label_alloc",
                    pid ? "persistent id set, exception ids zero" : "no persistent id, all zero", 0,
                    label ? "0, label in *out" : "0, *out NULL (no memory)");
    return 0;
}

__attribute__((visibility("default"))) void sandbox_responsibility_label_free(void *label) {
    anx_export_note(5, !label, "sandbox_responsibility_label_free", "", 0, label ? "freed" : "NULL, nothing");
    if (label) IOFreeData(label, ANX_LABEL_LEN);
}

/* ---- sysctls: security.mac.sandbox.{sentinel, unimpl, unimpl_serial} ---- */
SYSCTL_DECL(_security_mac);
SYSCTL_NODE(_security_mac, OID_AUTO, sandbox, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "AnathemaSandbox");
static char anx_sentinel_val[sizeof anx_sentinel_off];
/* libsandbox reads it to build extension tokens (cfprefsd exits 254 without it) */
SYSCTL_STRING(_security_mac_sandbox, OID_AUTO, sentinel, CTLFLAG_RD | CTLFLAG_LOCKED, anx_sentinel_val, sizeof anx_sentinel_val, "");
SYSCTL_INT(_security_mac_sandbox, OID_AUTO, unimpl_serial, CTLFLAG_RW | CTLFLAG_LOCKED, &anx_L.serial, 0,
           "print new unimplemented-call entries to the kernel log");

/* both logs are for root only (EPERM), like the profile below */
static int anx_sysctl_unimpl SYSCTL_HANDLER_ARGS {
    if (proc_suser(current_proc())) return EPERM;
    char line[320];
    size_t len = anx_log_header(&anx_L, line, sizeof line);
    int e = SYSCTL_OUT(req, line, len);
    for (int i = 0; i < ANX_LOG_SLOTS && !e; i++) {
        const struct anx_log_ent *ent = &anx_L.ent[i];
        if (!__atomic_load_n(&ent->key, __ATOMIC_ACQUIRE)) continue;
        len = anx_log_line(ent, line, sizeof line);
        e = SYSCTL_OUT(req, line, len);
    }
    return e ? e : SYSCTL_OUT(req, "", 1);
}
SYSCTL_PROC(_security_mac_sandbox, OID_AUTO, unimpl, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
            anx_sysctl_unimpl, "A", "AnathemaSandbox: everything answered without being implemented");

static int anx_sysctl_denies SYSCTL_HANDLER_ARGS {
    if (proc_suser(current_proc())) return EPERM;
    char line[320];
    size_t len = anx_log_header(&anx_D, line, sizeof line);
    int e = SYSCTL_OUT(req, line, len);
    for (int i = 0; i < ANX_LOG_SLOTS && !e; i++) {
        const struct anx_log_ent *ent = &anx_D.ent[i];
        if (!__atomic_load_n(&ent->key, __ATOMIC_ACQUIRE)) continue;
        len = anx_log_line(ent, line, sizeof line);
        e = SYSCTL_OUT(req, line, len);
    }
    return e ? e : SYSCTL_OUT(req, "", 1);
}
SYSCTL_PROC(_security_mac_sandbox, OID_AUTO, denies, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
            anx_sysctl_denies, "A", "AnathemaSandbox: what the profiles deny (count per process, operation, subject)");

static int anx_sysctl_eval SYSCTL_HANDLER_ARGS {
    char b[480];
    const uint32_t *v = &anx_st.profiles;
    static const char *const names[] = { "profiles", "parse_failed", "applied", "same", "reinit", "evals", "would_deny",
                                         "denied", "unsure", "no_path", "call2", "ext_full", "bulk", "bulk_files", "bulk_refused" };
    size_t at = anx_strlcpy(b, anx_eval_on ? (anx_enforce ? "enforce" : "report") : "off", sizeof b);
    if (anx_enforce_proc[0]) {
        at = anx_cat(b, sizeof b, at, " (only ");
        at = anx_cat(b, sizeof b, at, anx_enforce_proc);
        at = anx_cat(b, sizeof b, at, ")");
    }
    at = anx_cat(b, sizeof b, at, " enforce_own=");
    at += anx_fmt_u(b + at, sizeof b - at, (uint64_t)anx_enforce_own);
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        at = anx_cat(b, sizeof b, at, " ");
        at = anx_cat(b, sizeof b, at, names[i]);
        at = anx_cat(b, sizeof b, at, "=");
        at += anx_fmt_u(b + at, sizeof b - at, __atomic_load_n(&v[i], __ATOMIC_RELAXED));
    }
    at = anx_cat(b, sizeof b, at, " with_profile=");
    at += anx_fmt_u(b + at, sizeof b - at, (uint64_t)anx_P.with_prof);
    at = anx_cat(b, sizeof b, at, "\n");
    return SYSCTL_OUT(req, b, at + 1);
}
SYSCTL_PROC(_security_mac_sandbox, OID_AUTO, eval, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, anx_sysctl_eval,
            "A", "AnathemaSandbox: evaluator mode and counters");

/* the compiled profile of process profile_pid (0: the last one loaded), raw: for checking the parser on the host.
 * Built from Apple's SBPL, so it stays on the test machine; never commit one. */
SYSCTL_INT(_security_mac_sandbox, OID_AUTO, profile_pid, CTLFLAG_RW | CTLFLAG_LOCKED, &anx_profile_pid, 0, "");
static int anx_sysctl_profile SYSCTL_HANDLER_ARGS {
    struct anx_prof *f = 0;
    struct anx_ctr *c = 0;
    if (proc_suser(current_proc())) return EPERM; /* it holds other users' container paths */
    if (anx_profile_pid) {
        struct proc *q = proc_find(anx_profile_pid);
        if (!q) return ESRCH;
        f = anx_prof_get(q, &c);
        proc_rele(q);
    } else {
        lck_mtx_lock(anx_Pl);
        if ((f = anx_last)) f->refs++;
        lck_mtx_unlock(anx_Pl);
    }
    if (!f) return ENOENT;
    int e = SYSCTL_OUT(req, f->blob, f->len);
    anx_prof_put(f, c);
    return e;
}
SYSCTL_PROC(_security_mac_sandbox, OID_AUTO, profile, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
            anx_sysctl_profile, "S", "");

/* mpo_policy_initbsd: sysctls exist from here on, before launchd */
static void anx_initbsd(void *conf) {
    sysctl_register_oid(&sysctl__security_mac_sandbox);
    sysctl_register_oid(&sysctl__security_mac_sandbox_sentinel);
    sysctl_register_oid(&sysctl__security_mac_sandbox_unimpl);
    sysctl_register_oid(&sysctl__security_mac_sandbox_unimpl_serial);
    sysctl_register_oid(&sysctl__security_mac_sandbox_denies);
    sysctl_register_oid(&sysctl__security_mac_sandbox_eval);
    sysctl_register_oid(&sysctl__security_mac_sandbox_profile_pid);
    sysctl_register_oid(&sysctl__security_mac_sandbox_profile);
}

/* ---- policy ---- */
#define ANX_SLOT_POLICY_INITBSD 116
#define ANX_SLOT_POLICY_SYSCALL 117 /* 27.3's __mac_syscall calls [ops + 0x3a8] (policy.c in AnathemaAMFI) */
#define ANX_SLOT_CRED_LABEL_ASSOCIATE_FORK 9
#define ANX_SLOT_PROC_NOTIFY_EXIT 243
static const void *const anx_ops[512] = {
#define H(slot, name, desc) [slot] = (const void *)anx_h_##name,
#include "hooks.h"
#undef H
    [ANX_SLOT_POLICY_INITBSD] = (const void *)anx_initbsd,
    [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_sbx_syscall,
    [ANX_SLOT_CRED_LABEL_ASSOCIATE_FORK] = (const void *)anx_fork,
    [ANX_SLOT_PROC_NOTIFY_EXIT] = (const void *)anx_exit,
/* the evaluated hooks take their stubs' slots (each falls back to its stub with ansb_eval=0) */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winitializer-overrides"
    [267] = (const void *)anx_v_open,
    [255] = (const void *)anx_v_create,
    [283] = (const void *)anx_v_unlink,
    [120] = (const void *)anx_v_rename,
    [258] = (const void *)anx_v_exec,
    [6] = (const void *)anx_c_check_execve,
    [18] = (const void *)anx_c_update_execve,
    [282] = (const void *)anx_v_truncate,
    [36] = (const void *)anx_f_mmap,
    [158] = (const void *)anx_fork_check,
#pragma clang diagnostic pop
};
/* ansb_off=1, for a PC that does not start or runs badly: the least a boot needs, and NO PROTECTION. Only the sysctls (the
 * sentinel cfprefsd waits for) and the Sandbox calls (secinitd, containermanagerd and libsandbox ask them) are registered,
 * and the calls answer as with ansb_eval=0. No hook runs at any file, exec, fork or exit: no profile, no extension and no
 * report, a child does not inherit its parent's container, and what is noted of a process is kept until the restart.
 * Programs that end themselves when their sandbox does not hold (siriactionsd) are started again and again. */
static int anx_off;
static const void *const anx_ops_off[512] = {
    [ANX_SLOT_POLICY_INITBSD] = (const void *)anx_initbsd,
    [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_sbx_syscall,
};
static struct anx_policy_conf anx_conf = { "Sandbox", "AnathemaSandbox (containers; profiles evaluated, report-only by default)", 0, 0,
                                           anx_ops, 0, 0, 0, 0, 0 };
static unsigned int anx_handle;

#ifdef ANX_SBX_REAL_AMFI
extern int amfi_register_mac_policy(void);
#endif

kern_return_t anx_sbx_start(kmod_info_t *ki, void *d) {
    int e;
    anx_strlcpy(anx_sentinel_val, anx_sentinel, sizeof anx_sentinel_val);
    PE_parse_boot_argn("ansb_eval", &anx_eval_on, sizeof anx_eval_on);
    PE_parse_boot_argn("ansb_off", &anx_off, sizeof anx_off);
    if (anx_off) anx_eval_on = 0, anx_conf.ops = anx_ops_off;
    if (!anx_eval_on) anx_strlcpy(anx_sentinel_val, anx_sentinel_off, sizeof anx_sentinel_val);
    else {
        uint32_t r;
        read_random(&r, sizeof r);
        anx_xhex(anx_sentinel_val + 4, r, 8);
        anx_strlcpy(anx_ext_sentinel, anx_sentinel_val, sizeof anx_ext_sentinel);
    }
    PE_parse_boot_argn("ansb_ext_bind", &anx_ext_bind, sizeof anx_ext_bind);
    anx_L.serial = 1;
    PE_parse_boot_argn("anx_sbx_serial", &anx_L.serial, sizeof anx_L.serial);
    anx_D.serial = 1;
    PE_parse_boot_argn("ansb_enforce", &anx_enforce, sizeof anx_enforce);
    if (!PE_parse_boot_argn("ansb_enforce_proc", anx_enforce_proc, sizeof anx_enforce_proc - 1)) anx_enforce_proc[0] = 0;
    PE_parse_boot_argn("ansb_enforce_self", &anx_enforce_self, sizeof anx_enforce_self);
    PE_parse_boot_argn("ansb_spawnattr", &anx_spawnattr_on, sizeof anx_spawnattr_on);
    anx_enforce = anx_eval_on && anx_enforce;
    anx_enforce_self = anx_eval_on && anx_enforce_self;
    anx_read_enforce_own();
    /* extension tokens are signed with a key no earlier boot had (spec/14 §3.2) */
    read_random(anx_ext_key, sizeof anx_ext_key);
    uint64_t seed;
    read_random(&seed, sizeof seed);
    anx_ext_seed_set(seed);
    lck_grp_t *g = lck_grp_alloc_init("AnathemaSandbox", LCK_GRP_ATTR_NULL);
    anx_Pl = lck_mtx_alloc_init(g, LCK_ATTR_NULL);
    for (int i = 0; i < ANX_WS_BIG; i++) anx_Wl[i] = lck_mtx_alloc_init(g, LCK_ATTR_NULL);
    anx_lock = lck_spin_alloc_init(g, LCK_ATTR_NULL);
#ifdef ANX_SBX_REAL_AMFI
    e = amfi_register_mac_policy();
    printf("AnathemaSandbox: amfi_register_mac_policy: %d\n", e);
#else
    printf("AnathemaSandbox: AMFI registration not called (AMFI is linked codeless; AnathemaAMFI holds \"AMFI\")\n");
#endif
    if (anx_off) printf("AnathemaSandbox: ansb_off=1: SANDBOX PROTECTION IS OFF, only the sysctls and the Sandbox calls are registered\n");
    e = mac_policy_register(&anx_conf, &anx_handle, 0);
    static const int stubs = 0
#define H(slot, name, desc) +1
#include "hooks.h"
#undef H
        ;
    printf("AnathemaSandbox: policy \"Sandbox\" %s (%d), %d hook stubs; containers kept, profile evaluator %s%s%s%s, "
           "unimplemented calls logged (sysctl security.mac.sandbox.unimpl)\n",
           e ? "NOT registered" : "registered", e, anx_off ? 0 : stubs, anx_eval_on ? (anx_enforce ? "ENFORCING" : "report-only") : "off",
           anx_enforce_proc[0] ? " for " : "", anx_enforce_proc,
           anx_enforce_self ? ", enforcing for programs that test their own sandbox (siriactionsd)" : "");
    printf("AnathemaSandbox: exec spawn attribute %s\n", !anx_eval_on ? "ignored (evaluator off)" : anx_spawnattr_on ?
           "applied (app sandbox: stashed for secinitd; built-in names applied; other names kill the exec, EINVAL)" :
           "logged only (ansb_spawnattr=0)");
    /* without it nothing answers the Sandbox calls and Quarantine doesn't start: configd crashes, and the PC would restart
     * every minute without a word (tried). A panic's own text never reaches the screen, the PC restarts first (tried too): so
     * the text stands on the start's text screen for a minute before. What it promises is the loader's (update.rs, MAX_TRIES) */
    if (e) {
        switch_to_video_console(); /* with serial=3 the kernel's text goes to the serial port only by now */
        for (int left = 60; left > 0; left -= 20) {
            printf("\n\n  macOS can't start: its app protection (AnathemaSandbox) did not start, error %d.\n"
                   "  The PC restarts by itself in %d seconds.\n"
                   "  If this began with a system update: wait. After 3 failed starts the PC goes back\n"
                   "  to the version from before the update by itself.\n"
                   "  If it keeps coming back, get help: anathema.summyt.net/help\n\n", e, left);
            IOSleep(20000);
        }
        panic("AnathemaSandbox: the kernel did not take the policy \"Sandbox\", error %d: macOS can't start without it", e);
    }
    return KERN_SUCCESS; /* a registered policy must never be unloaded */
}

kern_return_t anx_sbx_stop(kmod_info_t *ki, void *d) { return KERN_FAILURE; }
