/* host test for sandbox.c itself, on a small fake kernel (fake/): processes, files, code signatures, an allocator that
 * stops the test when something is freed with another size than it was made with (kfree panics there), locks that notice
 * a second lock or a missing one, and copyin/copyout on host pointers. AddressSanitizer sees every use after a free. */
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* sandbox.c declares the kernel's own of these */
#define printf fk_printf
#define proc_name fk_proc_name
#include "../sandbox.c"
#undef printf
#include "../unimpl.c"

/* ---- memory ---- */
static struct { void *p; size_t n; } mem[8192];
static int nmem, locked, fail_at = -1; /* fail_at: this many more allocations work, then none does */
static void *fk_alloc(size_t n) {
    if (fail_at == 0) return 0;
    if (fail_at > 0) fail_at--;
    void *p = calloc(1, n);
    assert(p && nmem < 8192);
    mem[nmem].p = p, mem[nmem++].n = n;
    return p;
}
static void fk_free(void *p, size_t n, const char *how) {
    if (!p) return;
    for (int i = nmem; i--;)
        if (mem[i].p == p) {
            if (mem[i].n != n) fprintf(stderr, "PANIC: %s: %zu bytes allocated, %zu freed\n", how, mem[i].n, n), abort();
            mem[i] = mem[--nmem];
            free(p);
            return;
        }
    fprintf(stderr, "PANIC: %s of an address nobody allocated\n", how), abort();
}
void *IOMallocZero_external(vm_size_t n) { return fk_alloc(n); }
void *IOMallocZeroData_external(vm_size_t n) { return fk_alloc(n); }
void *IOMallocData_external(vm_size_t n) { return fk_alloc(n); }
void IOFree(void *p, vm_size_t n) { fk_free(p, n, "IOFree"); }
void IOFreeData(void *p, vm_size_t n) { fk_free(p, n, "IOFreeData"); }
void kfree_data_external(void *p, vm_size_t n) { fk_free(p, n, "kfree_data"); }

/* ---- processes and their signatures ---- */
struct cs_blob { const char *xml; size_t len; int err; };
struct vnode { char path[256]; int type, refs, getattrs, nameless /* loaded by its number: its folder is not in memory */; struct cs_blob *csb; };
struct proc { int pid, ver, uid, refs, platform, tc; const char *ident; uint64_t uniq; char name[33]; const char *ents[8]; /* held as true, or "key=string" */ struct vnode *exe; };
static struct proc P[600];
static int nproc_;
static struct proc *cur;
struct fcred { int uid; };
static struct proc *mkproc(const char *name, int uid) {
    struct proc *p = &P[nproc_];
    *p = (struct proc){ .pid = 100 + nproc_, .ver = 1000 + nproc_, .uid = uid, .uniq = 5000 + (uint64_t)nproc_, .platform = 1 };
    nproc_++;
    strncpy(p->name, name, 32);
    return p;
}
struct proc *proc_find(int pid) { for (int i = 0; i < nproc_; i++) if (P[i].pid == pid) return P[i].refs++, &P[i]; return 0; }
int proc_rele(struct proc *p) { assert(p->refs > 0); return p->refs--, 0; }
int proc_pid(struct proc *p) { return p->pid; }
int proc_selfpid(void) { return cur->pid; }
void proc_selfname(char *b, int n) { snprintf(b, (size_t)n, "%s", cur->name); }
char *proc_best_name(struct proc *p) { return p->name; }
void fk_proc_name(int pid, char *b, int n) { struct proc *p = proc_find(pid); snprintf(b, n > 17 ? 17 : (size_t)n, "%s", p ? p->name : ""); if (p) proc_rele(p); }
uint64_t proc_uniqueid(struct proc *p) { return p->uniq; }
int proc_pidversion(struct proc *p) { return p->ver; }
static struct proc *exits_; /* a process that ends while the call runs */
int proc_exiting(struct proc *p) { return p == exits_; }
static int killed;
int proc_issignal(int pid, sigset_t m) { return killed; }
struct proc *current_proc(void) { return cur; }
int proc_suser(struct proc *p) { return p->uid ? EPERM : 0; }
uint32_t proc_platform(struct proc *p) { return (uint32_t)p->platform; }
kauth_cred_t kauth_cred_proc_ref(struct proc *p) { struct fcred *c = malloc(sizeof *c); c->uid = p->uid; return c; }
void kauth_cred_unref(kauth_cred_t *c) { free(*c); *c = 0; }
uid_t kauth_cred_getuid(kauth_cred_t c) { return (uid_t)c->uid; }
task_t proc_task(struct proc *p) { return (task_t)p; }
static int ent_calls;
boolean_t IOTaskHasEntitlement(task_t t, const char *e) {
    ent_calls++;
    for (int i = 0; i < 8 && ((struct proc *)t)->ents[i]; i++) if (!strcmp(((struct proc *)t)->ents[i], e)) return 1;
    return 0;
}
char *IOTaskGetEntitlement(task_t t, const char *e) {
    size_t l = strlen(e);
    ent_calls++;
    for (int i = 0; i < 8 && ((struct proc *)t)->ents[i]; i++) {
        const char *s = ((struct proc *)t)->ents[i];
        if (!strncmp(s, e, l) && s[l] == '=') { char *v = fk_alloc(strlen(s + l + 1) + 1); if (v) strcpy(v, s + l + 1); return v; }
    }
    return 0;
}
uint32_t cs_entitlement_flags(struct proc *p) { return 0; }
int cs_restricted(struct proc *p) { return 0; }
int proc_isinitproc(struct proc *p) { return p->pid == 1; }
static struct proc *platform_;
int csproc_get_platform_binary(struct proc *p) { return p == platform_ || p->tc; }
boolean_t proc_is_translated(struct proc *p) { return 0; }
bool proc_is_rsr(struct proc *p) { return 0; }
const char *cs_identity_get(struct proc *p) { return p->ident; }
struct vnode *proc_getexecutablevnode(struct proc *p) { if (p->exe) p->exe->refs++; return p->exe; }
off_t proc_getexecutableoffset(struct proc *p) { return 0; }
int csr_check(uint32_t m) { return EPERM; }
bool developer_mode_state(void) { return 0; }
bool research_mode_state(void) { return 0; }
bool extended_research_mode_state(void) { return 0; }
int restricted_execution_mode_state(void) { return 0; }
struct fileglob { struct vnode *vp; };
struct vnode *fg_get_vnode(struct fileglob *fg) { return fg->vp; }
struct cs_blob *csvnode_get_blob(struct vnode *vp, off_t o) { return vp->csb; }
unsigned int csblob_get_size(struct cs_blob *b) { return (unsigned int)b->len + 100; }
int csblob_get_entitlements(struct cs_blob *b, void **s, size_t *n) {
    *s = 0, *n = 0;
    if (b->err) return b->err;
    if (b->xml) *s = (void *)(uintptr_t)b->xml, *n = b->len;
    return 0;
}

