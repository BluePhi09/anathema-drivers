/* host test for what a profile may cost (sbeval.h): any process can hand call 0 a profile, so neither checking one nor
 * asking it may take long or read outside it. Built with the sanitizers; the alarm fails the run when a case does not
 * come back. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../sbeval.h"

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
    printf("limits_test: ok\n");
    return 0;
}
