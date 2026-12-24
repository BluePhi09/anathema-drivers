/* quarantine.c's policy syscall against stand-ins for the kernel calls it makes (tests/run.sh builds and runs it on
 * the host). What it checks: only call 182 writes anything; the token is the one task_info gives for the process
 * named by pid and pidversion; a gone or reused pid is ESRCH and leaves the caller's buffer alone (the old stand-in
 * answered 0 and left it alone, which tccd read as a token: PID[<text>]); the signature handed on is the responsible
 * process's. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the kernel calls, as user space stand-ins: user addresses are plain pointers here */
/* raw first: the kext reads its offsets from the start of struct proc */
struct proc { unsigned char raw[0x700]; int pid, ppid; uint32_t token[8]; unsigned char uuid[16]; };
static struct proc procs[4] = {
    { { 0 }, 305, 1, { 501, 501, 20, 501, 20, 305, 100004, 774 }, { 1 } },   /* a granted app, launchd's child */
    { { 0 }, 47, 0, { 0, 0, 0, 0, 0, 47, 0, 9 }, { 2 } },                    /* none set */
    { { 0 }, 400, 305, { 501, 501, 20, 501, 20, 400, 100004, 800 }, { 3 } }, /* a child the app exec'd */
    { { 0 }, 500, 1, { 501, 501, 20, 501, 20, 500, 100004, 900 }, { 4 } },   /* another launchd child */
};
/* 27.3's proc_set_responsible_pid, its stores (the prologue and calls between them left out) */
static const unsigned char set_code[0x70] = {
    0x55, 0x48, 0x89, 0xe5, 0x89, 0xb7, 0x74, 0x05, 0, 0, 0x85, 0xf6, 0x48, 0x89, 0x93, 0x58, 0x06, 0, 0,
    0x48, 0x89, 0x8b, 0x50, 0x06, 0, 0 };
#define ANX_SET_RPID_CODE set_code
static int live = 4, refs, fail_copyin;
static struct anx_policy_conf *registered;
#define copyin t_copyin
#define copyout t_copyout
#define proc_find t_proc_find
#define proc_rele t_proc_rele
#define proc_task t_proc_task
#define task_info t_task_info
#define mac_policy_register t_mac_policy_register
#define proc_pid t_proc_pid
#define proc_original_ppid t_proc_original_ppid
#define proc_getexecutableuuid t_proc_getexecutableuuid
#define proc_set_responsible_pid t_proc_set_responsible_pid
#define proc_platform t_proc_platform
#define proc_sdk t_proc_sdk
#include "../quarantine.c"
int t_copyin(const user_addr_t u, void *k, size_t n) { if (fail_copyin) return EFAULT; memcpy(k, (void *)u, n); return 0; }
int t_copyout(const void *k, user_addr_t u, size_t n) { memcpy((void *)u, k, n); return 0; }
struct proc *t_proc_find(int pid) {
    for (int i = 0; i < live; i++) if (procs[i].pid == pid) { refs++; return &procs[i]; }
    return 0;
}
int t_proc_rele(struct proc *p) { refs--; return 0; }
int t_proc_pid(struct proc *p) { return p->pid; }
int t_proc_original_ppid(struct proc *p) { return p->ppid; }
void t_proc_getexecutableuuid(struct proc *p, unsigned char *u, unsigned long n) { memcpy(u, p->uuid, n); }
void t_proc_set_responsible_pid(struct proc *p, int pid) {
    int32_t v = pid;
    memcpy(p->raw + 0x574, &v, 4);
    for (int i = 0; i < live; i++) if (procs[i].pid == pid) memcpy(p->raw + 0x650, procs[i].uuid, 16);
}
task_t t_proc_task(struct proc *p) { return (task_t)p; }
kern_return_t t_task_info(task_t t, int flavor, void *out, unsigned int *n) {
    assert(flavor == 15 && *n == 8);
    memcpy(out, ((struct proc *)t)->token, 32);
    return KERN_SUCCESS;
}
/* each process's signature: the vnode and the blob are the process itself */
static struct { const char *id, *team, *xml; } sigs[4] = {
    { "com.example.app", "TEAM123456", "<plist><dict><key>k</key><true/></dict></plist>" }, { "com.apple.none", 0, 0 },
    { "com.example.child", 0, "<plist><dict><key>child</key><true/></dict></plist>" }, { "com.example.other", 0, 0 },
};
static int no_vnode, vnodes, allocs, caller_uid = 0;
static char ent_blob[512];
struct ucred { int uid; };
static struct ucred me, his;
struct ucred *kauth_cred_get(void) { me.uid = caller_uid; return &me; }
struct ucred *kauth_cred_proc_ref(struct proc *p) { his.uid = (int)p->token[0]; return &his; }
void kauth_cred_unref(struct ucred **c) { *c = 0; }
unsigned int kauth_cred_getuid(struct ucred *c) { return (unsigned)c->uid; }
int priv_check_cred(struct ucred *c, int priv, int flags) { assert(priv == 1002); return c->uid ? EPERM : 0; }
struct vnode *proc_getexecutablevnode(struct proc *p) { if (no_vnode) return 0; vnodes++; return (struct vnode *)p; }
long long proc_getexecutableoffset(struct proc *p) { return 0x4000 + p->pid; }
int vnode_put(struct vnode *vp) { vnodes--; return 0; }
struct cs_blob *csvnode_get_blob(struct vnode *vp, long long off) { assert(off == 0x4000 + ((struct proc *)vp)->pid); return (struct cs_blob *)vp; }
#define SIG(b) sigs[(struct proc *)(b) - procs]
const char *csblob_get_identity(struct cs_blob *b) { return SIG(b).id; }
const char *csblob_get_teamid(struct cs_blob *b) { return SIG(b).team; }
unsigned int csblob_get_flags(struct cs_blob *b) { return 0x26000001; }
int csblob_get_platform_binary(struct cs_blob *b) { return 1; }
int csblob_get_entitlements(struct cs_blob *b, void **s, size_t *n) {
    const char *x = SIG(b).xml;
    *s = 0, *n = 0;
    if (!x) return 0;
    memcpy(ent_blob, "\xfa\xde\x71\x71size", 8), memcpy(ent_blob + 8, x, strlen(x)); /* no NUL follows it */
    *s = ent_blob, *n = 8 + strlen(x);
    return 0;
}
unsigned int t_proc_platform(struct proc *p) { return 1; }
unsigned int t_proc_sdk(struct proc *p) { return 0x1b0300; }
void *IOMallocData(unsigned long n) { allocs++; return malloc(n); }
void IOFreeData(void *p, unsigned long n) { allocs--; free(p); }
int copyoutstr(const void *k, user_addr_t u, size_t n, size_t *done) {
    *done = strlen(k) + 1;
    if (*done > n) return ENAMETOOLONG;
    memcpy((void *)u, k, *done);
    return 0;
}
static int32_t *watch, box_at_register;
int t_mac_policy_register(struct anx_policy_conf *c, unsigned int *h, void *xd) {
    if (watch) box_at_register = *watch;
    registered = c;
    return 0;
}

