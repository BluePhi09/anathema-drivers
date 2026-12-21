/* AnathemaSandbox: our own (MIT) "Sandbox" MAC policy, bundle id com.apple.security.sandbox, so Apple's real x86_64
 * Quarantine.kext can link and load (27.3's KDK has Sandbox.kext for arm64 only). Written from the clean room's spec
 * (sec-cleanroom spec/01, 03) and public xnu; no Apple code.
 *
 * Step 1 of the plan (spec/DECISIONS.md): it REPLACES A SECURITY STAND-IN (xcp3's "Sandbox" policy in
 * tools/xcp/loadkexts.c) and answers exactly what that stand-in answered, so nothing is looser than before:
 *  - nothing is enforced; no profile is applied (calls 0 and 1 only record that the process asked for one);
 *  - sandbox_check (call 2) with no operation says "sandboxed" for a process that asked for a profile or carries an
 *    embedded profile entitlement, and allows every operation;
 *  - call 4 (container path) is EINVAL, 5 and 6 (extension issue / consume) hand out placeholders; the numbers the real
 *    dispatcher has no handler for are ENOTSUP as there (spec/05 Q5), every other number 0;
 *  - security.mac.sandbox.sentinel holds the same string.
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
#include "unimpl.h"
#include "calls.h"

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
extern task_t proc_task(struct proc *p);
extern char *IOTaskGetEntitlement(task_t task, const char *entitlement);
extern void kfree_data_external(void *ptr, vm_size_t size);
extern void *IOMallocZeroData_external(vm_size_t size);
extern void IOFreeData(void *ptr, vm_size_t size);
extern int vn_getpath(struct vnode *vp, char *buf, int *len);
extern uint64_t mach_absolute_time(void);
extern int printf(const char *, ...);
extern void kprintf(const char *, ...);
extern boolean_t PE_parse_boot_argn(const char *arg, void *ptr, int size);
extern unsigned long strlen(const char *);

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
    char who[20];
    proc_selfname(who, sizeof who);
    uint64_t key = anx_log_key(who, kind, id, sub);
    if (!anx_log_seen(&anx_L, key)) anx_new(key, kind, id, who, what, args, answer, ans);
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
    char who[20], args[72];
    proc_selfname(who, sizeof who);
    uint64_t key = anx_log_key(who, ANX_HOOK, slot, 0);
    if (anx_log_seen(&anx_L, key)) return 0;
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

/* Which processes entered a sandbox (calls 0 and 1), for sandbox_check(pid, NULL): 8-byte keys pid << 40 | low 40
 * bits of the unique id, which the kernel never reuses (a recycled pid misses, an exec keeps it). The same table and
 * the same two differences from a real sandbox as xcp3's: "sandboxed" means only "asked for a profile", nothing is
 * confined; a fork child (new unique id) reads as unsandboxed. */
#define SBX_SLOTS 384
#define UID_MASK ((1ull << 40) - 1)
static uint64_t anx_sbx_tab[SBX_SLOTS];

static uint64_t anx_key_of(struct proc *p) { return (uint64_t)proc_pid(p) << 40 | (proc_uniqueid(p) & UID_MASK); }

static uint64_t anx_live_key(int pid) {
    struct proc *p = proc_find(pid);
    if (!p) return 0;
    uint64_t k = anx_key_of(p);
    proc_rele(p);
    return k;
}

/* first pass: a free slot; second (table full): one whose process has exited. A slot changes only by CAS. */
static int anx_sbx_record(struct proc *p) {
    uint64_t k = anx_key_of(p);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < SBX_SLOTS; i++) {
            uint64_t old = __atomic_load_n(&anx_sbx_tab[i], __ATOMIC_RELAXED);
            if (old == k) return i;
            if (old && (!pass || anx_live_key((int)(old >> 40)) == old)) continue;
            if (__sync_bool_compare_and_swap(&anx_sbx_tab[i], old, k)) return i;
        }
    return -1;
}

static const char anx_sentinel[] = "anathema-sandbox-sentinel-0001";
static const char anx_embedded[] = "com.apple.private.sandbox.profile:embedded";

/* the stand-in's view of "is this process sandboxed": it asked for a profile, or its signature embeds one (the real
 * kext applies that one at exec; wifip2pd never enters one itself) */