/* ---- files: a list of what exists ---- */
static struct vnode V[64];
static int nv;
static struct vnode *mkfile(const char *path, int type) { struct vnode *v = &V[nv++]; strcpy(v->path, path); v->type = type; return v; }
static struct vnode *vfind(const char *p, size_t n) {
    for (int i = 0; i < nv; i++) if (strlen(V[i].path) == n && !memcmp(V[i].path, p, n)) return &V[i];
    return 0;
}
vfs_context_t vfs_context_current(void) { return 0; }
int vnode_lookup(const char *path, int fl, struct vnode **vpp, vfs_context_t ctx) {
    size_t n = strlen(path), k;
    if (!n || path[0] != '/') return ENOENT;
    int dir = n > 1 && path[n - 1] == '/';
    while (n > 1 && path[n - 1] == '/') n--;
    for (k = n; k > 1 && path[k - 1] != '/'; k--) ;
    if (n > 1) { /* every parent must be there and a directory */
        struct vnode *d = vfind(path, k > 1 ? k - 1 : 1);
        if (!d) return ENOENT;
        if (d->type != VDIR) return ENOTDIR;
    }
    struct vnode *v = vfind(path, n);
    if (!v) return ENOENT;
    if (dir && v->type != VDIR) return ENOTDIR;
    v->refs++;
    return *vpp = v, 0;
}
int vnode_put(struct vnode *v) { assert(v->refs > 0); return v->refs--, 0; }
int vnode_getfromfd(vfs_context_t c, int fd, struct vnode **v) { return EBADF; }
int vnode_vtype(struct vnode *v) { return v->type; }
static struct fmount { int x; } M;
static struct vfsstatfs MS = { "/" };
mount_t vnode_mount(struct vnode *v) { return &M; }
dev_t vnode_specrdev(struct vnode *v) { return 0; }
boolean_t vnode_is_rsr(struct vnode *v) { return 0; }
int vnode_getattr(struct vnode *v, struct vnode_attr *a, vfs_context_t c) { v->getattrs++; a->supported = a->active; a->va_mode = 0644; a->va_nlink = 1; a->va_flags = 0; a->va_extflags = 0; a->va_dirlinkcount = 1; return 0; }
int getpaths;
int vn_getpath(struct vnode *v, char *b, int *n) { getpaths++; if (v->nameless) return ENOENT; if ((size_t)*n <= strlen(v->path)) return ENOSPC; strcpy(b, v->path); *n = (int)strlen(b) + 1; return 0; }
/* file ids: the place in V plus 10, all on volume 9 */
int vfs_getbyid(fsid_t *fs, ino64_t id, vnode_t *vpp, vfs_context_t c) {
    if (fs->val[0] != 9) return EINVAL;
    if (id < 10 || id >= 10 + (uint64_t)nv || !V[id - 10].path[0]) return ENOENT;
    return V[id - 10].refs++, V[id - 10].nameless = 1, *vpp = &V[id - 10], 0;
}
static int no_path_;
int vn_getpath_fsenter(struct vnode *v, char *b, int *n) { if (no_path_) return ENOENT; v->nameless = 0; return vn_getpath(v, b, n); }
int VNOP_IOCTL(struct vnode *v, unsigned long c, void *d, int f, vfs_context_t x) { v->getattrs++; return 0; }
uint64_t vfs_flags(mount_t m) { return MNT_LOCAL | MNT_ROOTFS; }
struct vfsstatfs *vfs_statfs(mount_t m) { return &MS; }
void vfs_name(mount_t m, char *b) { strcpy(b, "apfs"); }
int utf8_normalizeOptCaseFoldToUTF8ForPath(const char *s, size_t n, bool cs, char *o, size_t cap, size_t *ol) {
    if (n >= cap) return ENAMETOOLONG;
    for (size_t i = 0; i < n; i++) o[i] = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] + 32) : s[i];
    return *ol = n, 0;
}

/* ---- the rest ---- */
static void (*in_copyin)(void); /* runs in the middle of the copyin of in_copyin_at */
static const void *in_copyin_at;
int copyin(const user_addr_t u, void *k, size_t n) {
    if (in_copyin && (const void *)u == in_copyin_at) { void (*f)(void) = in_copyin; in_copyin = 0; assert(!locked); f(); }
    return u ? memcpy(k, (void *)u, n), 0 : EFAULT;
}
int copyout(const void *k, user_addr_t u, size_t n) { return u ? memcpy((void *)u, k, n), 0 : EFAULT; }
int copyinstr(const user_addr_t u, void *k, size_t n, size_t *d) {
    if (!u) return EFAULT;
    for (size_t i = 0; i < n; i++) if (!(((char *)k)[i] = ((const char *)u)[i])) return *d = i + 1, 0;
    return *d = n, ENAMETOOLONG; /* as the kernel leaves it */
}
int copyoutstr(const void *k, user_addr_t u, size_t n, size_t *d) { size_t l = strlen(k) + 1; if (l > n) return ENAMETOOLONG; memcpy((void *)u, k, l); return *d = l, 0; }
uint64_t mach_absolute_time(void) { static uint64_t t; return t += 1000000; }
static char out_[1 << 20];
static size_t outn;
static int plines;
int fk_printf(const char *f, ...) { plines++; va_list a; va_start(a, f); int n = vsnprintf(out_ + outn, sizeof out_ - outn, f, a); va_end(a); if (outn + (size_t)n < sizeof out_) outn += (size_t)n; return n; }
void kprintf(const char *f, ...) { static char b[20000]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); }
void read_random(void *b, unsigned n) { for (unsigned i = 0; i < n; i++) ((uint8_t *)b)[i] = (uint8_t)(i * 37 + 11); }
static const char *bootargs = "";
boolean_t PE_parse_boot_argn(const char *a, void *p, int n) {
    size_t l = strlen(a);
    for (const char *s = bootargs; (s = strstr(s, a)); s += l)
        if ((s == bootargs || s[-1] == ' ') && s[l] == '=') {
            char *e;
            long v = strtol(s + l + 1, &e, 0);
            if (e != s + l + 1 && (*e == ' ' || !*e)) *(int *)p = (int)v;
            else snprintf(p, (size_t)n, "%.*s", (int)strcspn(s + l + 1, " "), s + l + 1);
            return 1;
        }
    return 0;
}
static const void *const *reg;
static int reg_error;
int mac_policy_register(struct anx_policy_conf *c, unsigned *h, void *x) { if (!reg_error) reg = c->ops; return reg_error; }
static jmp_buf panicked;
static unsigned slept;
static int on_screen;
int switch_to_video_console(void) { assert(!slept); on_screen = 1; return 0; }
void IOSleep(unsigned ms) { slept += ms; }
static char panic_text[400];
void panic(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(panic_text, sizeof panic_text, f, a); va_end(a); longjmp(panicked, 1); }
void sysctl_register_oid(struct sysctl_oid *o) { (void)o; }
int fk_out(struct sysctl_req *r, const void *p, size_t n) { if (r->len + n <= r->cap) memcpy(r->out + r->len, p, n); r->len += n; return 0; }
lck_grp_t *lck_grp_alloc_init(const char *n, int a) { static lck_grp_t g; return &g; }
lck_mtx_t *lck_mtx_alloc_init(lck_grp_t *g, int a) { static lck_mtx_t l[32]; static int n; assert(n < 32); return &l[n++]; }
lck_spin_t *lck_spin_alloc_init(lck_grp_t *g, int a) { static lck_spin_t l[8]; static int n; assert(n < 8); return &l[n++]; }
void lck_mtx_lock(lck_mtx_t *l) { assert(!l->held); l->held = 1; locked++; }
void lck_mtx_unlock(lck_mtx_t *l) { assert(l->held); l->held = 0; locked--; }
void lck_spin_lock(lck_spin_t *l) { assert(!l->held); l->held = 1; locked++; }
void lck_spin_unlock(lck_spin_t *l) { assert(l->held); l->held = 0; locked--; }