static int call(int nr, uint64_t pid, uint64_t pidversion, uint32_t *out) {
    struct qtn_token_req r = { pid, pidversion, (user_addr_t)out };
    return anx_qtn_syscall(0, nr, (user_addr_t)&r);
}

/* everything libquarantine can ask about the responsible process, with these buffer sizes */
static struct {
    uint32_t token[8], platform, sdk;
    char team[32], id[32], ents[128];
    uint64_t team_n, id_n, ents_n, is_platform, csflags, other;
} who;
static int ask(uint64_t pid, uint64_t pidversion, uint64_t ents_room) {
    memset(&who, 0xaa, sizeof who);
    who.team_n = sizeof who.team, who.id_n = sizeof who.id, who.ents_n = ents_room;
    struct qtn_token_req r = { .pid = pid, .pidversion = pidversion, .token = (user_addr_t)who.token,
        .path = { (user_addr_t)&who.other, (user_addr_t)&who.other }, .offset = (user_addr_t)&who.other,
        .team_id = { (user_addr_t)&who.team_n, (user_addr_t)who.team }, .signing_id = { (user_addr_t)&who.id_n, (user_addr_t)who.id },
        .is_platform = (user_addr_t)&who.is_platform, .entitlements = { (user_addr_t)&who.ents_n, (user_addr_t)who.ents },
        .platform = (user_addr_t)&who.platform, .sdk = (user_addr_t)&who.sdk, .csflags = (user_addr_t)&who.csflags,
        .fileid_valid = (user_addr_t)&who.other };
    return anx_qtn_syscall(0, 182, (user_addr_t)&r);
}

