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
    for (int i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", d[i]);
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

int main(void) {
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
    assert(FM(&y, cls_rw, "/users/ada/project.sb-1a2b3c4d-xyz12"));
    assert(!FM(&y, cls_rw, "/users/ada/projectx") && !FM(&y, cls_rw, "/users/ada/proj") && !FM(&y, cls_rw, "/users/ada"));
    assert(!FM(&y, cls_rw, "/users/ada/project.sb-1a2b"));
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
    n = mk(t, ANX_EXT_GENERIC, 0, 0, 0, "com.example.flag", 0);
    assert(consume(&y, t, n, 99, 1, &err) == 6 && anx_ext_match(&y, "com.example.flag", 16, ANX_EXT_GENERIC, 0, 0));

    /* release: by handle, by signature, by path; a released extension no longer matches */
    int last;
    assert(!anx_ext_release(&x, 1, 0, 0, 0, &last) && !last && FM(&x, cls_rw, "/users/ada/pick")); /* 2 refs */
    assert(!anx_ext_release(&x, 1, 0, 0, 0, &last) && last && !FM(&x, cls_rw, "/users/ada/pick"));
    assert(anx_ext_release(&x, 1, 0, 0, 0, &last) == 2 && anx_ext_release(&x, 0, 0, 0, 0, &last) == 22);
    assert(!anx_token_parse(K1, t, n, &k) && !anx_ext_release(&y, 0, k.sig, 0, 0, &last) && last);
    assert(!anx_ext_release(&y, 0, 0, "/etc/hosts", 10, &last) && last && !FM(&y, "com.apple.app-sandbox.read", "/etc/hosts"));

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