/* ---- a compiled profile (spec/14 §1): NODES of up to 65535 filters, the file and mach operations start at
 * node 0, the others are allowed ---- */
static uint8_t prof[600000];
static uint32_t prof_len;
static void w16(uint32_t at, unsigned v) { prof[at] = (uint8_t)v, prof[at + 1] = (uint8_t)(v >> 8); }
/* n filters of kind id (argument: the string s, or the number arg when s is NULL), no match goes on to the next; the last
 * node returns flags (0 allow, 5 deny + report). match: where a match goes, flags2 */
static void mkprof(unsigned n, int id, const char *s, unsigned arg, unsigned flags, unsigned flags2) {
    memset(prof, 0, sizeof prof);
    unsigned nodes = n + 3;
    w16(2, nodes), prof[4] = ANX_SB_OPS;
    uint32_t t = ANX_SB_HDR + 2 * ANX_SB_OPS, node0 = (t + 7) & ~7u, data0 = node0 + 8 * nodes;
    for (unsigned i = 0; i < n; i++) {
        uint32_t o = node0 + 8 * i;
        prof[o] = 0, prof[o + 1] = (uint8_t)id, w16(o + 2, s ? 0 : arg), w16(o + 4, n + 1), w16(o + 6, i + 1);
    }
    prof[node0 + 8 * n] = 1, prof[node0 + 8 * n + 1] = (uint8_t)flags;
    prof[node0 + 8 * n + 8] = 1, prof[node0 + 8 * n + 9] = (uint8_t)flags2;
    prof_len = data0;
    prof[node0 + 8 * n + 16] = 1;
    for (unsigned op = 0; op < ANX_SB_OPS; op++)
        if (op != ANX_OP_MACH_LOOKUP && op != ANX_OP_FILE_MAP_EXECUTABLE && (op < ANX_OP_FILE_READ_DATA || op > ANX_OP_FILE_WRITE_UNLINK)) w16(ANX_SB_HDR + 2 * op, n + 2);
    if (s) { w16(data0, (unsigned)strlen(s) + 1); strcpy((char *)prof + data0 + 2, s); prof_len = data0 + 2 + (uint32_t)strlen(s) + 1; }
}
static int call(struct proc *p, int n, void *arg) { struct proc *o = cur; cur = p; int e = anx_sbx_syscall(p, n, (user_addr_t)(uintptr_t)arg); cur = o; assert(!locked); return e; }
static int apply(struct proc *p, const char *ctr) { uint64_t r[4] = { (uintptr_t)prof, prof_len, (uintptr_t)ctr, ctr ? strlen(ctr) + 1 : 0 }; return call(p, 0, r); }
static char tok[ANX_TOKEN_MAX + 1];
static int issue(struct proc *p, int type, const char *path, uint64_t fl, int pid, int ver) {
    uint64_t r[7] = { (uintptr_t)"my.class", (uint64_t)type, (uintptr_t)path, fl, (uintptr_t)tok, (uint64_t)pid, (uint64_t)ver };
    memset(tok, 0, sizeof tok);
    return call(p, 5, r);
}
static int consume(struct proc *p, uint64_t *h) { uint64_t r[3] = { (uintptr_t)tok, strlen(tok) + 1, (uintptr_t)h }; *h = 99; return call(p, 6, r); }
static int opens(struct proc *p, struct vnode *v) { struct proc *o = cur; cur = p; int e = anx_v_open(0, v, 0, ANX_FREAD); cur = o; assert(!locked); return !e; }
static int maps(struct proc *p, struct vnode *v, int prot) {
    struct proc *o = cur; struct fileglob fg = { v }; int mp = 7; cur = p;
    int (*h)(kauth_cred_t, struct fileglob *, void *, int, int, uint64_t, int *) = (int (*)(kauth_cred_t, struct fileglob *, void *, int, int, uint64_t, int *))(uintptr_t)anx_ops[36];
    int e = h(0, &fg, 0, prot, 2, 0, &mp); cur = o; assert(!locked && mp == 7); return !e;
}
static int forks(struct proc *p, struct proc *c) { struct proc *o = cur; cur = p; int e = anx_fork_check(0, p); if (!e) anx_fork(0, c); cur = o; assert(!locked); return e; }
static void exits(struct proc *p) { anx_exit(p); }

/* the exec hook with the "Sandbox" attribute name / container */
static int exec_(struct proc *p, struct cs_blob *csb, const char *name, const char *ctr) {
    static uint8_t a[ANX_SA_LEN];
    static struct vnode v = { "/x/prog", VREG };
    memset(a, 0, sizeof a);
    a[4] = 0x50, a[5] = 4, a[8] = (uint8_t)strlen(name), a[12] = (uint8_t)strlen(ctr);
    memcpy(a + ANX_SA_NAME, name, strlen(name)), memcpy(a + ANX_SA_CTR, ctr, strlen(ctr));
    v.csb = csb;
    struct proc *o = cur;
    cur = p;
    int dis = 0, e = anx_c_update_execve(0, 0, p, &v, 0, 0, 0, 0, 0, 0, a, sizeof a, &dis);
    cur = o;
    assert(!locked);
    return e;
}
static int q51(struct proc *asker, struct proc *t, int sel, char *b, uint64_t cap) { uint64_t sz = cap, r[5] = { (uint64_t)sel, (uint64_t)t->pid, (uint64_t)t->ver, (uintptr_t)b, (uintptr_t)&sz }; return call(asker, 51, r); }

static struct cs_blob mkents(char *b, const char *profile, size_t n) {
    static const char h[] = "<dict><key>com.apple.security.app-sandbox</key><true/><key>com.apple.private.sandbox.profile</key><string>";
    size_t at = 8;
    memset(b, 0, 8);
    memcpy(b + at, h, sizeof h - 1), at += sizeof h - 1;
    memcpy(b + at, profile, n), at += n;
    memcpy(b + at, "</string></dict>", 16), at += 16;
    return (struct cs_blob){ b, at, 0 };
}

