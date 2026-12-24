/* host test for what a profile may cost (sbeval.h): any process can hand call 0 a profile, so neither checking one nor
 * asking it may take long or read outside it. Built with the sanitizers; the alarm fails the run when a case does not
 * come back. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include "../sbeval.h"
static size_t ws_now, ws_most; /* words */
static pthread_mutex_t ws_m = PTHREAD_MUTEX_INITIALIZER, ws_l[2] = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER };
static uint32_t *anx_ws_alloc(uint32_t n) {
    pthread_mutex_lock(&ws_m);
    if ((ws_now += n) > ws_most) ws_most = ws_now;
    pthread_mutex_unlock(&ws_m);
    uint32_t *p = malloc(4 * (size_t)n);
    memset(p, 0xa5, 4 * (size_t)n); /* what it holds before does not matter */
    return p;
}
static void anx_ws_free(uint32_t *p, uint32_t n) {
    pthread_mutex_lock(&ws_m);
    ws_now -= n;
    pthread_mutex_unlock(&ws_m);
    free(p);
}
#define anx_ws_lock(i) pthread_mutex_lock(&ws_l[i])
#define anx_ws_unlock(i) pthread_mutex_unlock(&ws_l[i])
#include "../rews.h"

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void p16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v, b[1] = (uint8_t)(v >> 8); }

/* a regex blob header for N instruction bytes, all still 0; exactly 6 + N bytes */
static uint8_t *blob(uint32_t N, uint32_t *n) {
    uint8_t *r = calloc(1, 6 + (size_t)N);
    r[3] = 3, p16(r + 4, N);
    *n = 6 + N;
    return r;
}
/* a profile whose nregex indexes all name one blob and whose nodes all are filter `id` with `arg`, to the last one */
static uint8_t *profile(uint32_t nregex, uint32_t nodes, int id, int rx, uint16_t arg, const uint8_t *obj, uint32_t n, uint32_t *len) {
    /* every table entry stays 0: the object at data address 0, the walk from node 0 */
    uint32_t node0 = (ANX_SB_HDR + 2 * nregex + 2 * ANX_SB_OPS + 7) & ~7u, data0 = node0 + 8 * nodes;
    uint8_t *b = calloc(1, *len = data0 + 2 + n);
    p16(b + 2, nodes), b[4] = ANX_SB_OPS, p16(b + 0x0c, nregex);
    for (uint32_t i = 0; i < nodes; i++) {
        uint8_t *d = b + node0 + 8 * i;
        if (i == nodes - 1) d[0] = 1; /* allow */
        else d[1] = (uint8_t)(id | (rx ? 0x80 : 0)), p16(d + 2, arg), p16(d + 4, i + 1), p16(d + 6, i + 1);
    }
    p16(b + data0, n);
    memcpy(b + data0 + 2, obj, n);
    return b;
}

static uint32_t WS[4 * 65536];
static char SUBJ[3000];
/* asks profile b about a long path. The answer must come soon; `spent`: with the steps used up, so deny and ENOMEM */
static void ask(const uint8_t *b, uint32_t len, int spent, const char *what) {
    struct anx_sbp p;
    struct anx_sbp_why w = { 0, 0 };
    struct anx_sbr r;
    struct anx_sbq q = { 0 };
    int e = anx_sbp_parse(&p, b, len, &w);
    if (e) printf("%s: %s at %#x\n", what, w.msg, w.at);
    assert(!e && p.re_ws <= sizeof WS / 4);
    q.path = SUBJ, q.plen = sizeof SUBJ, q.vtype = 1, q.re_ws = WS, q.re_wsn = sizeof WS / 4;
    double t0 = now();
    e = anx_sb_check(0, &p, &q, &r);
    double t = now() - t0;
    printf("%s: %u nodes, %.3f s, errno %d\n", what, p.nodes, t, e);
    assert(t < 20);
    assert(e == (spent ? 12 : 0) && !!(r.unsure & ANX_UNSURE_WORK) == spent);
}

