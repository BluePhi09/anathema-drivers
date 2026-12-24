/* AnathemaAMFI: the "Quarantine" MAC policy's audit token lookup, which libquarantine's responsibility calls need.
 *
 * No Quarantine policy runs on Anathema. xcp3 (tools/xcp/loadkexts.c) registers a stand-in of that name that shares
 * the sandbox stand-in's syscall, and that answers 0 to every call without writing anything. One of those calls
 * (182) asks for the audit token of a process; responsibility_get_responsible_audit_token_for_audit_token and
 * responsibility_get_attribution_for_audittoken make it, take the 0 for success and hand back whatever was in the
 * caller's buffer. tccd builds every request's attribution chain from that token: it logged
 * "proc_pidpath_audittoken() failed from PID[1918988898]" (four bytes of a path: "brar") and "Failed to create
 * attribution chain from message", and answered no request at all, so no app could get Accessibility, Input
 * Monitoring, Screen Recording or Automation, even with a TCC.db row. An error answer (tried: ENOPOLICY) is no
 * better: tccd fails the chain the same way.
 *
 * This registers the policy first, so that xcp3's registration, right before launchd, gets EEXIST. Being first takes
 * more than starting early: mac_policy_register waits until no thread is inside a hook, on some starts until the root
 * disk is there, and once xcp3 had the name first, every TCC request was denied until the next start. So xcp3 waits
 * for anx_qtn_done below (the loader's mailbox). Call 182 gets the kernel's own audit token of
 * the process named by its pid and pidversion, the token a mach message from that process carries, and only while
 * that process lives (ESRCH for a gone or reused pid). Every other call keeps the answer it had: 0, nothing written.
 *
 * Who is responsible for whom: 27.3's kernel keeps it (p_responsible_pid, copied from parent to child at fork, set
 * with proc_set_responsible_pid), but the caller of that setter is the real Quarantine.kext, so here nothing set it.
 * The exec hook below does the one thing it has to: a process launchd spawned is responsible for itself, and
 * everything it forks or spawns inherits it from the kernel. Call 182 answers with the RESPONSIBLE process's token, as
 * the real kext does, so a program does not get another's grant by running it (osascript and the like). A process
 * with none set (launchd and the kernel) gets its own. Still approximate: a spawn cannot disclaim its child, and app
 * extensions and XPC services are launchd's children, so each is responsible for itself. A responsible process that
 * is gone, or whose pid now runs another executable, is ESRCH: tccd then refuses. RELAXES A SECURITY CHECK compared
 * with before: TCC requests, which all failed (denied), are decided by tccd again, from TCC.db and the user's answers.
 */
#include <mach/mach_types.h>
#include <sys/types.h>
#include <sys/errno.h>

struct proc;
extern int copyin(const user_addr_t uaddr, void *kaddr, size_t len);
extern int copyout(const void *kaddr, user_addr_t udaddr, size_t len);
extern struct proc *proc_find(int pid);
extern int proc_rele(struct proc *p);
extern task_t proc_task(struct proc *p);
extern kern_return_t task_info(task_t task, int flavor, void *out, unsigned int *count);
extern int printf(const char *, ...);
extern int proc_pid(struct proc *p);
extern int proc_original_ppid(struct proc *p);
extern void proc_getexecutableuuid(struct proc *p, unsigned char *uuid, unsigned long size);
extern void proc_set_responsible_pid(struct proc *p, int pid);
extern int memcmp(const void *, const void *, size_t);

/* the same struct mac_policy_conf as policy.c's */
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

#define QTN_SYSCALL_AUDIT_TOKEN 182
#define TASK_AUDIT_TOKEN 15 /* mach/task_info.h: the flavor, 8 words */

/* call 182's argument, as libquarantine (27.3) passes it: seen from the calls themselves, the pid and pidversion
 * of a live process in the first two words and the caller's audit_token_t (or NULL) in the third */
struct qtn_token_req {
    uint64_t pid, pidversion;
    user_addr_t token;
};

/* where struct proc keeps p_responsible_pid and p_responsible_uuid: no KPI reads them, so they are taken from the
 * setter's own stores (movl %esi,d32(%rdi); movq %rcx/%rdx,d32(%rbx)). 0 = not found, and call 182 then refuses */
static uint32_t anx_rpid_off, anx_ruuid_off;

static void anx_qtn_offsets(const unsigned char *c) {
    uint32_t d;
    anx_rpid_off = anx_ruuid_off = 0;
    for (int i = 0; i < 0x60; i++) {
        if (c[i] == 0x89 && c[i + 1] == 0xb7 && !anx_rpid_off) {
            __builtin_memcpy(&d, c + i + 2, 4);
            if (d < 0x2000) anx_rpid_off = d;
        }
        if (c[i] == 0x48 && c[i + 1] == 0x89 && (c[i + 2] == 0x8b || c[i + 2] == 0x93)) {
            __builtin_memcpy(&d, c + i + 3, 4);
            if (d < 0x2000 && (!anx_ruuid_off || d < anx_ruuid_off)) anx_ruuid_off = d;
        }
    }
}

/* the process responsible for q, with a reference: q itself if none is set; NULL if the one set is gone or its pid is
 * now another executable's */