static void test_exec_names(void) {
    static char x[70000], big[60000], b[ANX_SA_CTR_MAX];
    struct proc *p = mkproc("names", 501);
    struct cs_blob c = mkents(x, "plugin", 6);
    assert(!exec_(p, &c, "application", "com.ex.a") && !q51(p, p, 0, b, sizeof b) && !strcmp(b, "plugin"));
    /* who may ask: root, the same user, a program of the system; another user learns neither name nor container */
    struct proc *root = mkproc("root", 0), *same = mkproc("same", 501), *other = mkproc("other", 502);
    for (int sel = 0; sel < 2; sel++) {
        const char *want = sel ? "com.ex.a" : "plugin";
        assert(!q51(root, p, sel, b, sizeof b) && !strcmp(b, want));
        assert(!q51(same, p, sel, b, sizeof b) && !strcmp(b, want));
        strcpy(b, "untouched");
        assert(q51(other, p, sel, b, sizeof b) == EPERM && !strcmp(b, "untouched"));
        platform_ = other;
        assert(!q51(other, p, sel, b, sizeof b) && !strcmp(b, want));
        platform_ = 0;
    }
    assert(p->refs == 0);
    exits(root), exits(same), exits(other);
    /* not a name: the exec is refused, nothing is kept */
    memset(big, 'a', sizeof big);
    big[1] = 0;
    c = mkents(x, big, 20002);
    assert(exec_(p, &c, "application", "com.ex.a") == EINVAL && q51(p, p, 0, b, sizeof b) == ANX_ENODATA);
    exits(p);
    /* the longest name call 51 can answer, and one byte more */
    memset(big, 'a', sizeof big);
    c = mkents(x, big, ANX_SA_CTR_MAX - 1);
    assert(!exec_(p, &c, "", "") && !q51(p, p, 0, b, sizeof b) && strlen(b) == ANX_SA_CTR_MAX - 1);
    c = mkents(x, big, ANX_SA_CTR_MAX);
    assert(exec_(p, &c, "", "") == EINVAL);
    c = mkents(x, big, 50000);
    assert(exec_(p, &c, "", "") == EINVAL);
    /* entitlements the kernel cannot vouch for are not "none" */
    c = (struct cs_blob){ 0, 0, 85 };
    assert(exec_(p, &c, "", "") == EINVAL);
    c = (struct cs_blob){ 0, 0, 0 };
    assert(!exec_(p, &c, "", ""));
    exits(p);
}

static void test_reinit(void) {
    struct proc *p = mkproc("reinit", 501);
    uint64_t want;
    char hex[24];
    mkprof(1, ANX_F_PATH, "/a", 0, 0, 0);
    assert(!apply(p, 0));
    /* a second, different profile in report mode: the first is kept, the log names the second */
    mkprof(1, ANX_F_PATH, "/b", 0, 0, 0);
    want = anx_prof_hash(prof, prof_len);
    struct proc *q = mkproc("other", 501);
    /* anx_last holds the last one loaded: load it, then another */
    assert(!apply(p, "/Users/a/Library/Containers/x"));
    mkprof(1, ANX_F_PATH, "/c", 0, 0, 0);
    assert(!apply(q, 0));
    mkprof(1, ANX_F_PATH, "/b", 0, 0, 0);
    assert(!apply(p, 0));
    anx_fmt_x(hex, sizeof hex, want);
    int seen = 0;
    for (int i = 0; i < ANX_LOG_SLOTS; i++) seen += anx_L.ent[i].key && !strcmp(anx_L.ent[i].who, "reinit") && strstr(anx_L.ent[i].args, hex);
    assert(seen);
    exits(p), exits(q);
}
/* the same with another load during the call */
static struct proc *loader_;
static void load_other(void) { mkprof(1, ANX_F_PATH, "/d", 0, 0, 0); assert(!apply(loader_, 0)); }
static void test_reinit_during_load(void) {
    static const char ctr[] = "/Users/a/Library/Containers/y";
    struct proc *p = mkproc("reinit2", 501);
    loader_ = mkproc("loader", 501);
    mkprof(1, ANX_F_PATH, "/a", 0, 0, 0);
    assert(!apply(p, 0));
    mkprof(1, ANX_F_PATH, "/b", 0, 0, 0);
    in_copyin = load_other, in_copyin_at = ctr;
    assert(!apply(p, ctr) && !in_copyin);
    exits(p), exits(loader_);
}

/* what a user's programs make the kext keep has a limit, and what they make it write too */
static void test_user_limits(void) {
    struct proc *p = mkproc("Enforced", 501), *r = mkproc("Enforced", 0), *o = mkproc("Enforced", 502), *loop = mkproc("loop", 501);
    const size_t before = anx_users_total;
    int a = anx_acct_open(501);
    const size_t rest = ANX_USER_MAX - anx_accts[a].n;
    assert(!anx_acct_take(a, rest));
    mkprof(1, ANX_F_PATH, "/limit", 0, 0, 0);
    assert(apply(p, 0) == ENOMEM);
    assert(!apply(r, 0) && !apply(o, 0)); /* root and another user load theirs */
    anx_acct_give(a, rest), anx_acct_close(a);
    assert(!apply(p, 0));
    exits(p), exits(r), exits(o);
    /* a refused profile costs nothing afterwards */
    const size_t now = anx_users_total;
    memset(prof, 0xff, prof_len);
    for (int i = 0; i < 100; i++) apply(loop, 0);
    assert(anx_users_total == now);
    /* the same line again and again */
    mkprof(1, ANX_F_PATH, "/x", 0, 0, 0);
    assert(!apply(loop, 0));
    plines = 0;
    for (int i = 0; i < 5000; i++) {
        mkprof(1, ANX_F_PATH, i & 1 ? "/y" : "/z", 0, 0, 0);
        assert(!apply(loop, 0));
    }
    if (plines > 3 * ANX_SAY) fprintf(stderr, "%d lines\n", plines);
    assert(plines && plines <= 3 * ANX_SAY);
    exits(loop);
    mkprof(1, ANX_F_PATH, "/last", 0, 0, 0);
    struct proc *l = mkproc("last", 0);
    assert(!apply(l, 0));
    exits(l);
    assert(anx_users_total <= before + sizeof(struct anx_prof) + ANX_PROFILE_MAX);
}

/* cfprefsd asks whether an app may use a settings domain outside its container (the approval form of call 2: 0xa8 bytes);
 * "no" sends it to the container. The profile's answer for these questions about a program with a container, in report mode
 * too, and for no other */
