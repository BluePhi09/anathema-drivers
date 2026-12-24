/* host test for ext.h: SHA-256 / HMAC vectors, token issue + consume, forged / edited / other-boot / wrong-pid /
 * released tokens, subtree coverage, and the set across fork and exit (procs.h) */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int live;
static void *anx_mem_alloc(size_t n) { live++; return calloc(1, n); }
static void anx_mem_free(void *p, size_t n) { (void)n; live--; free(p); }
#include "../procs.h"

static void hexs(const uint8_t *d, int n, char *o) {
    for (int i = 0; i < n; i++) snprintf(o + 2 * i, 3, "%02x", d[i]);
}
static int sha_is(const char *m, const char *want) {
    struct anx_sha s;
    uint8_t d[32];
    char h[65];
    anx_sha_init(&s);
    anx_sha_update(&s, m, strlen(m));
    anx_sha_final(&s, d);
    hexs(d, 32, h);
    return !strcmp(h, want);
}
static int hmac_is(const uint8_t *k, size_t kl, const char *m, const char *want) {
    uint8_t key[64] = { 0 }, d[32];
    char h[65];
    memcpy(key, k, kl); /* a key shorter than the block is zero-padded (RFC 2104) */
    anx_hmac(key, m, strlen(m), d);
    hexs(d, 32, h);
    return !strcmp(h, want);
}

static uint8_t K1[64], K2[64];
static const char *cls_rw = "com.apple.app-sandbox.read-write";

static size_t mk(char *t, int type, uint64_t iflags, uint32_t pid, uint32_t pv, const char *cls, const char *data) {
    assert(!anx_ext_issue_check(type, iflags));
    return anx_token_make(K1, t, ANX_TOKEN_MAX, type, anx_ext_token_flags(iflags), pid, pv, cls, strlen(cls), data,
                          data ? strlen(data) : 0);
}
static uint64_t consume(struct anx_exts *x, const char *t, size_t n, uint32_t pid, uint32_t pv, int *err) {
    struct anx_token k;
    if ((*err = anx_token_parse(K1, t, n, &k))) return 0;
    if ((*err = anx_token_bound_ok(&k, pid, pv))) return 0;
    return anx_ext_add(x, k.type, k.flags, k.sig, k.cls, k.cl, k.data, k.dl);
}
#define FM(x, cls, s) anx_ext_match(x, cls, strlen(cls), ANX_EXT_FILE, s, strlen(s))