int main(void) {
    uint32_t out[8];
    const void *const *ops;

    anx_qtn_register();
    assert(registered && !strcmp(registered->name, "Quarantine"));
    assert(anx_rpid_off == 0x574 && anx_ruuid_off == 0x650);
    ops = registered->ops;
    /* the policy syscall and the exec hook, no other */
    for (int i = 0; i < 512; i++) assert(!ops[i] == (i != 0x3a8 / 8 && i != 0x3d0 / 8));
    assert(ops[0x3d0 / 8] == (const void *)anx_qtn_exec_complete);
    assert(ops[0x3a8 / 8] == (const void *)anx_qtn_syscall);

    /* every other call: 0 and nothing written, as before; 4, 5 and 6 are errors */
    memset(out, 0xaa, sizeof out);
    for (int nr = 0; nr < 300; nr++)
        if (nr != 182) assert(call(nr, 305, 774, out) == (nr >= 4 && nr <= 6 ? EINVAL : 0));
    for (int i = 0; i < 8; i++) assert(out[i] == 0xaaaaaaaa);

    /* the live process: its own token */
    assert(call(182, 305, 774, out) == 0 && !memcmp(out, procs[0].token, 32));
    assert(call(182, 47, 9, out) == 0 && !memcmp(out, procs[1].token, 32));
    /* a reused pid (other pidversion) and a gone one: ESRCH, nothing written */
    memset(out, 0xaa, sizeof out);
    assert(call(182, 305, 773, out) == ESRCH && out[0] == 0xaaaaaaaa);
    assert(call(182, 999, 1, out) == ESRCH && out[0] == 0xaaaaaaaa);
    /* no buffer: the lookup alone */
    assert(call(182, 305, 774, 0) == 0);
    assert(call(182, 305, 1, 0) == ESRCH);
    /* an unreadable request */
    fail_copyin = 1;
    assert(call(182, 305, 774, out) == EFAULT && out[0] == 0xaaaaaaaa);
    fail_copyin = 0;

    /* pid 0 (kernel_task) and one that is no pid */
    assert(call(182, 0, 0, out) == EINVAL && call(182, (uint64_t)-1, 0, out) == EINVAL);
    assert(out[0] == 0xaaaaaaaa);

    /* launchd's children are responsible for themselves; a child of one keeps what fork copied */
    anx_qtn_exec_complete(&procs[0]);
    anx_qtn_exec_complete(&procs[3]);
    memcpy(procs[2].raw, procs[0].raw, sizeof procs[2].raw); /* fork */
    anx_qtn_exec_complete(&procs[2]);                        /* exec: not launchd's child, nothing changes */
    assert(call(182, 400, 800, out) == 0 && !memcmp(out, procs[0].token, 32)); /* the parent's token, not its own */
    assert(call(182, 500, 900, out) == 0 && !memcmp(out, procs[3].token, 32));
    /* who that is: the parent's signature, not the child's; the XML ends in a NUL and its size counts it */
    assert(ask(400, 800, sizeof who.ents) == 0 && !memcmp(who.token, procs[0].token, 32));
    assert(!strcmp(who.id, "com.example.app") && who.id_n == 16 && !strcmp(who.team, "TEAM123456") && who.team_n == 11);
    assert(!strcmp(who.ents, sigs[0].xml) && who.ents_n == strlen(sigs[0].xml) + 1);
    assert(who.is_platform == 1 && who.csflags == 0x26000001 && who.platform == 1 && who.sdk == 0x1b0300);
    assert(who.other == 0xaaaaaaaaaaaaaaaa); /* what is not answered is not touched */
    /* a buffer too small for the entitlements: the size to ask again with, nothing written */
    assert(ask(400, 800, strlen(sigs[0].xml)) == ERANGE && who.ents_n == strlen(sigs[0].xml) + 1 && who.ents[0] == (char)0xaa);
    /* none declared, no team, no signature at all: the answer is "none", not what was in the buffer */
    assert(ask(500, 900, sizeof who.ents) == 0 && who.ents_n == 0 && who.team_n == 0 && !strcmp(who.id, "com.example.other"));
    no_vnode = 1;
    assert(ask(400, 800, sizeof who.ents) == 0 && who.ents_n == 0 && who.id_n == 0 && !who.is_platform && !who.csflags);
    no_vnode = 0;
    /* only root and the same user may ask */
    caller_uid = 501;
    assert(ask(400, 800, sizeof who.ents) == 0);
    caller_uid = 502;
    assert(ask(400, 800, sizeof who.ents) == EPERM && who.token[0] == 0xaaaaaaaa && who.id_n == sizeof who.id);
    caller_uid = 0;
    /* the responsible pid now runs something else, or is gone: ESRCH, nothing written */
    memset(out, 0xaa, sizeof out);
    procs[0].uuid[0] = 9;
    assert(call(182, 400, 800, out) == ESRCH && out[0] == 0xaaaaaaaa);
    procs[0].uuid[0] = 1;
    procs[0].pid = 306;
    assert(call(182, 400, 800, out) == ESRCH && out[0] == 0xaaaaaaaa);
    procs[0].pid = 305;
    /* offsets not found: refuse */
    anx_rpid_off = 0;
    assert(call(182, 400, 800, out) == ESRCH);

    /* the loader's mailbox: found by its magic, set to 0 once, after the registration; an older loader has none */
    static _Alignas(8) unsigned char page[0x1000];
    int32_t box = 29000, *at = &box;
    anx_qtn_find_mailbox(page);
    assert(!anx_qtn_mailbox);
    anx_qtn_register();
    assert(box == 29000);
    memcpy(page + 0xff0, "ANXQTNMB", 8);
    memcpy(page + 0xff8, &at, 8);
    anx_qtn_find_mailbox(page);
    assert(box == 29000);
    box_at_register = -1;
    watch = &box;
    anx_qtn_register();
    assert(box_at_register == 29000 && box == 0); /* not before the policy is in */
    box = -10; /* nobody waited any longer */
    anx_qtn_register();
    assert(box == 0);
    watch = 0;

    assert(refs == 0 && vnodes == 0 && allocs == 0); /* everything taken is given back */
    printf("ok\n");
    return 0;
}