static int anx_sbx_is_sandboxed(struct proc *q) {
    uint64_t k = anx_key_of(q);
    for (int i = 0; i < SBX_SLOTS; i++)
        if (__atomic_load_n(&anx_sbx_tab[i], __ATOMIC_RELAXED) == k) return 1;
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

int anx_sbx_syscall(struct proc *p, int call, user_addr_t arg) {
    uint64_t a[7], one = 1;
    char args[72], t[24];
    size_t at;
    int e;
    if (call == 0 || call == 1) {
        /* set userland profile (0) / kext built-in profile (1): nothing is applied, the process is only recorded */
        int slot = anx_sbx_record(p);
        at = anx_strlcpy(args, "recorded in slot ", sizeof args);
        anx_fmt_i(args + at, sizeof args - at, slot);
        anx_sys_note(call, 0, call ? "set_builtin_profile" : "set_profile", args, 0, "0 (profile not applied)");
        return 0;
    }
    if (call == 4) {
        anx_sys_note(4, 0, "container_path", "", EINVAL, 0);
        return EINVAL;
    }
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
    /* calls 2 and 5 pass 0x38 bytes, call 6 only 0x18: copy in no more than was passed */
    if (call != 2 && call != 5 && call != 6) {
        at = anx_strlcpy(args, "n ", sizeof args);
        at += anx_fmt_i(args + at, sizeof args - at, call);
        anx_fmt_x(t, sizeof t, arg);
        at = anx_cat(args, sizeof args, at, " arg ");
        anx_strlcpy(args + at, t, sizeof args - at);
        anx_sys_note(call, 0, "call", args, 0, 0);
        return 0;
    }
    if ((e = copyin(arg, a, call == 6 ? 0x18 : sizeof a))) {
        anx_sys_note(call, 0, "copyin_failed", "", 0, "0 (as the stand-in)");
        return 0;
    }
    /* extension issue (5): the sentinel string serves as the token, written to the 0x3ff0-byte buffer libsandbox
     * (27.3) always passes at +0x20; consume (6): handle 1 at +0x10. Nothing is enforced, so the access an extension
     * would grant is already there. An unwritable buffer is EFAULT, a NULL one EINVAL, so libsandbox reports it. */
    if (call == 5) {
        e = !a[4] ? EINVAL : copyout(anx_sentinel, a[4], sizeof anx_sentinel) ? EFAULT : 0;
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
        char op[40];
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
            anx_sys_note(2, anx_log_key(op, 0, 0, 1), "approval_query", args, e,
                         e ? "copy error" : "0, not restricted, no category (no profile)");
            return e;
        }
        anx_sys_note(2, anx_log_key(op, 0, 0, 0), "check", args, 0, "0 allow (no profile)");
        return 0;
    }
    struct proc *q = proc_find((int)a[1]);
    if (!q) {
        anx_sys_note(2, 1, "check_sandboxed", "no such pid", 0, "0 (answer left as is)");
        return 0;
    }
    int hit = 0;
    if (!((a[5] & 0x80000000) && ((a[6] ^ anx_key_of(q)) & UID_MASK))) hit = anx_sbx_is_sandboxed(q);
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
static char anx_sentinel_val[sizeof anx_sentinel];
/* libsandbox reads it to build extension tokens (cfprefsd exits 254 without it) */
SYSCTL_STRING(_security_mac_sandbox, OID_AUTO, sentinel, CTLFLAG_RD | CTLFLAG_LOCKED, anx_sentinel_val, sizeof anx_sentinel_val, "");
SYSCTL_INT(_security_mac_sandbox, OID_AUTO, unimpl_serial, CTLFLAG_RW | CTLFLAG_LOCKED, &anx_L.serial, 0,
           "print new unimplemented-call entries to the kernel log");

static int anx_sysctl_unimpl SYSCTL_HANDLER_ARGS {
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

/* mpo_policy_initbsd: sysctls exist from here on, before launchd */
static void anx_initbsd(void *conf) {
    sysctl_register_oid(&sysctl__security_mac_sandbox);
    sysctl_register_oid(&sysctl__security_mac_sandbox_sentinel);
    sysctl_register_oid(&sysctl__security_mac_sandbox_unimpl);
    sysctl_register_oid(&sysctl__security_mac_sandbox_unimpl_serial);
}

/* ---- policy ---- */
#define ANX_SLOT_POLICY_INITBSD 116
#define ANX_SLOT_POLICY_SYSCALL 117 /* 27.3's __mac_syscall calls [ops + 0x3a8] (policy.c in AnathemaAMFI) */
static const void *const anx_ops[512] = {
#define H(slot, name, desc) [slot] = (const void *)anx_h_##name,
#include "hooks.h"
#undef H
    [ANX_SLOT_POLICY_INITBSD] = (const void *)anx_initbsd,
    [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_sbx_syscall,
};
static struct anx_policy_conf anx_conf = { "Sandbox", "AnathemaSandbox (step 1: stand-in answers, logged)", 0, 0,
                                           anx_ops, 0, 0, 0, 0, 0 };
static unsigned int anx_handle;

#ifdef ANX_SBX_REAL_AMFI
extern int amfi_register_mac_policy(void);
#endif

kern_return_t anx_sbx_start(kmod_info_t *ki, void *d) {
    int e;
    anx_strlcpy(anx_sentinel_val, anx_sentinel, sizeof anx_sentinel_val);
    anx_L.serial = 1;
    PE_parse_boot_argn("anx_sbx_serial", &anx_L.serial, sizeof anx_L.serial);
    anx_lock = lck_spin_alloc_init(lck_grp_alloc_init("AnathemaSandbox", LCK_GRP_ATTR_NULL), LCK_ATTR_NULL);
#ifdef ANX_SBX_REAL_AMFI
    e = amfi_register_mac_policy();
    printf("AnathemaSandbox: amfi_register_mac_policy: %d\n", e);
#else
    printf("AnathemaSandbox: AMFI registration not called (AMFI is linked codeless; AnathemaAMFI holds \"AMFI\")\n");
#endif
    e = mac_policy_register(&anx_conf, &anx_handle, 0);
    printf("AnathemaSandbox: policy \"Sandbox\" %s (%d), %d hook stubs; replaces the xcp3 sandbox stand-in, "
           "same answers, unimplemented calls logged (sysctl security.mac.sandbox.unimpl)\n",
           e ? "NOT registered" : "registered", e, 0
#define H(slot, name, desc) +1
#include "hooks.h"
#undef H
    );
    /* a registered policy must never be unloaded, and Quarantine cannot work without one */
    return e ? KERN_FAILURE : KERN_SUCCESS;
}

kern_return_t anx_sbx_stop(kmod_info_t *ki, void *d) { return KERN_FAILURE; }