static struct proc *anx_qtn_responsible(struct proc *q) {
    int32_t rpid;
    unsigned char uuid[16];
    __builtin_memcpy(&rpid, (const char *)q + anx_rpid_off, 4);
    if (rpid <= 0) rpid = proc_pid(q);
    struct proc *r = proc_find(rpid);
    if (!r || rpid == proc_pid(q)) return r;
    proc_getexecutableuuid(r, uuid, sizeof uuid);
    if (memcmp(uuid, (const char *)q + anx_ruuid_off, sizeof uuid)) {
        proc_rele(r);
        return 0;
    }
    return r;
}

/* mpo_proc_notify_exec_complete: launchd's own children are responsible for themselves */
static void anx_qtn_exec_complete(struct proc *p) {
    if (proc_original_ppid(p) == 1) proc_set_responsible_pid(p, proc_pid(p));
}

static int anx_qtn_token(struct proc *p, uint32_t t[8]) {
    unsigned int n = 8;
    task_t task = proc_task(p);
    return task && task_info(task, TASK_AUDIT_TOKEN, t, &n) == KERN_SUCCESS ? 0 : ESRCH;
}

static int anx_qtn_syscall(struct proc *p, int call, user_addr_t arg) {
    struct qtn_token_req r;
    uint32_t t[8];
    int e;
    (void)p;
    /* 4, 5 and 6 are the sandbox stand-in's numbers, which answered this policy too: 4 with EINVAL, 5 and 6 by
     * writing its sandbox extension placeholders. libquarantine was not seen to make any of them; refuse all three */
    if (call >= 4 && call <= 6) return EINVAL;
    if (call != QTN_SYSCALL_AUDIT_TOKEN) return 0;
    if ((e = copyin(arg, &r, sizeof r))) return e;
    if (!r.pid || r.pid > 0x7fffffff) return EINVAL;
    if (!anx_rpid_off || !anx_ruuid_off) return ESRCH;
    struct proc *q = proc_find((int)r.pid);
    if (!q) return ESRCH;
    /* word 7 of an audit token is the pidversion: a pid that was reused names another process */
    e = anx_qtn_token(q, t);
    if (!e && t[7] != (uint32_t)r.pidversion) e = ESRCH;
    if (!e) {
        struct proc *resp = anx_qtn_responsible(q);
        e = resp ? anx_qtn_token(resp, t) : ESRCH;
        if (resp) proc_rele(resp);
    }
    proc_rele(q);
    if (!e && r.token) e = copyout(t, r.token, sizeof t);
    return e;
}

/* mpo_policy_syscall's slot, as in policy.c, and mpo_proc_notify_exec_complete's (the offset 27.3's
 * mac_proc_notify_exec_complete calls through) */
#define ANX_SLOT_POLICY_SYSCALL (0x3a8 / 8)
#define ANX_SLOT_EXEC_COMPLETE (0x3d0 / 8)
static const void *const anx_qtn_ops[512] = { [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_qtn_syscall,
                                              [ANX_SLOT_EXEC_COMPLETE] = (const void *)anx_qtn_exec_complete };
#ifndef ANX_SET_RPID_CODE
#define ANX_SET_RPID_CODE ((const unsigned char *)(const void *)&proc_set_responsible_pid)
#endif
static struct anx_policy_conf anx_qtn_conf = { "Quarantine", "Anathema Quarantine stand-in (audit token lookup)", 0, 0,
                                               anx_qtn_ops, 0, 0, 0, 0, 0 };
static unsigned int anx_qtn_handle;

/* the loader's mailbox (crates/anathema-xboot patches.rs, write_qtn_mailbox): how many ms xcp3 lets launchd wait for
 * the policies, counted down there; 0 from here = they are in. The loader names it at the end of its AMFI interface
 * table's page; an older loader has zeros there */
#define ANX_NOTE_OFF 0xff0
static int32_t *anx_qtn_mailbox;

void anx_qtn_find_mailbox(const void *loader_table) {
    const char *note = (const char *)loader_table + ANX_NOTE_OFF;
    anx_qtn_mailbox = 0;
    if (!memcmp(note, "ANXQTNMB", 8)) __builtin_memcpy(&anx_qtn_mailbox, note + 8, sizeof anx_qtn_mailbox);
}

/* after both registrations, whatever they returned: nothing more will come. The loader looks for the first text
 * (QTN_SIGNAL_TEXT) in the collection and lets nothing wait without it */
static void anx_qtn_done(void) {
    if (!anx_qtn_mailbox) return;
    int32_t left = __atomic_exchange_n(anx_qtn_mailbox, 0, __ATOMIC_ACQ_REL);
    if (left >= 0)
        printf("AnathemaAMFI: launchd may start: policies are in (it could still wait %d ms)\n", left);
    else
        printf("AnathemaAMFI: launchd did not wait for the policies (anx_qtn_wait): if \"Quarantine\" was not registered, "
               "every permission question is refused until the next start\n");
}

/* runs on policy.c's registration thread, for the same reason as the AMFI policy */
void anx_qtn_register(void) {
    anx_qtn_offsets(ANX_SET_RPID_CODE);
    printf("AnathemaAMFI: responsible pid at proc+0x%x, uuid at +0x%x\n", anx_rpid_off, anx_ruuid_off);
    int e = mac_policy_register(&anx_qtn_conf, &anx_qtn_handle, 0);
    printf("AnathemaAMFI: policy \"Quarantine\" %s (%d): answers its audit token lookup (call %d)\n",
           e ? "not registered" : "registered", e, QTN_SYSCALL_AUDIT_TOKEN);
    anx_qtn_done();
}