/* the regex "^/a*$"-like program after `pad` bytes of string instructions nothing reaches: N + states grow with pad */
static uint8_t *padded(uint32_t pad, uint32_t slen, uint32_t *n) {
    uint32_t N = 6 + 3 * pad + 5;
    uint8_t *r = blob(N, n), *s = r + 6;
    r = realloc(r, *n + 64), s = r + 6, memset(s + N, 'x', 64), *n += 64;
    s[0] = 0x02, s[1] = '/', s[2] = 0x0a, p16(s + 3, 6 + 3 * pad), s[5] = 0x49; /* '/', to the end; (FAIL) */
    for (uint32_t i = 0; i < pad; i++) s[6 + 3 * i] = (uint8_t)(slen << 2);
    s += 6 + 3 * pad;
    s[0] = 0x1d, s[1] = s[2] = 'a', s[3] = 0x29, s[4] = 0x49; /* [a]*, end of subject, then */
    return r;
}
struct job { struct anx_sbp *p; char s[40]; int want, bad; };
static void *questions(void *v) {
    struct job *j = v;
    for (int i = 0; i < 40; i++) {
        struct anx_rews ws = { 0 };
        struct anx_sbq q = { 0 };
        struct anx_sbr r;
        q.path = j->s, q.plen = (uint32_t)strlen(j->s), q.vtype = 1;
        q.ws = &ws, q.ws_get = anx_ws_get, q.ws_put = anx_ws_put;
        j->bad |= anx_sb_check(0, j->p, &q, &r) != j->want || r.err != j->want;
        anx_ws_end(&ws);
    }
    return 0;
}

