/* host test for sbeval.h (the profile parser and evaluator) and the profile part of procs.h. The profiles are built
 * here by hand in spec/14 §1's format (no compiler, no Apple bytes): allow, deny, default, literal / prefix / subpath
 * patterns in the compiler's RETRY form (appendix R.7 a), a variable, repeat-seek, regexes as AppleMatch v3 blobs
 * (appendix R, including R.6's worked example), vnode type, a name subject (call 2), wrong-context and failed-fetch
 * filters (F.0), profile flags, modifiers, the base chain, the platform profile, invalid nodes, refused headers,
 * and the subject path's simplify / data-volume steps (R.4). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int live;
static void *anx_mem_alloc(size_t n) { live++; return calloc(1, n); }
static void anx_mem_free(void *p, size_t n) { (void)n; live--; free(p); }
#include "../procs.h"
#include "../sbops.h"

/* ---- a tiny profile assembler ---- */
struct pb {
    uint16_t flags;
    uint8_t nodes[512][8];
    int nnodes;
    uint16_t ops[ANX_SB_OPS];
    uint16_t regex[8], vars[8], en[4], test[4];
    int nregex, nvars, nen, ntest;
    uint16_t base; /* data address of the base name, flags bit2 */
    uint8_t data[4096];
    int dlen;
    uint8_t opcount;
};
static void pb_init(struct pb *p, int default_node) {
    memset(p, 0, sizeof *p);
    p->opcount = ANX_SB_OPS;
    for (int i = 0; i < ANX_SB_OPS; i++) p->ops[i] = (uint16_t)default_node;
}
static uint16_t pb_obj(struct pb *p, const void *bytes, int n, int prefix) {
    int at = (p->dlen + 7) & ~7;
    uint8_t *d = p->data + at;
    if (prefix) d[0] = (uint8_t)n, d[1] = (uint8_t)(n >> 8), d += 2;
    memcpy(d, bytes, (size_t)n);
    p->dlen = at + n + (prefix ? 2 : 0);
    return (uint16_t)(at / 8);
}
static uint16_t pb_str(struct pb *p, const char *s) { return pb_obj(p, s, (int)strlen(s) + 1, 1); }
static void pb_ret(struct pb *p, int i, uint32_t flags, const uint8_t *mod4) {
    uint8_t *n = p->nodes[i];
    n[0] = 1, n[1] = (uint8_t)flags, n[2] = (uint8_t)(flags >> 8), n[3] = (uint8_t)(flags >> 16);
    if (mod4) memcpy(n + 4, mod4, 4);
    if (i >= p->nnodes) p->nnodes = i + 1;
}
static void pb_filter(struct pb *p, int i, int id, uint16_t arg, int match, int nomatch) {
    uint8_t *n = p->nodes[i];
    n[0] = 0, n[1] = (uint8_t)id, n[2] = (uint8_t)arg, n[3] = (uint8_t)(arg >> 8);
    n[4] = (uint8_t)match, n[5] = (uint8_t)(match >> 8), n[6] = (uint8_t)nomatch, n[7] = (uint8_t)(nomatch >> 8);
    if (i >= p->nnodes) p->nnodes = i + 1;
}
static uint8_t *pb_link(struct pb *p, uint32_t *len) {
    static uint8_t out[16384];
    memset(out, 0, sizeof out);
    out[0] = (uint8_t)p->flags, out[1] = (uint8_t)(p->flags >> 8);
    out[2] = (uint8_t)p->nnodes, out[3] = (uint8_t)(p->nnodes >> 8);
    out[4] = p->opcount, out[5] = (uint8_t)p->nvars, out[7] = (uint8_t)p->nen, out[8] = (uint8_t)p->ntest;
    out[0x0a] = (uint8_t)p->base, out[0x0b] = (uint8_t)(p->base >> 8);
    out[0x0c] = (uint8_t)p->nregex;
    uint32_t t = 16;
#define PUT16(v) (out[t] = (uint8_t)(v), out[t + 1] = (uint8_t)((v) >> 8), t += 2)
    for (int i = 0; i < p->nregex; i++) PUT16(p->regex[i]);
    for (int i = 0; i < p->nvars; i++) PUT16(p->vars[i]);
    for (int i = 0; i < p->nen; i++) PUT16(p->en[i]);
    for (int i = 0; i < p->ntest; i++) PUT16(p->test[i]);
    for (int i = 0; i < ANX_SB_OPS; i++) PUT16(p->ops[i]);
    t = (t + 7) & ~7u;
    memcpy(out + t, p->nodes, 8u * (unsigned)p->nnodes);
    t += 8u * (unsigned)p->nnodes;
    memcpy(out + t, p->data, (size_t)p->dlen);
    *len = t + (uint32_t)p->dlen;
    return out;
}