static int asks(struct proc *asker, struct proc *t, const char *op, const char *dom) {
    uint64_t ans = 7, len = 128, r[ANX_CALL2_REQ_LEN / 8] = { (uintptr_t)&ans, (uint64_t)t->pid, (uintptr_t)op, ANX_F_GLOBAL_NAME, (uintptr_t)dom, ANX_CALL2_APPROVAL | 1 };
    r[ANX_CALL2_LEN_PTR_WORD] = (uintptr_t)&len;
    assert(!call(asker, 2, r) && ans <= 1 && !len); /* never a category */
    return ans != 0;
}
static void test_settings_place(void) {
    struct proc *d = mkproc("cfprefsd", 501), *box = mkproc("boxed", 501), *none = mkproc("nobox", 501), *may = mkproc("may", 501);
    static const char *const ops[] = { "user-preference-read", "managed-preference-read", "user-preference-write" };
    /* a profile that refuses everything, and one that allows it */
    mkprof(1, ANX_F_PATH, "/x", 0, 5, 5);
    for (int op = 0; op < ANX_SB_OPS; op++) w16(ANX_SB_HDR + 2 * op, 0);
    assert(!apply(box, "/Users/a/Library/Containers/com.ex.boxed/Data") && !apply(none, 0));
    mkprof(1, ANX_F_PATH, "/x", 0, 0, 0);
    assert(!apply(may, "/Users/a/Library/Containers/com.ex.may/Data"));
    for (int i = 0; i < 3; i++) {
        assert(asks(d, box, ops[i], "com.ex.boxed"));   /* its own: into the container */
        assert(!asks(d, may, ops[i], "com.ex.shared")); /* allowed: stays where everybody's is */
        assert(!asks(d, none, ops[i], "com.ex.boxed")); /* no container to go to: as before */
        assert(!asks(d, d, ops[i], "com.ex.boxed"));    /* no sandbox at all */
    }
    assert(!asks(d, box, "file-read-data", "com.ex.boxed") && !asks(d, box, "mach-lookup", "com.ex.boxed")); /* reported only */
    exits(d), exits(box), exits(none), exits(may);
}

static void test_missing_files(void) {
    struct proc *p = mkproc("issuer", 501), *c = mkproc("holder2", 501);
    struct vnode *closed = vfind("/etc/closed", 11), *f;
    uint64_t h;
    static const struct { const char *path; int e; const char *data; } t[] = {
        { "/new", 0, "/new" }, { "//new", 0, "/new" }, { "/", 0, "/" }, { "/etc/new", 0, "/etc/new" }, { "/etc//new", 0, "/etc/new" },
        { "/etc/", 0, "/etc" }, { "/etc/new/", ENOENT, 0 }, { "/no/new", ENOENT, 0 }, { "/etc/no/new", ENOENT, 0 }, { "/no/..", ENOENT, 0 },
        { "/no/.", ENOENT, 0 }, { "", ENOENT, 0 }, { "new", ENOENT, 0 }, { "/etc/closed/new", ENOTDIR, 0 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        int e = issue(p, 0, t[i].path, 0, 0, 0);
        const char *d = e ? 0 : tok + 0x70 + strlen("my.class;");
        if (e != t[i].e || (d && strcmp(d, t[i].data))) fprintf(stderr, "issue for %s: %d \"%s\"\n", t[i].path, e, d ? d : "");
        assert(e == t[i].e && (!d || !strcmp(d, t[i].data)) && (!e || !tok[0]));
    }
    /* what the holder of the extension for a file missing under "/" gets: that file, nothing else */
    mkprof(1, ANX_F_EXTENSION, "my.class", 0, 5, 0);
    strcpy(c->name, "Enforced");
    assert(!apply(c, 0) && !opens(c, closed));
    assert(!issue(p, 0, "/new", 0, 0, 0) && !consume(c, &h) && h == 1);
    assert(!opens(c, closed));
    f = mkfile("/new", VREG);
    assert(opens(c, f));
    f->path[0] = 0;
    exits(c), exits(p);
}

static void test_binding(void) {
    struct proc *a = mkproc("sender", 501), *b = mkproc("meant", 501), *c = mkproc("other", 501);
    struct vnode *closed = vfind("/etc/closed", 11);
    uint64_t h;
    mkprof(1, ANX_F_EXTENSION, "my.class", 0, 5, 0);
    for (int boxed = 0; boxed < 2; boxed++) { /* neither is enforced: report mode */
        if (boxed) assert(!apply(b, 0) && !apply(c, 0));
        assert(!issue(a, 0, "/etc/closed", ANX_XI_PID, b->pid, 0) && consume(c, &h) == EPERM && h == 99);
        assert(!issue(a, 0, "/etc/closed", ANX_XI_PID | ANX_XI_PIDVER, b->pid, b->ver) && consume(c, &h) == EPERM);
        assert(!consume(b, &h) && h == (boxed ? 1 : ANX_EXT_HANDLE_NONE));
        /* no token for a process that is not there, or is another one by now */
        assert(issue(a, 0, "/etc/closed", ANX_XI_PID | ANX_XI_PIDVER, b->pid, b->ver + 1) == ESRCH && !tok[0]);
        assert(issue(a, 0, "/etc/closed", ANX_XI_PID, 99999, 0) == ESRCH && !tok[0]);
        /* no token at all */
        strcpy(tok, "made up");
        assert(consume(c, &h) == EINVAL && h == 99);
    }
    /* enforced from here on: only b holds the extension */
    strcpy(c->name, "Enforced");
    assert(!opens(c, closed));
    strcpy(b->name, "Enforced");
    assert(opens(b, closed));
    exits(a), exits(b), exits(c);
    /* a process without a sandbox keeps no extension (27.3) */
    b = mkproc("Enforced", 501);
    assert(!issue(a, 0, "/etc/closed", 0, 0, 0) && !consume(b, &h) && h == ANX_EXT_HANDLE_NONE);
    assert(!issue(a, 3, 0, ANX_XI_PID, c->pid, 0) && !consume(b, &h) && h == ANX_EXT_HANDLE_NONE);
    uint64_t rel[3] = { h, 0, 0 };
    assert(!call(b, 7, rel)); /* giving it back is no error */
    assert(!apply(b, 0) && !opens(b, closed));
    exits(b);
}

static void test_temp_files(void) {
    struct proc *p = mkproc("Enforced", 501);
    char n[200];
    uint64_t h;
    struct vnode *f = mkfile("/etc/doc", VREG), *t = mkfile("/t", VREG);
    mkprof(1, ANX_F_EXTENSION, "my.class", 0, 5, 0);
    assert(!apply(p, 0) && !issue(p, 0, "/etc/doc", 0, 0, 0) && !consume(p, &h) && opens(p, f));
    static const struct { const char *f; int yes; } c[] = { { "%s", 1 }, { "%s-ABCDEF", 1 }, { "%sX", 1 }, { "%s-dir/in", 1 }, { ".sb-00000000-ABCDEF", 0 },
        { ".sb-1234567890", 0 }, { ".sb-", 0 }, { ".txt", 0 }, { "%.11s", 0 }, { "x%s", 0 } };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        strcpy(t->path, "/etc/doc");
        snprintf(n, sizeof n, c[i].f, anx_sentinel_val);
        strcat(t->path, n);
        if (opens(p, t) != c[i].yes) fprintf(stderr, "%s: %d\n", t->path, !c[i].yes);
        assert(opens(p, t) == c[i].yes);
    }
    t->path[0] = f->path[0] = 0;
    exits(p);
}