/* the set as a plain list, the way the filters are written down (spec/14 §3.3-3.5): what the index must answer */
struct lm { int on, type; uint32_t flags, refs, cl, dl; uint64_t handle; uint8_t sig[32]; char cls[8], d[80]; };
static struct lm L[4096];
static int ln;
static uint64_t llast;
static int kind_eq(uint32_t a, uint32_t b) { return !((a ^ b) & (ANX_XI_PREFIX | ANX_XI_LITERAL)); }
static uint64_t l_add(int type, uint32_t fl, const uint8_t *sig, const char *c, const char *d) {
    for (int i = 0; i < ln; i++)
        if (L[i].on && L[i].type == type && kind_eq(L[i].flags, fl) && !strcmp(L[i].cls, c) && !strcmp(L[i].d, d)) return L[i].refs++, L[i].flags |= fl & ANX_XI_INTENT, L[i].handle;
    struct lm *e = &L[ln++];
    assert(ln <= 4096);
    e->on = 1, e->type = type, e->flags = fl, e->refs = 1, e->handle = ++llast, memcpy(e->sig, sig, 32);
    strcpy(e->cls, c), strcpy(e->d, d), e->cl = strlen(c), e->dl = strlen(d);
    return e->handle;
}
static int l_release(uint64_t h, const uint8_t *sig, const char *p) {
    for (int i = ln; i-- > 0;)
        if (L[i].on && (h ? L[i].handle == h : sig ? !memcmp(L[i].sig, sig, 32) : L[i].type == ANX_EXT_FILE && !strcmp(L[i].d, p))) {
            if (!--L[i].refs) L[i].on = 0;
            return 0;
        }
    return 2;
}
#define SENT ".sb-12345678" /* this "boot's" sentinel */
static int l_covers(const char *p, int literal, const char *s) {
    size_t el = strlen(p), sl = strlen(s);
    while (el > 1 && p[el - 1] == '/') el--;
    if (literal) return el == sl && !memcmp(p, s, el);
    if (el == 1 && *p == '/') return *s == '/';
    if (el > sl || memcmp(p, s, el)) return 0;
    return el == sl || s[el] == '/' || (sl - el >= 12 && !memcmp(s + el, SENT, 12));
}
static int l_match(const char *c, int type, const char *s) {
    for (int i = 0; i < ln; i++) {
        if (!L[i].on || strcmp(L[i].cls, c)) continue;
        if (!s) {
            if (!L[i].dl) return 1;
        } else if (L[i].type == ANX_EXT_GENERIC && !L[i].dl) {
            return 1;
        } else if (L[i].type == type && (type == ANX_EXT_FILE ? l_covers(L[i].d, !!(L[i].flags & ANX_XI_LITERAL), s)
                                         : L[i].flags & ANX_XI_PREFIX ? !strncmp(L[i].d, s, L[i].dl) : !strcmp(L[i].d, s)))
            return 1;
    }
    return 0;
}
static int l_ancestor(const char *s) {
    size_t sl = strlen(s);
    while (sl > 1 && s[sl - 1] == '/') sl--;
    for (int i = 0; i < ln; i++)
        if (L[i].on && L[i].type == ANX_EXT_FILE && sl <= L[i].dl && !memcmp(L[i].d, s, sl) &&
            (sl == L[i].dl || L[i].d[sl] == '/' || (sl == 1 && *s == '/')))
            return 1;
    return 0;
}
static void rnd_path(char *o, int file) {
    static const char *const seg[] = { "a", "b", "a.sb-12345678", "a!", "ab", "", "a.sb-87654321", "a\x01" };
    int n = rand() % 5;
    *o = 0;
    if (!file && rand() % 4 == 0) return;
    if (!n && rand() % 8 == 0) strcpy(o, "/");
    n += !n;
    while (n--) snprintf(o + strlen(o), 16, "%s%s", file || rand() % 2 ? "/" : ".", seg[rand() % 8]);
    if (!*o && file) strcpy(o, "/");
}
static void against_the_list(void) {
    static struct anx_exts x, held;
    static const char *const C[] = { "r", "rw", "x" };
    char d[80], s[80];
    int yes = 0, no = 0, last;
    srand(1);
    for (int i = 0; i < 6000; i++) {
        int type = rand() % 4, op = rand() % 10;
        uint32_t fl = type == ANX_EXT_FILE ? (rand() % 4 ? 0 : ANX_XI_LITERAL) | (rand() % 8 ? 0 : ANX_XI_INTENT) : rand() % 3 ? 0 : ANX_XI_PREFIX;
        const char *c = C[rand() % 3];
        uint8_t sig[32];
        for (int k = 0; k < 32; k++) sig[k] = (uint8_t)rand();
        rnd_path(d, type == ANX_EXT_FILE);
        if (i % 97 == 0) anx_ext_share(&held, &x); /* a fork child holds the set as it is: the next change copies */
        if (i % 97 == 50) anx_ext_free_all(&held);
        if (i % 300 == 299) anx_ext_free_all(&x), ln = 0, llast = 0; /* small sets too: a full one says yes to all */
        if (op < 5) assert(anx_ext_add(&x, type, fl, sig, c, strlen(c), d, strlen(d)) == l_add(type, fl, sig, c, d));
        else if (op == 5 && ln) {
            int k = rand() % ln;
            assert(anx_ext_release(&x, L[k].handle, 0, 0, 0, &last) == l_release(L[k].handle, 0, 0));
        } else if (op == 6 && ln) {
            int k = rand() % ln;
            assert(anx_ext_release(&x, 0, L[k].sig, 0, 0, &last) == l_release(0, L[k].sig, 0));
        } else if (op == 7) {
            rnd_path(d, 1);
            assert(anx_ext_release(&x, 0, 0, d, strlen(d), &last) == l_release(0, 0, d));
        }
        for (int k = 0; k < 6; k++) {
            type = rand() % 4, rnd_path(s, type == ANX_EXT_FILE), c = C[rand() % 3];
            int m = anx_ext_match(&x, c, strlen(c), type, s, strlen(s)), a = anx_ext_ancestor(&x, s, strlen(s));
            assert(m == l_match(c, type, s) && a == l_ancestor(s));
            assert(anx_ext_match(&x, c, strlen(c), type, 0, 0) == l_match(c, type, 0));
            m || a ? yes++ : no++;
        }
        int f = 0, u = 0;
        for (int k = 0; k < ln; k++) f |= L[k].on && !L[k].type, u |= L[k].on && !L[k].type && (L[k].flags & ANX_XI_INTENT);
        assert(!!anx_ext_any_file(&x, 0) == f && !!anx_ext_any_file(&x, 1) == u);
    }
    printf("ext_test: %d questions answered as the list does, %d yes\n", yes + no, yes);
    assert(yes > 5000 && no > 5000);
    anx_ext_free_all(&x);
    anx_ext_free_all(&held);
    assert(!anx_ext_total);
}
#include <time.h>
/* a process that never stops consuming, and its fork children */
static void limits(void) {
    static struct anx_exts x, kid[400];
    uint8_t sig[32] = { 0 };
    char d[1100];
    uint32_t i;
    uint64_t h = 1, h1 = 0;
    for (i = 0; h; i++) {
        memcpy(sig, &i, 4);
        int n = snprintf(d, sizeof d, "/users/ada/a directory/file number %u", i);
        h = anx_ext_add(&x, ANX_EXT_FILE, 0, sig, "r", 1, d, n);
        if (!i) h1 = h;
    }
    assert(i == ANX_EXT_MAX + 1 && x.s->n == ANX_EXT_MAX);
    /* full: what is there still answers, a second reference is fine, and a release makes room */
    assert(anx_ext_match(&x, "r", 1, ANX_EXT_FILE, "/users/ada/a directory/file number 0/x", 38));
    assert(anx_ext_add(&x, ANX_EXT_FILE, 0, sig, "r", 1, "/users/ada/a directory/file number 0", 36) == h1);
    assert(!anx_ext_release(&x, h1 + 1, 0, 0, 0, 0) && anx_ext_add(&x, ANX_EXT_FILE, 0, sig, "r", 1, "/z", 2));
    /* the lookup does not read the list: a hundred thousand questions about a long path */
    memset(d, 'q', 1024), d[0] = '/';
    for (int k = 2; k < 1024; k += 2) d[k] = '/';
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int k = 0; k < 100000; k++) assert(!anx_ext_match(&x, "r", 1, ANX_EXT_FILE, d, 1024));
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("ext_test: %u extensions, %zu bytes, 100000 lookups of 512 ancestors in %.2f s\n", x.s->n, x.s->bytes,
           (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9);
    /* fork children cost nothing until they change the set; then all of them together stay under the total */
    size_t one = anx_ext_total;
    int full = 0;
    assert(!anx_users_total); /* so far it was root's */
    for (int k = 0; k < 400; k++) anx_ext_share(&kid[k], &x), kid[k].uid = 501;
    assert(anx_ext_total == one && x.s->refs == 401);
    for (int k = 0; k < 400; k++) full += !anx_ext_add(&kid[k], ANX_EXT_FILE, 0, sig, "r", 1, "/own", 4);
    assert(full && anx_users_total <= ANX_USER_MAX && anx_ext_total == one + anx_users_total);
    /* a real limit: with many small processes the user doesn't get past it either */
    static struct anx_exts many[200000], small, two[400];
    int got = 0;
    for (int k = 0; k < 200000; k++) many[k].uid = 501, got += !!anx_ext_add(&many[k], ANX_EXT_FILE, 0, sig, "r", 1, "/own", 4);
    assert(got && got < 200000 && anx_users_total <= ANX_USER_MAX);
    /* what one user filled up is nothing to root and to another user */
    assert(anx_ext_add(&small, ANX_EXT_FILE, 0, sig, "r", 1, "/own", 4) == 1);
    for (int k = 0; k < 400; k++) anx_ext_share(&two[k], &x), two[k].uid = 502, anx_ext_add(&two[k], ANX_EXT_FILE, 0, sig, "r", 1, "/own", 4);
    assert(anx_users_total > ANX_USER_MAX && anx_users_total <= ANX_USERS_MAX);
    /* all users together have a limit as well */
    static struct anx_exts three = { 0, 503 };
    size_t rest = ANX_USERS_MAX - anx_users_total;
    int a0 = anx_acct_open(504);
    assert(!anx_acct_take(a0, rest) && !anx_ext_add(&three, ANX_EXT_FILE, 0, sig, "r", 1, "/own", 4));
    anx_acct_give(a0, rest), anx_acct_close(a0);
    assert(anx_ext_add(&three, ANX_EXT_FILE, 0, sig, "r", 1, "/own", 4) == 1);
    /* more users than accounts share the last one */
    int ac[100];
    for (int k = 0; k < 100; k++) ac[k] = anx_acct_open(1000 + k), assert(!anx_acct_take(ac[k], 10));
    assert(ac[99] == ANX_ACCTS - 1 && ac[98] == ac[99] && ac[0] != ac[1]);
    for (int k = 0; k < 100; k++) anx_acct_give(ac[k], 10), anx_acct_close(ac[k]);
    anx_ext_free_all(&three);
    for (int k = 0; k < 200000; k++) anx_ext_free_all(&many[k]);
    for (int k = 0; k < 400; k++) anx_ext_free_all(&two[k]);
    /* long targets: the bytes are limited, not only the count */
    static struct anx_exts big;
    for (int k = 0; k < 400; k++) anx_ext_free_all(&kid[k]);
    for (i = 0, h = 1; h; i++) {
        memset(d, 'y', 1000), d[0] = '/', memcpy(d + 1, &(uint32_t){ i | 0x40404040 }, 4);
        h = anx_ext_add(&big, ANX_EXT_FILE, 0, sig, "r", 1, d, 1000);
    }
    assert(i > 1000 && i < ANX_EXT_MAX && big.s->bytes <= ANX_EXT_BYTES_MAX);
    anx_ext_free_all(&big), anx_ext_free_all(&small), anx_ext_free_all(&x);
    assert(!anx_ext_total);
    assert(!anx_users_total);
    for (int k = 0; k < ANX_ACCTS; k++) assert(!anx_accts[k].refs && !anx_accts[k].n);
}