/* ---- a tiny AppleMatch v3 assembler: instructions with label targets, patched after ---- */
struct ra {
    uint8_t s[512];
    int n, nfix;
    int lab[32];
    struct { int at, lab; } fix[64];
    uint8_t lit[64];
    int nlit;
};
#define RA_BYTE(a, c) ((a)->s[(a)->n++] = 0x02, (a)->s[(a)->n++] = (uint8_t)(c))
#define RA_ANY(a) ((a)->s[(a)->n++] = 0x09)
#define RA_START(a) ((a)->s[(a)->n++] = 0x19)
#define RA_END(a) ((a)->s[(a)->n++] = 0x29)
#define RA_FIND(a) ((a)->s[(a)->n++] = 0x39)
#define RA_ACCEPT(a) ((a)->s[(a)->n++] = 0x15, (a)->s[(a)->n++] = 0x00)
#define RA_LABEL(a, l) ((a)->lab[l] = (a)->n)
static void ra_tgt(struct ra *a, int l) {
    a->fix[a->nfix].at = a->n, a->fix[a->nfix++].lab = l;
    a->n += 2;
}
static void ra_jump(struct ra *a, int l) { a->s[a->n++] = 0x0a, ra_tgt(a, l); }
static void ra_fork(struct ra *a, int l) { a->s[a->n++] = 0x2f, ra_tgt(a, l); } /* next AND l */
static void ra_bytes(struct ra *a, const char *t) { while (*t) RA_BYTE(a, *t++); }
static void ra_class(struct ra *a, int star, int k, const uint8_t *r) {
    a->s[a->n++] = (uint8_t)(k << 4 | (star ? 0xd : 0xb));
    for (int i = 0; i < 2 * k; i++) a->s[a->n++] = r[i];
}
static void ra_string(struct ra *a, const char *t) { /* STRING: length << 2, offset into the literal text */
    int l = (int)strlen(t);
    a->s[a->n++] = (uint8_t)(l << 2), a->s[a->n++] = (uint8_t)a->nlit, a->s[a->n++] = 0;
    memcpy(a->lit + a->nlit, t, (size_t)l), a->nlit += l;
}
static int ra_blob(struct ra *a, uint8_t *out) {
    for (int i = 0; i < a->nfix; i++) a->s[a->fix[i].at] = (uint8_t)a->lab[a->fix[i].lab], a->s[a->fix[i].at + 1] = (uint8_t)(a->lab[a->fix[i].lab] >> 8);
    out[0] = out[1] = out[2] = 0, out[3] = 3, out[4] = (uint8_t)a->n, out[5] = (uint8_t)(a->n >> 8);
    memcpy(out + 6, a->s, (size_t)a->n);
    memcpy(out + 6 + a->n, a->lit, (size_t)a->nlit);
    return 6 + a->n + a->nlit;
}
static uint32_t WS[8192];
static int rmatch(const uint8_t *blob, int bn, const char *s) {
    uint32_t st;
    assert(anx_re_valid(blob, (uint32_t)bn, &st));
    return anx_re_exec(blob, s, (uint32_t)strlen(s), WS, sizeof WS / 4, 0);
}
static uint16_t pb_regex(struct pb *p, const uint8_t *blob, int n) {
    p->regex[p->nregex++] = pb_obj(p, blob, n, 1);
    return (uint16_t)(p->nregex - 1);
}
/* R.6 example 1, regex #0 of the platform profile: \.(app|service)/(.+/)?icon\r(/|$), unanchored, N = 70 */
static int r6_icon(uint8_t *out) {
    static struct ra a;
    memset(&a, 0, sizeof a);
    ra_fork(&a, 9);           /* 0: the lead-in loop at 66 */
    RA_BYTE(&a, '.');         /* 3 */
    ra_fork(&a, 1);           /* 5: "service" at 49 */
    ra_bytes(&a, "app");      /* 8 */
    RA_LABEL(&a, 2);
    RA_BYTE(&a, '/');         /* 14 */
    ra_fork(&a, 3);           /* 16: (.+/)? skipped */
    RA_LABEL(&a, 4);
    RA_ANY(&a);               /* 19 */
    ra_fork(&a, 5);           /* 20 */
    ra_jump(&a, 4);           /* 23 */
    RA_LABEL(&a, 5);
    RA_BYTE(&a, '/');         /* 26 */
    RA_LABEL(&a, 3);
    ra_bytes(&a, "icon\r");   /* 28 */
    ra_fork(&a, 6);           /* 38 */
    RA_BYTE(&a, '/');         /* 41 */
    RA_LABEL(&a, 7);
    RA_ACCEPT(&a);            /* 43 */
    RA_LABEL(&a, 6);
    RA_END(&a);               /* 45 */
    ra_jump(&a, 7);           /* 46 */
    RA_LABEL(&a, 1);
    ra_bytes(&a, "service");  /* 49 */
    ra_jump(&a, 2);           /* 63 */
    RA_LABEL(&a, 9);
    RA_ANY(&a);               /* 66 */
    ra_jump(&a, 0);           /* 67 */
    a.lab[0] = 0;
    int n = ra_blob(&a, out);
    assert(a.n == 70 && a.lab[1] == 49 && a.lab[9] == 66 && a.lab[6] == 45);
    return n;
}

static struct anx_sbp P;
static struct anx_sbr R;
static int ask(const struct anx_sbp *plat, const struct anx_sbp *own, int op, const char *path, int vt,
               int (*fl)(void *, const struct anx_sbp *, int, int, uint16_t, uint32_t *)) {
    struct anx_sbq q = { 0 };
    q.op = op;
    q.path = path;
    q.plen = path ? (uint32_t)strlen(path) : 0;
    q.vtype = vt;
    q.filter = fl;
    q.re_ws = WS, q.re_wsn = sizeof WS / 4;
    return anx_sb_check(plat, own, &q, &R);
}
static int parse(struct pb *b, struct anx_sbp *p, const char **why) {
    uint32_t len;
    uint8_t *blob = pb_link(b, &len);
    static uint8_t keep[4][16384];
    static int k;
    uint8_t *mine = keep[k++ & 3];
    memcpy(mine, blob, len);
    struct anx_sbp_why w = { 0, 0 };
    int e = anx_sbp_parse(p, mine, len, &w);
    if (why) *why = w.msg;
    return e;
}

static int fail_enoent(void *cx, const struct anx_sbp *p, int id, int rx, uint16_t arg, uint32_t *u) { return ANX_FERR(2); }
static int answer_no(void *cx, const struct anx_sbp *p, int id, int rx, uint16_t arg, uint32_t *u) { return 0; }

enum { N_ALLOW = 100, N_DENY = 101, N_DENY13 = 102, N_DELEGATE = 103 };

/* names compared whatever their case */
static void fold_test(void) {
    static const struct { int id; const char *want; } c[] = { { 0x1c, "com.apple.hitoolbox" }, { 0x19, "com.apple.hitoolbox" }, { 0x2d, "com.apple.hitoolbox" }, { 6, "com.apple.HIToolbox" }, { 0x1b, "com.apple.HIToolbox" }, { 0x23, "com.apple.HIToolbox" } };
    for (unsigned k = 0; k < sizeof c / sizeof c[0]; k++) {
        char s[] = "com.apple.HIToolbox";
        anx_sb_fold_name(c[k].id, s);
        assert(!strcmp(s, c[k].want));
    }
}