static void test_fork(void) {
    struct proc *p = mkproc("Enforced", 501), *c = mkproc("Enforced", 501), *d = mkproc("Enforced", 501);
    struct vnode *closed = vfind("/etc/closed", 11);
    mkprof(1, ANX_F_PATH, "/x", 0, 5, 0);
    assert(!apply(p, "/Users/a/Library/Containers/x") && !opens(p, closed));
    assert(!forks(p, c) && !opens(c, closed));
    /* the child's entry is there before the fork */
    cur = p;
    assert(!anx_fork_check(0, p));
    fail_at = 0;
    anx_fork(0, d);
    fail_at = -1;
    assert(anx_sbx_is_sandboxed(d) && !opens(d, closed));
    /* no memory for it: no fork */
    fail_at = 0;
    assert(forks(p, mkproc("Enforced", 501)) == ENOMEM);
    fail_at = -1;
    /* an unsandboxed process forks without memory for us */
    fail_at = 0;
    assert(!forks(mkproc("free", 501), mkproc("free2", 501)));
    fail_at = -1;
    exits(p), exits(c), exits(d);
}

static size_t rd(struct proc *p, int (*f)(struct sysctl_oid *, void *, int, struct sysctl_req *), int *e) {
    static char b[1 << 20];
    struct sysctl_req r = { b, sizeof b, 0 };
    struct proc *o = cur;
    cur = p;
    *e = f(0, 0, 0, &r);
    cur = o;
    return r.len;
}
/* call 21: a search hit is shown exactly when the program could open the file */
static int bulk_ver(struct proc *t, int ver, const char *op, uint8_t *b) {
    static struct anx_bulk_item it[4];
    int ids[4] = { (int)(vfind("/etc/closed", 11) - V), (int)(vfind("/etc/open", 9) - V), 60, (int)(vfind("/etc/open", 9) - V) };
    for (int i = 0; i < 4; i++) it[i].oid = 10 + (uint64_t)ids[i], it[i].fsid[0] = i == 3 ? 8 : 9;
    struct anx_bulk_req r = { (uint64_t)t->pid, (uint64_t)ver, (uintptr_t)op, 0, 4, (uintptr_t)it, (uintptr_t)b };
    static struct proc *mds;
    if (!mds) mds = mkproc("mds_stores", 0);
    memset(b, 1, 5);
    int e = call(mds, 21, &r);
    assert(b[4] == 1 && !t->refs);
    for (int i = 0; i < nv; i++) assert(!V[i].refs);
    return e;
}
static int bulk(struct proc *t, const char *op, uint8_t *b) { return bulk_ver(t, t->ver, op, b); }
static int ans(const uint8_t *b, int c, int o, int none, int vol) { return b[0] == c && b[1] == o && b[2] == none && b[3] == vol; }
/* everything allowed but the file operations on /etc/closed: a path is a packed pattern (sbeval_test.c), not a string */
static void mkclosed(void) {
    static const uint8_t lit[] = { 0x4a, '/', 'e', 't', 'c', '/', 'c', 'l', 'o', 's', 'e', 'd', 0x0f, 0x00, 0x0f, 0x0a };
    mkprof(1, ANX_F_PATH, "0123456789abcdef", 0, 0, 5);
    w16(prof_len - 19, sizeof lit), memcpy(prof + prof_len - 17, lit, sizeof lit);
}
static void test_bulk(void) {
    struct proc *none = mkproc("plain", 501), *rep = mkproc("Reported", 501), *enf = mkproc("Enforced", 501);
    struct vnode *closed = vfind("/etc/closed", 11), *open = mkfile("/etc/open", VREG);
    uint8_t b[5];
    /* no sandbox, and one that is only reported: every byte is written, nothing is refused or looked up */
    mkclosed();
    assert(!apply(rep, 0) && !apply(enf, 0));
    int g = getpaths;
    assert(!bulk(none, "file-read-data", b) && ans(b, 0, 0, 0, 0));
    assert(!bulk(rep, "file-read-data", b) && ans(b, 0, 0, 0, 0) && opens(rep, closed) && !bulk(rep, "forbidden-x", b) && ans(b, 0, 0, 0, 0));
    assert(getpaths == g + 1);
    /* an enforced one: as opening them */
    assert(!bulk(enf, "file-read-data", b) && ans(b, EPERM, 0, ENOENT, EINVAL));
    assert(!opens(enf, closed) && opens(enf, open));
    assert(!bulk(enf, "forbidden-x", b) && ans(b, EPERM, EPERM, EPERM, EPERM));
    /* a path nobody knows is refused, as in the hooks */
    no_path_ = 1;
    assert(!bulk(enf, "file-read-data", b) && ans(b, ENOENT, ENOENT, ENOENT, EINVAL));
    no_path_ = 0, closed->nameless = open->nameless = 0;
    /* no answer at all rather than a wrong one */
    assert(bulk(enf, "no-such-operation", b) == EINVAL && ans(b, 1, 1, 1, 1));
    assert(bulk_ver(enf, enf->ver + 1, "file-read-data", b) == ESRCH && ans(b, 1, 1, 1, 1));
    assert(bulk_ver(enf, enf->ver + 1, "no-such-operation", b) == ESRCH); /* found out before the rest is looked at */
    exits_ = enf;
    assert(bulk(enf, "file-read-data", b) == ESRCH && ans(b, 1, 1, 1, 1));
    exits_ = 0, killed = 1;
    assert(bulk(none, "file-read-data", b) == EINTR && ans(b, 1, 1, 1, 1));
    killed = 0;
    for (int i = 0; i < 3; i++) {
        fail_at = i;
        assert(bulk(enf, "file-read-data", b) == ENOMEM && ans(b, 1, 1, 1, 1));
    }
    fail_at = -1;
    /* a caller whose own enforced sandbox forbids asking */
    mkclosed();
    w16(ANX_SB_HDR + 2 * (uint32_t)anx_op_number("sandbox-check"), 2);
    struct proc *ask = mkproc("Enforced", 501);
    assert(!apply(ask, 0));
    struct anx_bulk_item it = { 10 + (uint64_t)(open - V), { 9, 0 } };
    struct anx_bulk_req r = { (uint64_t)none->pid, (uint64_t)none->ver, (uintptr_t)"file-read-data", 0, 1, (uintptr_t)&it, (uintptr_t)b };
    b[0] = 1;
    assert(call(ask, 21, &r) == EPERM && b[0] == 1);
    strcpy(ask->name, "Reported");
    assert(!call(ask, 21, &r) && b[0] == 0);
    open->path[0] = 0;
    exits(ask), exits(none), exits(rep), exits(enf);
}