int main(void) {
    struct anx_sbp p;
    struct anx_sbp_why w = { 0, 0 };
    uint32_t n, st, len;
    double t0;
    alarm(120);

    /* a jump past the last instruction is refused without looking there: the blob ends where the stream does */
    for (uint32_t to = 5; to < 0x10000; to = to < 16 ? to + 1 : to * 2 + 1) {
        uint8_t *r = blob(5, &n);
        r[6] = 0x0a, p16(r + 7, to), r[9] = 0x15;
        assert(!anx_re_valid(r, n, &st));
        r[6] = 0x2f;
        assert(!anx_re_valid(r, n, &st));
        p16(r + 7, 3);
        assert(anx_re_valid(r, n, &st) && st == 2);
        free(r);
    }
    /* targets in a long stream: every instruction start is one, nothing else is (checked in blocks) */
    {
        uint8_t *r = blob(5 + 301, &n);
        r[6] = 0x0a;
        for (uint32_t i = 0; i < 300; i += 3) r[9 + i] = 0x2f, p16(r + 10 + i, 304);
        r[9 + 300] = 0x19, r[9 + 301] = 0x15;
        for (uint32_t to = 0; to < 400; to++) {
            p16(r + 7, to);
            assert(anx_re_valid(r, n, &st) == ((to <= 303 && to % 3 == 0) || to == 304));
        }
        free(r);
    }
    /* one long regex named by every index */
    {
        uint8_t *r = blob(65001, &n);
        for (uint32_t i = 0; i + 2 < 65001; i += 3) r[6 + i] = 0x0a, p16(r + 7 + i, 64995);
        r[6 + 64998] = 0x09, r[6 + 64999] = 0x15;
        assert(anx_re_valid(r, n, &st));
        uint8_t *b = profile(65535, 1, 1, 1, 0, r, n, &len);
        t0 = now();
        assert(anx_sbp_parse(&p, b, len, &w) == ANX_SB_EINVAL && !strcmp(w.msg, "too many regex bytes"));
        assert(now() - t0 < 20);
        free(b);
        /* a few indexes of the same blob are fine */
        b = profile(8, 1, 1, 1, 0, r, n, &len);
        assert(!anx_sbp_parse(&p, b, len, &w));
        free(b), free(r);
    }
    /* regexes that would ask for megabytes: strings that share their text */
    {
        uint8_t *r = padded(21000, 60, &n);
        assert(anx_re_valid(r, n, &st) && st > 1200000);
        uint8_t *b = profile(1, 1, 1, 1, 0, r, n, &len);
        assert(anx_sbp_parse(&p, b, len, &w) == ANX_SB_EINVAL && !strcmp(w.msg, "regex with too many states"));
        free(b), free(r);
    }
    /* many questions at once: small regexes in their own buffer, large ones in the shared ones, right answers in both */
    for (int big = 0; big < 2; big++) {
        uint32_t pad = big ? 1000 : 20;
        uint8_t *r = padded(pad, 60, &n);
        r[6 + 6 + 3 * pad + 4] = 0x15; /* accept 1 */
        n -= 64, r = realloc(r, n + 1 + 64), memset(r + n, 'x', 65), n += 65, p16(r + 4, 6 + 3 * pad + 6);
        assert(anx_re_valid(r, n, &st));
        uint8_t *b = profile(1, 200, 1, 1, 0, r, n, &len);
        assert(!anx_sbp_parse(&p, b, len, &w) && (p.re_ws > ANX_WS_KEEP) == big);
        for (uint32_t i = 0; i < 199; i++) b[((ANX_SB_HDR + 2 + 2 * ANX_SB_OPS + 7) & ~7u) + 8 * i + 6] = 199, b[((ANX_SB_HDR + 2 + 2 * ANX_SB_OPS + 7) & ~7u) + 8 * i + 7] = 0;
        ws_most = ws_now;
        size_t before = ws_now;
        enum { T = 24 };
        pthread_t t[T];
        static struct job j[T];
        for (int i = 0; i < T; i++) {
            j[i] = (struct job){ &p, "/", 0, 0 };
            memset(j[i].s + 1, 'a', (size_t)i);
            pthread_create(&t[i], 0, questions, &j[i]);
        }
        for (int i = 0; i < T; i++) pthread_join(t[i], 0), assert(!j[i].bad);
        printf("%s regexes: %u words each, %d threads held at most %zu\n", big ? "large" : "small", p.re_ws, T, ws_most - before);
        assert(ws_most - before <= (big ? 2 * 2 * (size_t)p.re_ws + p.re_ws * 2 : T * 2 * (size_t)p.re_ws));
        assert(big ? ws_now > before : ws_now == before); /* the shared ones stay */
        free(b), free(r);
    }
    /* a question's steps (ANX_SB_WORK): 60000 filters that each cost as much as they can */
    memset(SUBJ, 'a', sizeof SUBJ);
    SUBJ[0] = '/';
    {
        /* a regex with thousands of live threads at every byte: (fork next, next but one; any byte)*, back to 0 */
        uint8_t *r = blob(60003, &n);
        for (uint32_t i = 0; i < 60000; i += 6) r[6 + i] = 0x2f, p16(r + 7 + i, i + 6), r[9 + i] = 0x1b, r[10 + i] = 0, r[11 + i] = 0xff;
        r[6 + 60000] = 0x0a;
        uint8_t *b = profile(1, 60000, 1, 1, 0, r, n, &len);
        ask(b, len, 1, "regexes");
        free(b);
        b = profile(1, 2, 1, 1, 0, r, 6 + 60003, &len); /* cut to a short one: "/a*" of any length is cheap */
        p16(b + len - n + 4, 303), b[len - n + 6 + 300] = 0x0a, p16(b + len - n + 6 + 301, 0);
        ask(b, len, 0, "one regex");
        free(b), free(r);
        /* a pattern program that seeks a byte the path does not have, from the start each time */
        uint8_t g[3000];
        memset(g, 0, sizeof g);
        g[0] = 0x06; /* push the cursor */
        for (int i = 1; i + 3 < 3000; i += 3) g[i] = 0x02, g[i + 1] = 'z', g[i + 2] = 0x05;
        g[2999] = 0x0f;
        b = profile(0, 60000, 1, 0, 0, g, sizeof g, &len);
        ask(b, len, 1, "patterns");
        free(b);
        b = profile(0, 2, 1, 0, 0, g, sizeof g, &len);
        ask(b, len, 0, "one pattern");
        free(b);
        /* a subpath rule as the compiler writes it, 60000 times: far from the limit */
        static const uint8_t sub[] = { 0x43, '/', 'b', 'i', 'n', 0x0f, 0x0a };
        b = profile(0, 60000, 1, 0, 0, sub, sizeof sub, &len);
        ask(b, len, 0, "subpaths");
        free(b);
    }
    /* profile flags with long names: 255 enabled ones compared for every node */
    {
        const uint32_t nodes = 60000, t = ANX_SB_HDR + 2 * (255 + 1 + ANX_SB_OPS), node0 = (t + 7) & ~7u, data0 = node0 + 8 * nodes, nl = 9000;
        uint8_t *b = calloc(1, len = data0 + 8 * ((2 + nl + 7) / 8) + 2 + nl);
        uint16_t other = (uint16_t)((2 + nl + 7) / 8);
        p16(b + 2, nodes), b[4] = ANX_SB_OPS, b[7] = 255, b[8] = 1;
        for (uint32_t i = 0; i < 255; i++) p16(b + ANX_SB_HDR + 2 * i, other);
        for (uint32_t i = 0; i < nodes; i++) {
            uint8_t *d = b + node0 + 8 * i;
            if (i == nodes - 1) d[0] = 1;
            else d[1] = ANX_F_PROFILE_FLAG, p16(d + 4, i + 1), p16(d + 6, i + 1);
        }
        for (uint32_t k = 0; k < 2; k++) {
            uint8_t *d = b + data0 + 8 * other * k;
            p16(d, nl), memset(d + 2, 'f', nl - 1), d[nl] = (uint8_t)('0' + k);
        }
        ask(b, len, 1, "profile flags");
        free(b);
    }
    printf("limits_test: ok\n");
    return 0;
}