int main(void) {
    fold_test();
    static struct pb b;
    const char *why;
    /* ---- profile A ---- */
    pb_init(&b, N_DENY);
    /* compiler forms (R.7 a): literal = seq, RETRY, END, RETRY, ACCEPT; prefix = seq, RETRY, ACCEPT;
     * subpath = seq, RETRY, seq "/", jump +2, ACCEPT, END, RETRY, ACCEPT */
    uint8_t lit[] = { 0x49, '/', 'e', 't', 'c', '/', 'h', 'o', 's', 't', 's', 0x0f, 0x00, 0x0f, 0x0a };
    const char *sp = "/Users/a/Container";
    uint8_t sub[32] = { 0x51 };
    memcpy(sub + 1, sp, 18);
    sub[19] = 0x0f, sub[20] = 0x40, sub[21] = '/', sub[22] = 0x80 /* +2 from here when '/' failed */, sub[23] = 0x0a;
    sub[24] = 0x00, sub[25] = 0x0f, sub[26] = 0x0a;
    uint8_t pre[] = { 0x44, '/', 't', 'm', 'p', '/', 0x0f, 0x0a };
    static uint8_t icon[128];
    uint16_t re = pb_regex(&b, icon, r6_icon(icon));
    b.ops[ANX_OP_FILE_READ_DATA] = 0;
    pb_filter(&b, 0, ANX_F_PATH, pb_obj(&b, lit, sizeof lit, 1), N_ALLOW, 1);
    pb_filter(&b, 1, ANX_F_PATH, pb_obj(&b, sub, 27, 1), N_ALLOW, 2);
    pb_filter(&b, 2, ANX_F_VNODE_TYPE, 2 /* DIRECTORY */, N_ALLOW, N_DENY);
    b.ops[ANX_OP_FILE_WRITE_CREATE] = 3;
    pb_filter(&b, 3, ANX_F_PATH, pb_obj(&b, pre, sizeof pre, 1), N_ALLOW, 4);
    pb_filter(&b, 4, ANX_F_PATH | 0x80, re, N_ALLOW, N_DENY13);
    /* mach-lookup (call 2): global-name literal */
    uint8_t gn[] = { 0x4b, 'c', 'o', 'm', '.', 'e', 'x', '.', 'a', 'g', 'e', 'n', 't', 0x0f, 0x00, 0x0f, 0x0a };
    b.ops[ANX_OP_MACH_LOOKUP] = 5;
    pb_filter(&b, 5, 0x06, pb_obj(&b, gn, sizeof gn, 1), N_ALLOW, N_DENY);
    /* an unknown filter (process-path) on the way to allow: no match, and said so */
    b.ops[ANX_OP_PROCESS_EXEC] = 6;
    pb_filter(&b, 6, 0x27, pb_obj(&b, pre, sizeof pre, 1), N_ALLOW, N_DENY);
    pb_ret(&b, N_ALLOW, 0, 0);
    pb_ret(&b, N_DENY, 5, 0);
    pb_ret(&b, N_DENY13, 5 | ANX_A_INLINE_MOD, (const uint8_t[]){ 2, 0, 13, 0 });
    assert(!parse(&b, &P, &why));
    assert(P.nodes == 103 && P.nregex == 1);

    /* allow / deny / default */
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/etc/hosts", 1, 0) == 0 && R.node == N_ALLOW && R.which == 1);
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/etc/hostsx", 1, 0) == 1 && R.node == N_DENY && (R.flags & ANX_A_REPORT));
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/etc/host", 1, 0) == 1);
    assert(ask(0, &P, ANX_OP_DEFAULT, 0, 0, 0) == 1 && R.node == N_DENY);
    assert(ask(0, &P, 150, "/etc/hosts", 1, 0) == 1); /* an operation with no rule: the default's node */
    /* subpath: the path itself and below it, not a sibling with the same prefix */
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/Users/a/Container", 1, 0) == 0);
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/Users/a/Container/Data/x.txt", 1, 0) == 0);
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/Users/a/Containerx", 1, 0) == 1);
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/Users/a/Contain", 1, 0) == 1);
    /* vnode type: any directory, not knowing the type is no match */
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/var", 2, 0) == 0);
    assert(ask(0, &P, ANX_OP_FILE_READ_DATA, "/var", 0, 0) == 1);
    /* prefix, then a regex with an errno modifier on the deny */
    assert(ask(0, &P, ANX_OP_FILE_WRITE_CREATE, "/tmp/x", 1, 0) == 0);
    assert(ask(0, &P, ANX_OP_FILE_WRITE_CREATE, "/x/foo.app/icon\r", 1, 0) == 0 && !R.unsure);
    assert(ask(0, &P, ANX_OP_FILE_WRITE_CREATE, "/x/foo.app/Icon\r", 1, 0) == 13 && R.node == N_DENY13);
    assert(ask(0, &P, ANX_OP_FILE_WRITE_CREATE, "/tmp/y", 1, 0) == 0 && !R.unsure);
    /* a file filter asked without a file: false, not an error (F.0) */
    assert(ask(0, &P, ANX_OP_FILE_WRITE_CREATE, 0, 0, 0) == 13 && !R.unsure);
    assert(ask(0, &P, ANX_OP_PROCESS_EXEC, "/tmp/x", 1, 0) == 1 && (R.unsure & ANX_UNSURE_FILTER) && R.unknown_filter == 0x27);
    /* name subject (call 2's mach-lookup) */
    {
        struct anx_sbq q = { 0 };
        q.op = ANX_OP_MACH_LOOKUP;
        q.name = "com.ex.agent", q.nlen = 12, q.name_id = 6;
        assert(anx_sb_check(0, &P, &q, &R) == 0);
        q.name = "com.ex.agent2", q.nlen = 13;
        assert(anx_sb_check(0, &P, &q, &R) == 1);
        q.name = "com.ex.agent", q.nlen = 12, q.name_id = 7; /* local-name: a different filter */
        assert(anx_sb_check(0, &P, &q, &R) == 1);
        q.name_id = 0x32; /* an XPC service's name is a global name too, but a global name is no XPC service's */
        assert(anx_sb_check(0, &P, &q, &R) == 0);
        assert(anx_sb_names(0x32, 0x32) && !anx_sb_names(6, 0x32) && !anx_sb_names(7, 0x32) && !anx_sb_names(0x32, 7));
    }
    /* not sandboxed: allow without a walk */
    assert(ask(0, 0, ANX_OP_FILE_READ_DATA, "/etc/hostsx", 1, 0) == 0 && R.node == -1);

    /* ---- the platform profile comes first; its authority skips the process's profile; masks ---- */
    struct anx_sbp plat, own;
    {
        static struct pb pl;
        pb_init(&pl, 0);
        pb_ret(&pl, 0, 0, 0);
        pl.ops[ANX_OP_FILE_READ_DATA] = 1;
        pb_ret(&pl, 1, 5, 0);
        pl.ops[ANX_OP_FILE_WRITE_DATA] = 2;
        pb_ret(&pl, 2, ANX_A_AUTHORITY, 0);
        assert(!parse(&pl, &plat, 0));
        plat.platform = 1;
        assert(ask(&plat, &P, ANX_OP_FILE_READ_DATA, "/etc/hosts", 1, 0) == 1 && R.which == 0);
        assert(ask(&plat, &P, ANX_OP_FILE_WRITE_DATA, "/x", 1, 0) == 0 && R.which == 0);
        assert(ask(&plat, &P, ANX_OP_FILE_WRITE_CREATE, "/tmp/x", 1, 0) == 0 && R.which == 1);
        /* the same authority in a process's profile is masked away (0xfff7ad) */
        struct anx_sbp user = plat;
        user.platform = 0;
        assert(ask(0, &user, ANX_OP_FILE_WRITE_DATA, "/x", 1, 0) == 0 && !(R.flags & ANX_A_AUTHORITY));
        assert(ask(0, &plat, ANX_OP_FILE_WRITE_DATA, "/x", 1, 0) == 0 && (R.flags & ANX_A_AUTHORITY));
    }

    /* ---- base chain: delegate goes to the base; without one it is a deny, said so ---- */
    {
        static struct pb ob, bb;
        pb_init(&ob, 1);
        ob.flags = 4;
        ob.base = pb_str(&ob, "no-network");
        ob.ops[ANX_OP_FILE_READ_DATA] = 0;
        pb_ret(&ob, 0, ANX_A_DELEGATE, 0);
        pb_ret(&ob, 1, 5, 0);
        assert(!parse(&ob, &own, 0));
        assert(!strcmp(anx_sbp_base_name(&own), "no-network"));
        assert(ask(0, &own, ANX_OP_FILE_READ_DATA, "/a", 1, 0) == 1 && (R.unsure & ANX_UNSURE_BASE));
        pb_init(&bb, 0);
        pb_ret(&bb, 0, 0, 0);
        static struct anx_sbp base;
        assert(!parse(&bb, &base, 0));
        own.base = &base;
        assert(ask(0, &own, ANX_OP_FILE_READ_DATA, "/a", 1, 0) == 0 && R.which == 2 && !R.unsure);
        assert(ask(0, &own, ANX_OP_DEFAULT, "/a", 1, 0) == 1 && R.which == 1); /* own's deny is not delegated */
    }

    /* ---- patterns: a variable, a long literal (0x04), repeat-seek + retry, a long jump ---- */
    {
        static struct pb vb;
        static struct anx_sbp v;
        pb_init(&vb, 4);
        vb.vars[vb.nvars++] = pb_str(&vb, "ANY_PATH_COMPONENT");
        uint8_t var[] = { 0x46, '/', 'U', 's', 'e', 'r', 's', '/', 0x0f, 0x10, 0x0f, 0x47, '/', 'L', 'i', 'b', 'r', 'a', 'r', 'y', 0x0f, 0x00, 0x0f, 0x0a };
        /* "/a/" then repeat-seek '.', leaving the cursor after it, then "txt" + end: retries at every later '.' */
        uint8_t seek[] = { 0x42, '/', 'a', '/', 0x0f, 0x03, '.', 0x0f, 0x42, 't', 'x', 't', 0x0f, 0x00, 0x0f, 0x0a };
        uint8_t longlit[2 + 70 + 2];
        char lp[71];
        for (int i = 0; i < 70; i++) lp[i] = (char)('a' + i % 26);
        lp[0] = '/', lp[70] = 0;
        longlit[0] = 0x04, longlit[1] = 70 - 0x41;
        memcpy(longlit + 2, lp, 70);
        longlit[72] = 0x0f, longlit[73] = 0x0a; /* a prefix */
        /* end test; on failure a long jump (0x08) over 200 filler bytes to a '/' test */
        static uint8_t lj[300];
        int k = 0;
        lj[k++] = 0x41, lj[k++] = '/', lj[k++] = 'q', lj[k++] = 0x0f, lj[k++] = 0x00;
        int jat = k;
        lj[k++] = 0x08, lj[k++] = 0, lj[k++] = 0;
        lj[k++] = 0x0a;
        for (int i = 0; i < 200; i++) lj[k++] = 0x07; /* never reached */
        int target = k;
        lj[k++] = 0x40, lj[k++] = '/', lj[k++] = 0x0f, lj[k++] = 0x0a;
        lj[jat + 1] = (uint8_t)(target - jat - 0x84), lj[jat + 2] = 0;
        vb.ops[ANX_OP_FILE_READ_DATA] = 0;
        pb_filter(&vb, 0, ANX_F_PATH, pb_obj(&vb, var, sizeof var, 1), 5, 4);
        vb.ops[ANX_OP_FILE_WRITE_DATA] = 1;
        pb_filter(&vb, 1, ANX_F_PATH, pb_obj(&vb, seek, sizeof seek, 1), 5, 2);
        pb_filter(&vb, 2, ANX_F_PATH, pb_obj(&vb, longlit, sizeof longlit, 1), 5, 3);
        pb_filter(&vb, 3, ANX_F_PATH, pb_obj(&vb, lj, k, 1), 5, 4);
        pb_ret(&vb, 4, 5, 0);
        pb_ret(&vb, 5, 0, 0);
        assert(!parse(&vb, &v, 0));
        assert(ask(0, &v, ANX_OP_FILE_READ_DATA, "/Users/bob/Library", 1, 0) == 0);
        assert(ask(0, &v, ANX_OP_FILE_READ_DATA, "/Users//Library", 1, 0) == 1);
        assert(ask(0, &v, ANX_OP_FILE_READ_DATA, "/Users/bob/x/Library", 1, 0) == 1);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/a/b.c.txt", 1, 0) == 0);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/a/b.txt", 1, 0) == 0); /* the seek leaves the cursor after '.' */
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/a/b.c", 1, 0) == 1);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, lp, 1, 0) == 0);
        lp[69] = '#';
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, lp, 1, 0) == 1);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/a/b.c.txtx", 1, 0) == 1);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/q", 1, 0) == 0);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/q/r", 1, 0) == 0);
        assert(ask(0, &v, ANX_OP_FILE_WRITE_DATA, "/qr", 1, 0) == 1);
    }

    /* ---- modifiers: errno out of the accepted set is EPERM; the array form; an invalid node denies ---- */
    {
        static struct pb mb;
        static struct anx_sbp m;
        pb_init(&mb, 0);
        pb_ret(&mb, 0, 5 | ANX_A_INLINE_MOD, (const uint8_t[]){ 2, 0, 99, 0 });
        mb.ops[ANX_OP_FILE_READ_DATA] = 1;
        uint8_t arr[8] = { 3, 0, 0, 0, 2, 0, 2, 0 }; /* report, errno 2 */
        uint16_t a = pb_obj(&mb, arr, 8, 0);
        pb_ret(&mb, 1, 5, (const uint8_t[]){ 2, 0, (uint8_t)a, (uint8_t)(a >> 8) });
        mb.ops[ANX_OP_FILE_WRITE_DATA] = 2;
        mb.nodes[2][0] = 7; /* bad opcode */
        mb.nnodes = 3;
        mb.ops[ANX_OP_FILE_WRITE_CREATE] = 3;
        pb_ret(&mb, 3, 0x4 /* allow with report */, 0);
        assert(!parse(&mb, &m, 0));
        assert(ask(0, &m, ANX_OP_DEFAULT, 0, 0, 0) == 1);
        assert(ask(0, &m, ANX_OP_FILE_READ_DATA, "/a", 1, 0) == 2);
        assert(ask(0, &m, ANX_OP_FILE_WRITE_DATA, "/a", 1, 0) == 1 && (R.unsure & ANX_UNSURE_INVALID));
        assert(ask(0, &m, ANX_OP_FILE_WRITE_CREATE, "/a", 1, 0) == 0);
    }

    /* ---- refused at load ---- */
    {
        static struct pb x;
        static struct anx_sbp y;
        uint32_t len;
        pb_init(&x, 0);
        pb_ret(&x, 0, 0, 0);
        x.opcount = 0xcb;
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "operation count mismatch"));
        x.opcount = ANX_SB_OPS;
        x.flags = 0x8000;
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "wrong flags"));
        x.flags = 0;
        uint8_t *blob = pb_link(&x, &len);
        struct anx_sbp_why w;
        assert(anx_sbp_parse(&y, blob, 10, &w) == ANX_SB_EINVAL && !strcmp(w.msg, "truncated"));
        assert(anx_sbp_parse(&y, blob, len - 1, &w) == ANX_SB_EINVAL && !strcmp(w.msg, "truncated"));
        assert(!parse(&x, &y, 0));
        pb_filter(&x, 1, ANX_F_PATH, 0, 0, 2); /* back to node 0 */
        pb_ret(&x, 2, 0, 0);
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "backward reference"));
        pb_filter(&x, 1, ANX_F_PATH, 0, 9, 2); /* past the last node */
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "out-of-range address"));
        pb_filter(&x, 1, 0x17 /* extension: a string */, pb_obj(&x, "abc", 3, 1) /* no NUL */, 2, 2);
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "bad string"));
        pb_filter(&x, 1, ANX_F_PATH, 0x7000, 2, 2); /* a pattern far past the end */
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "bad address (pattern)"));
        pb_filter(&x, 1, ANX_F_PATH | 0x80, 0, 2, 2); /* regex index 0 of none */
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "invalid regex index"));
        pb_filter(&x, 1, ANX_F_PATH, pb_obj(&x, (const uint8_t[]){ 0x0a }, 1, 1), 2, 2);
        x.ops[5] = 7;
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "out-of-range address (operation)"));
        x.ops[5] = 0;
        x.regex[x.nregex++] = pb_obj(&x, (const uint8_t[]){ 0, 0, 0, 2, 1, 0, 0x15, 0 }, 8, 1); /* wrong version */
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "invalid regex"));
        x.regex[0] = pb_obj(&x, (const uint8_t[]){ 0, 0, 0, 3, 2, 0, 0x15, 0 }, 8, 1); /* ACCEPT 1: fine */
        assert(!parse(&x, &y, 0) && y.re_ws);
        x.regex[0] = 0x7000; /* past the end */
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "invalid regex"));
        x.nregex = 0;
        x.flags = 4;
        x.base = 0x7000;
        assert(parse(&x, &y, &why) == ANX_SB_EINVAL && !strcmp(why, "bad string (base profile name)"));
        x.flags = 0;
        assert(!parse(&x, &y, 0));
    }
    /* ---- regexes (appendix R): blob checks, R.6 example 1, parallel branches, start-only anchor, wrapping class,
     * possessive class-star, STRING, SWITCH, FIND, accept value, workspace ---- */
    {
        static uint8_t bl[600];
        int n = r6_icon(bl);
        assert(rmatch(bl, n, "/x/foo.app/icon\r") == 1);
        assert(rmatch(bl, n, "/x/foo.app/a/b/icon\r") == 1);
        assert(rmatch(bl, n, "x.service/icon\r") == 1);
        assert(rmatch(bl, n, "/foo.app/icon\r/") == 1);
        assert(rmatch(bl, n, "/x/foo.app/Icon\r") == 0);
        assert(rmatch(bl, n, "/foo.app/icon\rzz") == 0);
        assert(rmatch(bl, n, "/foo.ap/icon\r") == 0);
        assert(anx_re_exec(bl, "/x/foo.app/icon\r", 16, WS, 10, 0) == ANX_RE_NOMEM);
        static struct ra a;
        /* anchored at the start, not at the end: "ab" matches "abc", not "xab" */
        memset(&a, 0, sizeof a);
        ra_bytes(&a, "ab"), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "abc") == 1 && rmatch(bl, n, "ab") == 1 && rmatch(bl, n, "xab") == 0 && rmatch(bl, n, "a") == 0);
        /* "^" start assertion; "$" end */
        memset(&a, 0, sizeof a);
        RA_START(&a), RA_BYTE(&a, 'a'), RA_END(&a), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "a") == 1 && rmatch(bl, n, "ab") == 0);
        /* both FORK orders give the same answer (breadth-first, all branches): (a|ab)c on "abc" */
        for (int order = 0; order < 2; order++) {
            memset(&a, 0, sizeof a);
            ra_fork(&a, 1);
            if (order) ra_bytes(&a, "ab"); else RA_BYTE(&a, 'a');
            ra_jump(&a, 2);
            RA_LABEL(&a, 1);
            if (order) RA_BYTE(&a, 'a'); else ra_bytes(&a, "ab");
            RA_LABEL(&a, 2);
            RA_BYTE(&a, 'c'), RA_END(&a), RA_ACCEPT(&a);
            n = ra_blob(&a, bl);
            assert(rmatch(bl, n, "abc") == 1 && rmatch(bl, n, "ac") == 1 && rmatch(bl, n, "abd") == 0);
        }
        /* [^/] is one wrapping range 0x30..0x2e: everything but '/' (R.6 example 2) */
        memset(&a, 0, sizeof a);
        ra_class(&a, 0, 1, (const uint8_t[]){ 0x30, 0x2e }), RA_END(&a), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "a") == 1 && rmatch(bl, n, "\x01") == 1 && rmatch(bl, n, "\xff") == 1 && rmatch(bl, n, "/") == 0);
        /* class-star is possessive: [a-z]* then 'a' never matches "aa" (no bytes given back) */
        memset(&a, 0, sizeof a);
        ra_class(&a, 1, 1, (const uint8_t[]){ 'a', 'z' }), RA_BYTE(&a, '.'), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "abc.") == 1 && rmatch(bl, n, ".") == 1 && rmatch(bl, n, "ab") == 0);
        memset(&a, 0, sizeof a);
        ra_class(&a, 1, 1, (const uint8_t[]){ 'a', 'z' }), RA_BYTE(&a, 'a'), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "aa") == 0);
        /* STRING from the literal text area, then FIND (scan) before a BYTE */
        memset(&a, 0, sizeof a);
        ra_string(&a, "/usr"), RA_FIND(&a), RA_BYTE(&a, 'x'), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "/usr/lib/x") == 1 && rmatch(bl, n, "/usrx") == 1 && rmatch(bl, n, "/usr/lib") == 0 && rmatch(bl, n, "/us") == 0);
        /* FIND before anything other than BYTE/STRING/SWITCH/CLASS fails the whole match */
        memset(&a, 0, sizeof a);
        RA_FIND(&a), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "x") == 0);
        /* SWITCH: 'a' -> L1 ("1"), 'b' -> L2 ("2") */
        memset(&a, 0, sizeof a);
        a.s[a.n++] = 0x23;
        ra_tgt(&a, 1), a.s[a.n++] = 'a';
        ra_tgt(&a, 2), a.s[a.n++] = 'b';
        RA_LABEL(&a, 1), RA_BYTE(&a, '1'), RA_ACCEPT(&a);
        RA_LABEL(&a, 2), RA_BYTE(&a, '2'), RA_ACCEPT(&a);
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "a1") == 1 && rmatch(bl, n, "b2") == 1 && rmatch(bl, n, "a2") == 0 && rmatch(bl, n, "c1") == 0);
        /* an epsilon loop does not hang, it never matches */
        memset(&a, 0, sizeof a);
        ra_jump(&a, 0), a.lab[0] = 0;
        n = ra_blob(&a, bl);
        assert(rmatch(bl, n, "abc") == 0);
        /* ACCEPT value 0 is no match (the kernel tests the value) */
        const uint8_t z[] = { 0, 0, 0, 3, 2, 0, 0x05, 0x00 };
        assert(rmatch(z, sizeof z, "a") == 0);
        /* unpack checks (R.2): lengths to exactly N, targets on instruction starts, strings inside the text, the
         * last instruction one of ACCEPT / JUMP / SWITCH / FAIL, rejected kinds 1 and 0xE */
        uint32_t st;
        const uint8_t bad_len[] = { 0, 0, 0, 3, 3, 0, 0x02, 'a', 0x15 };
        const uint8_t bad_tgt[] = { 0, 0, 0, 3, 5, 0, 0x0a, 1, 0, 0x15, 0 };
        const uint8_t bad_last[] = { 0, 0, 0, 3, 2, 0, 0x02, 'a' };
        const uint8_t bad_str[] = { 0, 0, 0, 3, 5, 0, 0x08, 0, 0, 0x15, 0, 'x' };
        const uint8_t ok_str[] = { 0, 0, 0, 3, 5, 0, 0x08, 0, 0, 0x15, 0, 'x', 'y' };
        const uint8_t bad_kind[] = { 0, 0, 0, 3, 3, 0, 0x0e, 0x15, 0 };
        const uint8_t fail_last[] = { 0, 0, 0, 3, 1, 0, 0x49 };
        assert(!anx_re_valid(bad_len, sizeof bad_len, &st) && !anx_re_valid(bad_tgt, sizeof bad_tgt, &st));
        assert(!anx_re_valid(bad_last, sizeof bad_last, &st) && !anx_re_valid(bad_str, sizeof bad_str, &st));
        assert(anx_re_valid(ok_str, sizeof ok_str, &st) && st == 4 && !anx_re_valid(bad_kind, sizeof bad_kind, &st));
        assert(anx_re_valid(fail_last, sizeof fail_last, &st));
        assert(rmatch(ok_str, sizeof ok_str, "xy") == 1 && rmatch(ok_str, sizeof ok_str, "xz") == 0);
    }

    /* ---- F.0: a failed fetch denies with its errno (neither branch); wrong context is false; profile flags ---- */
    {
        static struct pb fb;
        static struct anx_sbp fp;
        pb_init(&fb, 9);
        fb.test[fb.ntest++] = pb_str(&fb, "flag-off");
        fb.test[fb.ntest++] = pb_str(&fb, "flag-on");
        fb.en[fb.nen++] = pb_str(&fb, "flag-on");
        fb.ops[ANX_OP_FILE_READ_DATA] = 0;
        pb_filter(&fb, 0, 0x39 /* file-attribute */, 20, 8, 8); /* both branches allow */
        fb.ops[ANX_OP_FILE_WRITE_DATA] = 1;
        pb_filter(&fb, 1, 0x08 /* local: a socket filter */, 0, 9, 2);
        pb_filter(&fb, 2, 0x1c /* preference-domain: a name filter */, pb_str(&fb, "x"), 9, 3);
        pb_filter(&fb, 3, 0x5d, 0 /* flag-off */, 9, 4);
        pb_filter(&fb, 4, 0x5d, 1 /* flag-on */, 8, 9);
        pb_ret(&fb, 8, 0, 0);
        pb_ret(&fb, 9, 5, 0);
        assert(!parse(&fb, &fp, &why));
        assert(ask(0, &fp, ANX_OP_FILE_READ_DATA, "/a", 1, fail_enoent) == 2 && (R.flags & ANX_A_DENY) && R.node == 0 &&
               R.ferr_filter == 0x39);
        assert(ask(0, &fp, ANX_OP_FILE_READ_DATA, "/a", 1, answer_no) == 0 && R.node == 8);
        assert(ask(0, &fp, ANX_OP_FILE_WRITE_DATA, "/a", 1, 0) == 0 && R.node == 8 && !R.unsure);
    }

    /* ---- the subject path (R.4): simplify string paths, drop a leading /System/Volumes/Data ---- */
    {
        char o[64];
        int dd = 0;
        assert(anx_path_simplify("/a//b/./c/", 10, o, sizeof o, &dd) == 6 && !strcmp(o, "/a/b/c") && !dd);
        assert(anx_path_simplify("/a/x/../b", 9, o, sizeof o, &dd) == 4 && !strcmp(o, "/a/b") && dd);
        assert(anx_path_simplify("/..", 3, o, sizeof o, 0) == 1 && !strcmp(o, "/"));
        assert(anx_path_simplify("///", 3, o, sizeof o, 0) == 1 && !strcmp(o, "/"));
        assert(anx_path_simplify("a/b", 3, o, sizeof o, 0) == -45);
        strcpy(o, "/System/Volumes/Data/Users/a");
        assert(anx_path_strip_data(o, 28) == 8 && !strcmp(o, "/Users/a"));
        strcpy(o, "/system/volumes/DATA");
        assert(anx_path_strip_data(o, 20) == 1 && !strcmp(o, "/"));
        strcpy(o, "/System/Volumes/Database");
        assert(anx_path_strip_data(o, 24) == 24);
    }
    /* ---- procs.h: one profile per process, same again = 0, another = EPERM when enforcing, kept over fork ---- */
    {
        static struct anx_procs t;
        uint32_t len;
        int what;
        static struct pb x;
        pb_init(&x, 0);
        pb_ret(&x, 0, 0, 0);
        uint8_t *blob = pb_link(&x, &len);
        struct anx_prof *f = anx_mem_alloc(sizeof *f + len), *g;
        memcpy(f->blob, blob, len);
        f->len = len, f->refs = 1;
        assert(!anx_prof_pay(501, len, &f->acct) && f->acct >= 0 && anx_users_total == sizeof *f + len);
        anx_prof_name(f);
        struct anx_sbp_why w;
        assert(!anx_sbp_parse(&f->sbp, f->blob, len, &w));
        anx_prof_insert(&t, f);
        assert(anx_prof_find(&t, f) == f && f->refs == 2);
        /* the same length and log hash (easy to make) is not the same profile */
        g = anx_mem_alloc(sizeof *g + len);
        memcpy(g, f, sizeof *g + len);
        g->blob[len - 1] ^= 1, anx_prof_name(g), g->hash = f->hash;
        assert(!anx_prof_find(&t, g));
        anx_mem_free(g, sizeof *g + len);
        anx_prof_drop(&t, f);
        assert(!anx_proc_apply(&t, 10, 5, f, 1, 0, &what) && what == ANX_APPLY_NEW && f->refs == 2 && t.with_prof == 1);
        assert(!anx_proc_apply(&t, 10, 5, f, 1, 0, &what) && what == ANX_APPLY_SAME && f->refs == 2);
        g = anx_mem_alloc(sizeof *g + len);
        memcpy(g, f, sizeof *g + len);
        g->refs = 1;
        assert(!anx_prof_pay(0, len, &g->acct) && g->acct == -1); /* root's: not counted */
        anx_prof_insert(&t, g);
        assert(anx_proc_apply(&t, 10, 5, g, 1, 0, &what) == 1 && what == ANX_APPLY_REINIT);
        assert(!anx_proc_apply(&t, 10, 5, g, 0, 0, &what) && what == ANX_APPLY_REINIT && anx_proc_get(&t, 10)->prof == f);
        anx_prof_drop(&t, g);
        assert(!anx_proc_fork(&t, 10, 11, 6) && anx_proc_get(&t, 11)->prof == f && f->refs == 3 && t.with_prof == 2);
        assert(anx_proc_get(&t, 11)->sbx);
        anx_proc_del(&t, 10);
        anx_proc_del(&t, 11);
        assert(f->refs == 1 && !t.with_prof);
        anx_prof_drop(&t, f);
        assert(!t.profs && live == 0 && !anx_users_total && !anx_accts[0].refs);
        /* a container-only entry (call 66 before call 0) is not a sandbox yet */
        struct anx_proc *e = anx_proc_add(&t, 20, 9);
        assert(e && !e->sbx && (e->ctr = anx_ctr_new("/c", 2)));
        assert(!anx_proc_apply(&t, 20, 9, 0, 1, 0, &what) && what == ANX_APPLY_NEW && e->sbx);
        anx_proc_del(&t, 20);
        assert(live == 0);
    }
    /* ---- the target filter (0x0e) for a process asking about itself (spec/17 §5, siriactionsd's profile):
     * (allow mach-task-name (target self)), (allow process-info-pidinfo (target self)), (deny default) ---- */
    {
        int tn = -1, pi = -1;
        for (int i = 0; i < ANX_SB_OPS; i++) {
            if (!strcmp(anx_sb_op_names[i], "mach-task-name")) tn = i;
            if (!strcmp(anx_sb_op_names[i], "process-info-pidinfo")) pi = i;
        }
        assert(tn >= 0 && pi >= 0);
        static struct pb tb;
        static struct anx_sbp T;
        pb_init(&tb, N_DENY);
        pb_ret(&tb, N_ALLOW, 0, 0);
        pb_ret(&tb, N_DENY, ANX_A_DENY, 0);
        tb.ops[tn] = 0, tb.ops[pi] = 1;
        pb_filter(&tb, 0, ANX_F_TARGET, 1 /* self */, N_ALLOW, N_DENY);
        pb_filter(&tb, 1, ANX_F_TARGET, 3 /* others */, N_DENY, 2);
        pb_filter(&tb, 2, ANX_F_TARGET, 1 /* self */, N_ALLOW, N_DENY);
        assert(!parse(&tb, &T, &why));
        struct anx_sbq q = { 0 };
        q.op = tn;
        /* no target in the question: as before, the filter is false, so denied */
        assert(anx_sb_check(0, &T, &q, &R) == 1);
        /* the process asks about itself */
        q.target_rel = ANX_TGT_SELF(0);
        assert(anx_sb_check(0, &T, &q, &R) == 0 && R.node == N_ALLOW);
        q.op = pi;
        assert(anx_sb_check(0, &T, &q, &R) == 0 && R.node == N_ALLOW);
        /* another process (others) is denied by the others branch */
        q.target_rel = 1u << 3;
        assert(anx_sb_check(0, &T, &q, &R) == 1);
        q.op = tn;
        assert(anx_sb_check(0, &T, &q, &R) == 1);
        /* initproc only for launchd; same-sandbox and pgrp for itself */
        assert(ANX_TGT_SELF(1) & (1u << 6) && !(ANX_TGT_SELF(0) & (1u << 6)) && (ANX_TGT_SELF(0) & (1u << 5)) && (ANX_TGT_SELF(0) & (1u << 2)));
        assert(!(ANX_TGT_SELF(0) & (1u << 3)) && !(ANX_TGT_SELF(0) & (1u << 4)));
    }
    /* spec/19 §3: the user-intent flag and its entitlement don't widen what an issuer may issue. Its profile allows
     * file-issue-extension for /tmp/... only: what it can't issue without the flag it can't issue with it either */
    {
        static struct pb ib;
        static struct anx_sbp I;
        uint8_t tmp[] = { 0x44, '/', 't', 'm', 'p', '/', 0x0f, 0x0a };
        const uint64_t bind = ANX_XI_RW | ANX_XI_PID | ANX_XI_PIDVER;
        const char *path[] = { "/tmp/mine", "/users/ada/documents/two.txt" };
        pb_init(&ib, 2);
        ib.ops[18] = 0;
        pb_filter(&ib, 0, ANX_F_PATH, pb_obj(&ib, tmp, sizeof tmp, 1), 1, 2);
        pb_ret(&ib, 1, 0, 0);
        pb_ret(&ib, 2, 1, 0);
        assert(!parse(&ib, &I, 0));
        for (int intent = 0; intent < 2; intent++)
            for (int holds = 0; holds < 2; holds++)
                for (int k = 0; k < 2; k++) {
                    struct anx_xreq r = anx_ext_issue_request(ANX_EXT_FILE, bind | (intent ? ANX_XI_INTENT : 0), 1674, 4169, holds, 0);
                    struct anx_sbq q = { 0 };
                    q.re_ws = WS, q.re_wsn = sizeof WS / 4;
                    anx_ext_issue_question(&q, ANX_EXT_FILE, path[k], (uint32_t)strlen(path[k]), 1, 0);
                    assert(!r.e && q.op == 18 && anx_sb_check(0, &I, &q, &R) == k); /* 0 allowed, 1 EPERM */
                }
    }
    printf("sbeval_test: ok\n");
    return 0;
}