/* ansb_enforce_own: who is held to the profile it put on itself */
static void test_own(void) {
    struct vnode *f = mkfile("/own", VREG);
    struct proc *init = mkproc("launchd", 0), *app = mkproc("Browser Helper", 501), *kid = mkproc("kid", 501), *sys = mkproc("mdworker", 501),
                *boxed = mkproc("boxed", 501), *ent = mkproc("entitled", 501), *late = mkproc("late", 501);
    init->pid = 1;
    ent->ents[0] = "com.apple.security.app-sandbox", sys->tc = 1;
    mkprof(1, ANX_F_PATH, "/other", 0, 5, 0); /* everything but /other is denied */
    /* off: reported only */
    assert(!apply(late, 0) && opens(late, f));
    exits(late);
    anx_enforce_own = 1;
    /* no trust list, so launchd is no platform code: nobody is held, the system's programs could not be told apart */
    assert(!apply(late, 0) && opens(late, f));
    init->tc = 1;
    /* what already ran stays as it was; what applies one now is held, and so are its children and what they exec */
    assert(opens(late, f));
    assert(opens(app, f) && !apply(app, 0) && !opens(app, f));
    /* and the log says so, once for each program */
    const char *line = strstr(out_, "Browser Helper (no identifier) puts a sandbox on itself: held to it");
    assert(line && !strstr(line + 1, "Browser Helper (no identifier) puts"));
    struct proc *again = mkproc("Browser Helper", 501);
    assert(!apply(again, 0) && !strstr(line + 1, "Browser Helper (no identifier) puts") && strstr(out_, "late (no identifier) puts a sandbox on itself: reported only\n"));
    exits(again);
    assert(!forks(app, kid) && !opens(kid, f));
    exits(app);
    assert(!opens(kid, f));
    /* another profile on top is refused and changes nothing, the same one again is fine */
    assert(!apply(kid, 0));
    mkprof(1, ANX_F_PATH, "/own", 0, 5, 0);
    assert(apply(kid, 0) == EPERM && !opens(kid, f));
    mkprof(1, ANX_F_PATH, "/other", 0, 5, 0);
    /* never: the system's own programs, whatever their name, and apps whose sandbox the system set up */
    strcpy(sys->name, "Browser Helper");
    assert(!apply(sys, 0) && opens(sys, f));
    assert(!apply(boxed, "/Users/a/Library/Containers/z") && opens(boxed, f));
    assert(!apply(ent, 0) && opens(ent, f));
    /* rule 2: the system's page process, known by its signature; not a program that only claims the identifier, and not with rule 1 */
    struct proc *web = mkproc("web", 501), *web1 = mkproc("web1", 501), *fake = mkproc("fake", 501);
    web->tc = web1->tc = 1, web->ident = web1->ident = fake->ident = "com.apple.WebKit.WebContent", sys->ident = "com.apple.mdworker";
    assert(!apply(web1, 0) && opens(web1, f));
    anx_enforce_own = 2;
    assert(!apply(web, "/Users/a/Library/Containers/s") && !opens(web, f) && !apply(fake, 0) && opens(fake, f));
    exits(sys);
    assert(!apply(sys, 0) && opens(sys, f));
    anx_enforce_own = 1;
    exits(web), exits(web1), exits(fake);
    /* a profile that can't be read is refused, not waved through */
    prof[4] ^= 0x55;
    struct proc *bad = mkproc("bad", 501);
    assert(apply(bad, 0) == EINVAL);
    anx_enforce_own = 0;
    exits(kid), exits(sys), exits(boxed), exits(ent), exits(late), exits(bad);
    init->pid = 9999;
}
/* launchd as platform code: the trust list is there, so ansb_enforce_own holds somebody */
static void trusted_launchd(int on) { struct proc *i = proc_find(1); if (!i) i = mkproc("launchd", 0), i->pid = 1, i->refs++; i->tc = on; proc_rele(i); }
/* a library may be mapped as code only from where the profile says so; as data, or when nothing is held, from anywhere */
static void test_map(void) {
    struct vnode *in = mkfile("/lib", VREG), *out = mkfile("/evil", VREG);
    struct proc *app = mkproc("Map Helper", 501), *free_ = mkproc("free", 501), *rep = mkproc("reported", 501);
    mkprof(1, ANX_F_PATH, "\x43/lib\x0f\x0a", 0, 5, 0); /* the compiled form of: starts with /lib */
    assert(maps(free_, out, 5));
    trusted_launchd(1);
    anx_enforce_own = 0;
    assert(!apply(rep, 0) && maps(rep, out, 5));
    anx_enforce_own = 1;
    assert(!apply(app, 0) && maps(app, in, 5) && !maps(app, out, 5) && !maps(app, out, 4) && maps(app, out, 1) && maps(app, out, 3));
    assert(maps(app, 0, 5)); /* no file */
    exits(app), exits(rep);
    trusted_launchd(0), anx_enforce_own = 0;
}
static void test_sysctls(void) {
    struct proc *u = mkproc("sysctl", 501), *r = mkproc("sysctl", 0);
    int e;
    assert(!rd(u, anx_sysctl_unimpl, &e) && e == EPERM && !rd(u, anx_sysctl_denies, &e) && e == EPERM);
    assert(rd(r, anx_sysctl_unimpl, &e) > 100 && !e && rd(r, anx_sysctl_denies, &e) > 100 && !e);
    assert(rd(u, anx_sysctl_eval, &e) > 100 && !e); /* counters only */
}

/* ansb_enforce_proc goes by the whole name, in the hooks and in call 2 */
static void test_long_name(void) {
    struct proc *p = mkproc("com.apple.WebKit.WebContent.x", 501), *l = mkproc("launchd", 0);
    mkprof(1, ANX_F_PATH, "/x", 0, 5, 0);
    assert(!apply(p, 0) && !opens(p, vfind("/etc/closed", 11)));
    uint64_t ans = 0, r[7] = { (uintptr_t)&ans, (uint64_t)p->pid, (uintptr_t)"mach-lookup", 2, (uintptr_t)"com.x", 0, 0 };
    assert(!call(l, 2, r) && ans == 1);
    exits(p);
}