int main(void) {
    strcpy(anx_ext_sentinel, SENT);
    against_the_list();
    limits();
    /* FIPS 180-4 / RFC 4231 vectors */
    assert(sha_is("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    assert(sha_is("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    uint8_t k20[20];
    memset(k20, 0x0b, 20);
    assert(hmac_is(k20, 20, "Hi There", "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    assert(hmac_is((const uint8_t *)"Jefe", 4, "what do ya want for nothing?",
                   "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    for (int i = 0; i < 64; i++) K1[i] = (uint8_t)(i * 7 + 1), K2[i] = (uint8_t)(i * 7 + 2);

    /* issue checks (§3.1, with round 9b's correction: prefix is for non-file classes) */
    assert(anx_ext_issue_check(ANX_EXT_FILE, ANX_XI_PREFIX) == 45);
    assert(anx_ext_issue_check(ANX_EXT_MACH, ANX_XI_PREFIX) == 0);
    assert(anx_ext_issue_check(ANX_EXT_MACH, ANX_XI_LITERAL) == 45);
    assert(anx_ext_issue_check(ANX_EXT_FILE, ANX_XI_LITERAL) == 0);
    assert(anx_ext_issue_check(ANX_EXT_FILE, 0x100) == 22 && anx_ext_issue_check(7, 0) == 22);
    assert(anx_ext_issue_check(ANX_EXT_FILE, ANX_XI_PIDVER) == 22);

    /* a refused request still names its process: the Open panel's service asks for TextEdit (pid 1674, version 4169) with
     * the user-intent flag; the token report mode issues then is good for TextEdit and for nobody else */
    {
        static char tt[ANX_TOKEN_MAX];
        struct anx_exts x = { 0 };
        const uint64_t fl = ANX_XI_RW | ANX_XI_INTENT | ANX_XI_PID | ANX_XI_PIDVER;
        /* flags, holds user-intent-authority, holds access-learning */
        const uint64_t bad[][3] = { { fl, 0, 0 }, { fl, 1, 0 }, { fl | ANX_XI_LEARN, 1, 0 }, { fl | ANX_XI_LEARN, 1, 1 } };
        const int e[] = { 0, 0, 1, 0 }, why[] = { 0, 0, 2, 0 };
        for (int i = 0; i < 4; i++) {
            struct anx_xreq r = anx_ext_issue_request(ANX_EXT_FILE, bad[i][0], 1674, 4169, (int)bad[i][1], (int)bad[i][2]);
            int err;
            assert(r.e == e[i] && r.why == why[i] && r.pid == 1674 && r.pidver == 4169);
            /* without the entitlement: no error, but no user-intent mark either */
            assert(r.unmarked == !bad[i][1] && r.flags == (bad[i][1] ? bad[i][0] : bad[i][0] & ~(uint64_t)ANX_XI_INTENT));
            size_t k = anx_token_make(K1, tt, ANX_TOKEN_MAX, ANX_EXT_FILE, anx_ext_token_flags(r.flags), r.pid, r.pidver, cls_rw,
                                      strlen(cls_rw), "/users/ada/two", 14);
            assert(consume(&x, tt, k, 1674, 4169, &err) && !err);
            assert(anx_ext_any_file(&x, 1) == (bad[i][1] != 0));
            assert(!consume(&x, tt, k, 1675, 4169, &err) && err);
            assert(!consume(&x, tt, k, 1674, 4170, &err) && err);
            assert(!consume(&x, tt, k, 0, 0, &err) && err);
            anx_ext_free_all(&x), memset(&x, 0, sizeof x);
        }
        struct anx_xreq r = anx_ext_issue_request(ANX_EXT_FILE, ANX_XI_RW | ANX_XI_INTENT, 1674, 4169, 1, 1);
        assert(r.e == 22 && r.why == 1 && !r.pid && !r.pidver); /* user intent without a process */
        r = anx_ext_issue_request(ANX_EXT_FILE, ANX_XI_RW, 1674, 4169, 0, 0);
        assert(!r.e && !r.pid && !r.pidver);
        r = anx_ext_issue_request(ANX_EXT_FILE, ANX_XI_PID, 1674, 4169, 0, 0);
        assert(!r.e && r.pid == 1674 && !r.pidver);
        anx_ext_free_all(&x);
    }

    /* format: field offsets of §3.2 */
    static char t[ANX_TOKEN_MAX], u[ANX_TOKEN_MAX];
    size_t n = mk(t, ANX_EXT_FILE, ANX_XI_PID | ANX_XI_PIDVER, 0x1234, 7, cls_rw, "/users/ada/pick");
    assert(n == strlen(t) && n == 0x70 + strlen(cls_rw) + 1 + 15);
    assert(!memcmp(t + 0x40, ";00;00003000;00001234;00000007;0000000000000020;", 0x30));
    assert(!strcmp(t + 0x70, "com.apple.app-sandbox.read-write;/users/ada/pick"));

    /* issue then consume works; bound to its pid and pid version */
    static struct anx_exts x;
    int err;
    uint64_t h = consume(&x, t, n, 0x1234, 7, &err);
    assert(!err && h == 1 && FM(&x, cls_rw, "/users/ada/pick"));
    assert(!consume(&x, t, n, 0x1235, 7, &err) && err == 1); /* another pid */
    assert(!consume(&x, t, n, 0x1234, 8, &err) && err == 1); /* the pid reused by another process */
    /* the same token again: one extension, one more reference, the same handle */
    assert(consume(&x, t, n, 0x1234, 7, &err) == 1 && !err);

    /* another boot's key, an edited token, a forged signature, a truncated one: EINVAL */
    struct anx_token k;
    assert(anx_token_parse(K2, t, n, &k) == 22);
    memcpy(u, t, n + 1);
    u[n - 1] = 'x'; /* the path */
    assert(anx_token_parse(K1, u, n, &k) == 22);
    memcpy(u, t, n + 1);
    u[0x48] = '0'; /* drop the pid-bound bits */
    assert(anx_token_parse(K1, u, n, &k) == 22);
    memcpy(u, t, n + 1);
    u[5] = u[5] == 'a' ? 'b' : 'a';
    assert(anx_token_parse(K1, u, n, &k) == 22);
    assert(anx_token_parse(K1, t, n - 3, &k) == 22 && anx_token_parse(K1, t, 0x60, &k) == 22);
    memcpy(u, t, n + 1);
    u[0x60] = 'g';
    assert(anx_token_parse(K1, u, n, &k) == 22);

    /* subtree coverage (§3.4) */
    static struct anx_exts y;
    n = mk(t, ANX_EXT_FILE, 0, 0, 0, cls_rw, "/users/ada/project/");
    assert(consume(&y, t, n, 99, 1, &err) && !err); /* unbound: any process */
    assert(FM(&y, cls_rw, "/users/ada/project") && FM(&y, cls_rw, "/users/ada/project/a/b.txt"));
    assert(FM(&y, cls_rw, "/users/ada/project" SENT "-xyz12") && FM(&y, cls_rw, "/users/ada/project" SENT "/in"));
    assert(!FM(&y, cls_rw, "/users/ada/projectx") && !FM(&y, cls_rw, "/users/ada/proj") && !FM(&y, cls_rw, "/users/ada"));
    /* only this boot's sentinel makes a temp file: any other name of that form is some other file (27.3) */
    assert(!FM(&y, cls_rw, "/users/ada/project.sb-1234567") && !FM(&y, cls_rw, "/users/ada/project.sb-1a2b3c4d-xyz12") &&
           !FM(&y, cls_rw, "/users/ada/project.sb-1a2b3c4d/in"));
    assert(!FM(&y, "com.apple.app-sandbox.read", "/users/ada/project/a")); /* another class */
    assert(anx_ext_ancestor(&y, "/users/ada", 10) && anx_ext_ancestor(&y, "/", 1) && !anx_ext_ancestor(&y, "/users/ad", 9));
    n = mk(t, ANX_EXT_FILE, ANX_XI_LITERAL, 0, 0, "com.apple.app-sandbox.read", "/etc/hosts");
    assert(consume(&y, t, n, 99, 1, &err) == 2);
    assert(FM(&y, "com.apple.app-sandbox.read", "/etc/hosts") && !FM(&y, "com.apple.app-sandbox.read", "/etc/hosts/x") &&
           !FM(&y, "com.apple.app-sandbox.read", "/etc/hosts.sb-12345678-aaaaaa"));
    n = mk(t, ANX_EXT_FILE, 0, 0, 0, "com.apple.sandbox.executable", "/");
    assert(consume(&y, t, n, 99, 1, &err) == 3 && FM(&y, "com.apple.sandbox.executable", "/anything/at/all"));
    /* names: exact, or by prefix with the prefix flag */
    n = mk(t, ANX_EXT_MACH, 0, 0, 0, "com.apple.app-sandbox.mach", "com.example.svc");
    assert(consume(&y, t, n, 99, 1, &err) == 4);
    n = mk(t, ANX_EXT_MACH, ANX_XI_PREFIX, 0, 0, "com.apple.app-sandbox.mach", "com.example.p.");
    assert(consume(&y, t, n, 99, 1, &err) == 5);
    const char *mc = "com.apple.app-sandbox.mach";
    assert(anx_ext_match(&y, mc, strlen(mc), ANX_EXT_MACH, "com.example.svc", 15));
    assert(!anx_ext_match(&y, mc, strlen(mc), ANX_EXT_MACH, "com.example.svc2", 16));
    assert(anx_ext_match(&y, mc, strlen(mc), ANX_EXT_MACH, "com.example.p.any", 17));
    assert(!anx_ext_match(&y, mc, strlen(mc), ANX_EXT_FILE, "com.example.svc", 15));
    /* a mach extension names a service whichever way it is looked up: global, local or XPC service name */
    assert(anx_ext_kind_of(6) == ANX_EXT_MACH && anx_ext_kind_of(7) == ANX_EXT_MACH && anx_ext_kind_of(0x32) == ANX_EXT_MACH);
    assert(anx_ext_kind_of(0x11) == ANX_EXT_IOKIT && anx_ext_kind_of(0x1c) == (ANX_EXT_GENERIC | ANX_EXT_ANYCASE) && anx_ext_kind_of(0x15) == ANX_EXT_GENERIC);
    n = mk(t, ANX_EXT_GENERIC, 0, 0, 0, "com.example.flag", 0);
    assert(!anx_ext_match(&y, "com.example.flag", 16, ANX_EXT_MACH, "com.example.any", 15));
    assert(consume(&y, t, n, 99, 1, &err) == 6 && anx_ext_match(&y, "com.example.flag", 16, ANX_EXT_GENERIC, 0, 0));
    /* a preference domain is asked in lower case: the extension's capital letters don't matter; for other names they do */
    {
        static struct anx_exts c;
        const char *cl = "com.apple.app-sandbox.prefs", *name = "com.Example.Prefs", *low = "com.example.prefs";
        int prefs = 0;
        for (int id = 1; id <= ANX_SB_FILTER_MAX && !prefs; id++) if (anx_sb_type(id) == 6) prefs = anx_ext_kind_of(id);
        assert(prefs == (ANX_EXT_GENERIC | ANX_EXT_ANYCASE));
        assert(anx_ext_add(&c, ANX_EXT_GENERIC, 0, (const uint8_t *)t, cl, strlen(cl), name, 17) == 1);
        assert(anx_ext_match(&c, cl, strlen(cl), prefs, low, 17) && !anx_ext_match(&c, cl, strlen(cl), prefs, "com.example.prefx", 17));
        assert(anx_ext_match(&c, cl, strlen(cl), ANX_EXT_GENERIC, name, 17) && !anx_ext_match(&c, cl, strlen(cl), ANX_EXT_GENERIC, low, 17));
        assert(anx_ext_add(&c, ANX_EXT_GENERIC, 0, (const uint8_t *)t, cl, strlen(cl), low, 17) == 2); /* another one */
        anx_ext_free_all(&c);
        assert(anx_ext_add(&c, ANX_EXT_GENERIC, ANX_XI_PREFIX, (const uint8_t *)t, cl, strlen(cl), "com.Example.", 12) == 1);
        assert(anx_ext_match(&c, cl, strlen(cl), prefs, low, 17) && !anx_ext_match(&c, cl, strlen(cl), ANX_EXT_GENERIC, low, 17));
        anx_ext_free_all(&c);
        assert(anx_ext_add(&c, ANX_EXT_MACH, 0, (const uint8_t *)t, cl, strlen(cl), name, 17) == 1);
        assert(!anx_ext_match(&c, cl, strlen(cl), ANX_EXT_MACH, low, 17)); /* services are exact */
        anx_ext_free_all(&c);
    }
    /* it says yes about any subject, for its own class only; a mach extension says nothing about other kinds */
    for (int ty = 0; ty <= ANX_EXT_GENERIC; ty++) {
        assert(anx_ext_match(&y, "com.example.flag", 16, ty, "com.example.any", 15) && FM(&y, "com.example.flag", "/any/file"));
        assert(!anx_ext_match(&y, "com.example.flux", 16, ty, "com.example.any", 15));
        assert(anx_ext_match(&y, mc, strlen(mc), ty, "com.example.svc", 15) == (ty == ANX_EXT_MACH));
    }

    /* release: by handle, by signature, by path; a released extension no longer matches */
    int last;
    assert(!anx_ext_release(&x, 1, 0, 0, 0, &last) && !last && FM(&x, cls_rw, "/users/ada/pick")); /* 2 refs */
    assert(!anx_ext_release(&x, 1, 0, 0, 0, &last) && last && !FM(&x, cls_rw, "/users/ada/pick"));
    assert(anx_ext_release(&x, 1, 0, 0, 0, &last) == 2 && anx_ext_release(&x, 0, 0, 0, 0, &last) == 22);
    assert(!anx_token_parse(K1, t, n, &k) && !anx_ext_release(&y, 0, k.sig, 0, 0, &last) && last);
    assert(!anx_ext_release(&y, 0, 0, "/etc/hosts", 10, &last) && last && !FM(&y, "com.apple.app-sandbox.read", "/etc/hosts"));

    /* the same file twice, by two tokens: one extension under the first one's handle and signature (27.3: a release by the
     * second one's is an error). The user intent mark is kept, whichever brought it */
    {
        static struct anx_exts z;
        struct anx_token k2;
        n = mk(t, ANX_EXT_FILE, 0, 0, 0, cls_rw, "/a");
        assert(!anx_token_parse(K1, t, n, &k) && consume(&z, t, n, 7, 1, &err) == 1 && !anx_ext_any_file(&z, 1));
        n = mk(t, ANX_EXT_FILE, ANX_XI_INTENT | ANX_XI_PID, 7, 0, cls_rw, "/a");
        assert(!anx_token_parse(K1, t, n, &k2) && consume(&z, t, n, 7, 1, &err) == 1 && anx_ext_any_file(&z, 1));
        assert(consume(&z, t, n, 7, 1, &err) == 1 && z.s->nintent == 1);
        assert(anx_ext_release(&z, 0, k2.sig, 0, 0, &last) == 2);
        for (int i = 0; i < 3; i++) assert(!anx_ext_release(&z, 0, k.sig, 0, 0, &last) && last == (i == 2));
        assert(!z.s->nintent && !anx_ext_any_file(&z, 0));
        anx_ext_free_all(&z);
    }

    /* the set across fork (a copy of its own), exec (same id: kept) and exit (freed) */
    static struct anx_procs pt;
    struct anx_proc *p = anx_proc_add(&pt, 100, 7);
    p->sbx = 1;
    n = mk(t, ANX_EXT_FILE, 0, 0, 0, cls_rw, "/users/ada/project");
    assert(consume(&p->ext, t, n, 7, 1, &err) == 1);
    assert(!anx_proc_fork(&pt, 100, 101, 8) && !anx_proc_fork(&pt, 100, 100, 7));
    struct anx_proc *c = anx_proc_get(&pt, 101);
    assert(c && FM(&c->ext, cls_rw, "/users/ada/project/x") && FM(&p->ext, cls_rw, "/users/ada/project/x"));
    assert(!anx_ext_release(&c->ext, 1, 0, 0, 0, &last) && last && !FM(&c->ext, cls_rw, "/users/ada/project/x"));
    assert(FM(&p->ext, cls_rw, "/users/ada/project/x"));
    assert(consume(&c->ext, t, n, 8, 1, &err) == 2); /* handles keep counting in the copy */
    /* an unsandboxed consumer's entry holds its extensions but is no sandbox for a fork child */
    struct anx_proc *uc = anx_proc_add(&pt, 200, 20);
    assert(consume(&uc->ext, t, n, 20, 1, &err) == 1 && !anx_proc_fork(&pt, 200, 201, 21) && !anx_proc_get(&pt, 201));
    anx_proc_del(&pt, 200);
    anx_ext_free_all(&x);
    anx_ext_free_all(&y);
    anx_proc_del(&pt, 100);
    anx_proc_del(&pt, 101);
    assert(live == 0);
    (void)anx_ctr_new;
    puts("ext_test: ok");
    return 0;
}