/* what a question costs is bounded, also in filters the kext answers */
static void test_budget(void) {
    static char x[200000];
    struct proc *p = mkproc("Enforced", 501);
    struct vnode *exe = mkfile("/x/prog", VREG), *f = vfind("/etc/closed", 11);
    struct cs_blob b = { x, sizeof x, 0 };
    p->exe = exe, exe->csb = &b;
    mkprof(65000, 0x57, "com.x.none", 0, 0, 5);
    assert(!apply(p, 0));
    ent_calls = 0;
    assert(!opens(p, f) && ent_calls <= (int)(2 * (ANX_SB_WORK / sizeof x)) + 2); /* denied: out of steps */
    exits(p);
    /* one it holds costs more: its XML is parsed */
    p = mkproc("Enforced", 501), p->exe = exe, p->ents[0] = "com.x.held=v";
    mkprof(1000, 0x58, "com.x.held", 0, 5, 5);
    for (uint32_t i = 0, node0 = (ANX_SB_HDR + 2 * ANX_SB_OPS + 7) & ~7u; i < 1000; i++) w16(node0 + 8 * i + 4, i + 1); /* matches go on */
    ent_calls = 0;
    assert(!apply(p, 0) && !opens(p, f) && ent_calls <= 24);
    exits(p);
    /* a program of the usual kind: 2 KB of entitlements, 40 such filters a question */
    p = mkproc("Enforced", 501), p->exe = exe, b.len = 2000;
    mkprof(40, 0x57, "com.x.none", 0, 0, 5);
    assert(!apply(p, 0) && opens(p, f));
    exits(p);
    p = mkproc("Enforced", 501);
    mkprof(5000, 0x39, 0, 1, 0, 5); /* file-attribute datavault */
    f->getattrs = 0;
    assert(!apply(p, 0) && opens(p, f) && f->getattrs == 1);
    exits(p);
    p = mkproc("Enforced", 501), p->exe = exe;
    mkprof(65000, 0x27, "/nothing", 0, 0, 5); /* process-path */
    getpaths = 0;
    assert(!apply(p, 0) && !opens(p, f) && getpaths <= (int)(ANX_SB_WORK / 500) + 1);
    exits(p);
    exe->path[0] = 0;
}

/* a container path that is too long is refused and not printed */
static void test_long_container(void) {
    static char big[ANX_CTR_PATH_MAX + 10];
    struct proc *m = mkproc("containermanagerd", 0), *q = mkproc("app", 501);
    m->ents[0] = anx_ent_manager;
    memset(big, 'p', sizeof big - 1);
    uint64_t r[3] = { (uint64_t)q->pid, q->uniq, (uintptr_t)big };
    outn = 0;
    assert(call(m, 66, r) == ENAMETOOLONG && !strstr(out_, "pppp"));
}

/* the log is full: a new pair of program and hook costs no path lookup and no lock */
static void test_full_log(void) {
    struct proc *p = mkproc("late", 501);
    cur = p;
    struct vnode *v = vfind("/etc/closed", 11);
    getpaths = 0;
    anx_h_vnode_check_access(0, (uint64_t)(uintptr_t)v, 0, 0, 0, 0);
    assert(getpaths == 1);
    uint32_t used = anx_L.used, over = anx_L.overflow;
    anx_L.used = ANX_LOG_HOOK_MAX;
    strcpy(p->name, "later");
    lck_spin_t *l = anx_lock;
    static lck_spin_t held = { 1 }; /* taking it would stop the test */
    anx_lock = &held;
    anx_h_vnode_check_access(0, (uint64_t)(uintptr_t)v, 0, 0, 0, 0);
    assert(getpaths == 1 && anx_L.overflow == over + 1);
    anx_lock = l, anx_L.used = used;
}

int main(void) {
    const int own_default = anx_enforce_own;
    cur = mkproc("kernel_task", 0);
    mkfile("/", VDIR), mkfile("/etc", VDIR), mkfile("/etc/closed", VREG);
    /* the rescue argument: the sysctls and the calls only */
    bootargs = "ansb_off=1 ansb_enforce=1";
    assert(!anx_sbx_start(0, 0));
    int n = 0;
    for (int i = 0; i < 512; i++) n += reg[i] != 0;
    assert(n == 2 && reg[ANX_SLOT_POLICY_INITBSD] && reg[ANX_SLOT_POLICY_SYSCALL] && !anx_eval_on && !anx_enforcing(cur, "x") && !anx_enforcing(cur, "siriactionsd"));
    assert(!strcmp(anx_sentinel_val, anx_sentinel_off) && strstr(out_, "PROTECTION IS OFF"));
    mkprof(1, ANX_F_PATH, "/a", 0, 5, 5);
    struct proc *p = mkproc("app", 501);
    char b[64] = "";
    uint64_t r4[5] = { (uint64_t)p->pid, 0, (uintptr_t)b, sizeof b, 0 };
    assert(!apply(p, "/Users/a/c") && !call(p, 4, r4) && !strcmp(b, "/Users/a/c")); /* containers are still told */
    exits(p);
    /* the kernel refuses the policy: the start ends there and says why */
    reg_error = EEXIST;
    if (!setjmp(panicked)) anx_sbx_start(0, 0), assert(!"no panic");
    assert(strstr(panic_text, "AnathemaSandbox") && strstr(panic_text, "error 17"));
    /* it was on the screen first, long enough to read or photograph */
    assert(on_screen && slept >= 30000 && strstr(out_, "app protection (AnathemaSandbox) did not start, error 17") && strstr(out_, "anathema.summyt.net/help"));
    reg_error = 0;
    /* the real one; two programs are enforced */
    bootargs = "ansb_enforce=1 ansb_enforce_proc=Enforced,com.apple.WebKit.WebContent.x";
    anx_off = 0, anx_eval_on = anx_enforce_self = 1, anx_conf.ops = anx_ops, anx_L = (struct anx_log){ 0 };
    /* the sum arrives as it was given: 2 is not 1 */
    static const char *const sums[] = { "ansb_enforce_own=0", "ansb_enforce_own=1", "ansb_enforce_own=2", "ansb_enforce_own=3", "ansb_enforce_own=2" /* with ansb_eval=0 */ };
    static const int want[] = { 0, 1, 2, 3, 0 };
    const char *real = bootargs;
    bootargs = "keepsyms=1", anx_enforce_own = own_default;
    anx_read_enforce_own();
    assert(anx_enforce_own == 3); /* a PC as the installer sets it up: on */
    for (int i = 0; i < 5; i++) {
        bootargs = sums[i], anx_enforce_own = 0, anx_eval_on = i != 4;
        anx_read_enforce_own();
        assert(anx_enforce_own == want[i]);
    }
    bootargs = real, anx_enforce_own = 0, anx_eval_on = 1;
    assert(!anx_sbx_start(0, 0) && reg == anx_ops && anx_eval_on && reg[158] == (const void *)anx_fork_check);
    test_exec_names();
    test_reinit();
    test_reinit_during_load();
    test_missing_files();
    test_user_limits();
    test_settings_place();
    test_binding();
    test_temp_files();
    test_fork();
    test_long_name();
    test_budget();
    test_bulk();
    test_own();
    test_map();
    test_sysctls();
    test_long_container();
    test_full_log();
    /* nothing is left but the last profile, the entries put by for forks and the shared buffers */
    while (anx_P.spare) { struct anx_proc *e = anx_P.spare; anx_P.spare = e->next; anx_mem_free(e, sizeof *e); }
    lck_mtx_lock(anx_Pl), anx_prof_drop(&anx_P, anx_last), lck_mtx_unlock(anx_Pl);
    if (nmem || anx_P.count) fprintf(stderr, "%d allocations, %d processes left\n", nmem, anx_P.count);
    assert(!nmem && !anx_P.count && !anx_users_total);
    puts("kext_test: ok");
    return 0;
}
