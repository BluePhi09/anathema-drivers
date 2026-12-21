/*
 * gpumodel.h: what a GPU's host interface, copy, compute and 3D engines do with the methods agpu-smoke sends, for tests
 * without a GPU (rmmodel.h). It knows those methods only and fails on any other,
 * unless model_lenient is set (a whole driver's pushes): then what it does not know is counted and does nothing. It is written from the class headers
 * and Mesa's use of them: it shows that a push means what was intended, not that a card agrees.
 *
 * The includer gives, for a channel `who`: gm_rd and gm_wr (0: nothing is mapped there), gm_kind (the PTE kind at an
 * address), gm_class (is this class on the channel), gm_interrupt, and GM_CHECK.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../src/uapi/agpu-shader.h"

struct gm { void *who; uint32_t cls[8], r[8][4096], inl; struct { uint32_t n, m, op, s; } rest; };      /* rest: of a method whose data goes on in the next push */
enum { GM_ON, GM_FAULT, GM_WAIT, GM_REFUSED };
#define GM_V64(hi, lo) ((uint64_t)(hi) << 32 | (lo))

static uint32_t gm_bits(const uint32_t *w, unsigned from, unsigned end)
{
    uint32_t v = 0;
    for (unsigned b = from; b < end; b++) v |= (w[b / 32] >> b % 32 & 1) << (b - from);
    return v;
}

static uint32_t gm_last[2];             /* for the message when a channel dies */
static int gm_semaphore(struct gm *g, unsigned s, uint32_t how)
{
    uint64_t at = GM_V64(g->r[s][0x60 / 4], g->r[s][0x5c / 4]), v = GM_V64(g->r[s][0x68 / 4], g->r[s][0x64 / 4]);
    uint32_t now, size = how >> 24 & 1 ? 8 : 4;
    GM_CHECK(!(at & (size - 1)));
    switch (how & 7) {
    case 1: return gm_wr(g->who, at, &v, size) ? GM_ON : GM_FAULT;
    case 3:                         /* goes on when the value has come; the channel gives way meanwhile */
        GM_CHECK(how >> 12 & 1);
        if (!gm_rd(g->who, at, &now, 4)) return GM_FAULT;
        return (int32_t)(now - (uint32_t)v) >= 0 ? GM_ON : GM_WAIT;
    }
    GM_CHECK(!"known semaphore operation");
    return GM_FAULT;
}

/* the 16-byte pieces of a 64 x 8 byte GOB in memory order, as x and y (the generic kind's layout for 32 bits a pixel) */
static uint64_t gm_tiled(uint32_t x, uint32_t y, uint32_t width, uint32_t log2)
{
    uint64_t block = (uint64_t)(y / (8u << log2)) * ((width + 63) / 64) + x / 64;
    uint32_t i, gob = y / 8 & ((1u << log2) - 1);
    for (i = 0; i < 32; i++)
        if ((i & 3) + 4 * (i >> 3 & 1) == y % 8 && 16 * (i >> 2 & 1) + 32 * (i >> 4) == (x % 64 & ~15u)) break;
    return (block << (9 + log2)) + gob * 512 + i * 16 + x % 16;
}

static int gm_copy(struct gm *g, const uint32_t *r, uint32_t how)
{
    static uint8_t line[4u << 20];
    uint64_t from = GM_V64(r[0x400 / 4], r[0x404 / 4]), to = GM_V64(r[0x408 / 4], r[0x40c / 4]);
    uint32_t len = r[0x418 / 4], lines = how >> 9 & 1 ? r[0x41c / 4] : 1, x, y;
    int srcPitch = how >> 7 & 1, dstPitch = how >> 8 & 1;
    if (model_lenient && (!(how & 3) || !len)) { GM_CHECK(!(how >> 3 & 3)); return GM_ON; }          /* only a flush: no data, no semaphore */
    if (model_lenient && how >> 10 & 1 && (r[0x708 / 4] & 7) == 4 && !(r[0x708 / 4] >> 24 & 3)) {      /* a fill: every element is SET_REMAP_CONST_A, the source is not read */
        uint32_t size = (r[0x708 / 4] >> 16 & 3) + 1;
        GM_CHECK(dstPitch && !(how >> 3 & 3));
        for (y = 0; y < lines; y++)
            for (x = 0; x < len; x++) if (!gm_wr(g->who, to + (uint64_t)y * r[0x414 / 4] + x * size, &r[0x700 / 4], size)) return GM_FAULT;
        return GM_ON;
    }
    GM_CHECK(((how & 3) == 2 || (model_lenient && (how & 3) == 1)) && (how >> 2 & 1) && len && len <= sizeof line);
    if (srcPitch && dstPitch) {
        for (y = 0; y < lines; y++) {
            if (!gm_rd(g->who, from + (uint64_t)y * r[0x410 / 4], line, len)) return GM_FAULT;
            if (model_bad_copy) line[4] ^= 1;
            if (!gm_wr(g->who, to + (uint64_t)y * r[0x414 / 4], line, len)) return GM_FAULT;
        }
        return GM_ON;
    }
    /* one side in blocks: SET_DST_BLOCK_SIZE 0x70c or SET_SRC_BLOCK_SIZE 0x728, then width, height, depth, layer */
    GM_CHECK(srcPitch != dstPitch);
    r += (srcPitch ? 0x70c : 0x728) / 4;
    GM_CHECK(!(r[0] & 15) && !(r[0] >> 8 & 15) && (r[0] >> 12 & 15) == 1 && !(r[0] >> 16) && len <= r[1] && lines <= r[2] && r[3] == 1 && !r[4]);
    GM_CHECK(gm_kind(g->who, srcPitch ? to : from) == 6);
    for (y = 0; y < lines; y++) for (x = 0; x < len; x += 16) {
        uint64_t t = gm_tiled(x, y, r[1], r[0] >> 4 & 15), p = (uint64_t)y * (srcPitch ? g->r[4][0x410 / 4] : g->r[4][0x414 / 4]) + x;
        if (!gm_rd(g->who, from + (srcPitch ? p : t), line, 16) || !gm_wr(g->who, to + (srcPitch ? t : p), line, 16)) return GM_FAULT;
    }
    return GM_ON;
}

/* the start method, the descriptor's length and where its fields are belong to the class: another class's are refused */
static int gm_dispatch(struct gm *g, const uint32_t *r, uint32_t cls, uint32_t method, uint32_t action)
{
    const struct agpu_shader *p = agpu_shader_for(cls);
    uint32_t q[96], code[64], i, v;
    uint64_t cb, data;
    if (model_lenient) { model_ignored++; return GM_ON; }
    GM_CHECK(p && method == p->start && action == p->start_v && p->qmd_n <= 96 && p->code_n <= 64);
    if (!p) return GM_FAULT;
    GM_CHECK((GM_V64(r[0x2a0 / 4], r[0x2a4 / 4]) & (cls >= 0xcbc0 ? 0xffffffffu : 0xffffffu)) == 0 && r[0x7b4 / 4]);  /* both windows set, aligned */
    GM_CHECK(GM_V64(r[0x2a0 / 4], r[0x2a4 / 4]) != GM_V64(r[0x7b0 / 4], r[0x7b4 / 4]));
    if (!gm_rd(g->who, (uint64_t)r[0x2b4 / 4] << 8, q, p->qmd_n * 4)) return GM_FAULT;
    if (!gm_rd(g->who, (uint64_t)q[p->prog[0]] << p->prog[1], code, p->code_n * 4)) return GM_FAULT;
    GM_CHECK(!__builtin_memcmp(code, p->code, p->code_n * 4));
    cb = GM_V64(gm_bits(q, p->cb0[3], p->cb0[4]), gm_bits(q, p->cb0[1], p->cb0[2])) << p->cb0[0];
    if (!gm_rd(g->who, cb, &data, 8)) return GM_FAULT;
    for (i = 0; i < gm_bits(q, p->groups[0], p->groups[1]) * 32; i++) {
        if (!gm_rd(g->who, data + i * 4, &v, 4)) return GM_FAULT;
        v = v * SHADER_MUL + i + (model_bad_program && i == 77);
        if (!gm_wr(g->who, data + i * 4, &v, 4)) return GM_FAULT;
    }
    return GM_ON;
}

/* a colour target of one 32-bit integer a pixel, in lines */
static int gm_clear(struct gm *g, const uint32_t *r, uint32_t what)
{
    uint64_t at = GM_V64(r[0x800 / 4], r[0x804 / 4]);
    uint32_t pitch = r[0x808 / 4], h = r[0xd6c / 4], v = r[0xd70 / 4], x, y;
    if (model_lenient) { model_ignored++; return GM_ON; }
    GM_CHECK(what == 0x3c && r[0x810 / 4] == 0xe4 && r[0x814 / 4] == 1u << 12 && r[0x818 / 4] == 1 && !(at & 127) && !(pitch & 127));
    GM_CHECK((r[0x121c / 4] & 15) == 1 && r[0x1558 / 4] == 1 && r[0x10f8 / 4] == 1u << 4);
    GM_CHECK((h >> 16) <= r[0xff4 / 4] >> 16 && (v >> 16) <= r[0xff8 / 4] >> 16 && (h >> 16) * 4 <= pitch && (v >> 16) <= r[0x80c / 4]);
    for (y = v & 0xffff; y < v >> 16; y++) for (x = h & 0xffff; x < h >> 16; x++)
        if (!gm_wr(g->who, at + (uint64_t)y * pitch + x * 4, &r[0xd80 / 4], 4)) return GM_FAULT;
    return GM_ON;
}

static int gm_method(struct gm *g, unsigned s, unsigned m, uint32_t v)
{
    static const struct { uint32_t cls, first, last; } known[] = {
        { 0xb5, 0x400, 0x41c }, { 0xb5, 0x70c, 0x71c }, { 0xb5, 0x728, 0x738 }, { 0xb5, 0x744, 0x750 },
        { 0xc0, 0x180, 0x18c }, { 0xc0, 0x298, 0x298 }, { 0xc0, 0x2a0, 0x2a4 }, { 0xc0, 0x2b4, 0x2b4 }, { 0xc0, 0x7b0, 0x7b4 },
        { 0x97, 0x110, 0x110 }, { 0x97, 0x800, 0x820 }, { 0x97, 0xd6c, 0xd70 }, { 0x97, 0xd80, 0xd8c }, { 0x97, 0xff4, 0xff8 },
        { 0x97, 0x10f8, 0x10f8 }, { 0x97, 0x121c, 0x121c }, { 0x97, 0x1538, 0x1538 }, { 0x97, 0x1558, 0x1558 },
        { 0x97, 0x15cc, 0x15cc }, { 0x97, 0x19e0, 0x19e0 },
    };
    uint32_t *r = g->r[s], cls = g->cls[s] & 0xff;
    unsigned i;
    gm_last[0] = m; gm_last[1] = g->cls[s];
    r[m / 4] = v;
    if (model_refuse && m == (unsigned)model_refuse && (m != 0x300 || (v >> 7 & 3) != 3)) return GM_REFUSED;       /* 0x300: copies in blocks only */
    if (m == 0) { GM_CHECK(gm_class(g->who, v)); g->cls[s] = v; return GM_ON; }
    if (m == 0x6c) return gm_semaphore(g, s, v);
    if (m == 0x20) { gm_interrupt(g->who); return GM_ON; }
    if (m >= 0x5c && m < 0x6c) return GM_ON;
    if (cls == 0xb5 && m == 0x300) return gm_copy(g, r, v);
    if (cls == 0x97 && m == 0x19d0) return gm_clear(g, r, v);
    if (cls == 0xc0 && (m == 0x2bc || m == 0x2c0)) return gm_dispatch(g, r, g->cls[s], m, v);
    if (cls == 0xc0 && m == 0x1b0) { GM_CHECK((v & ~0x10u) == 1 && r[0x184 / 4] == 1); g->inl = 0; return GM_ON; }
    if (cls == 0xc0 && m == 0x1b4) {
        GM_CHECK(g->inl + 4 <= r[0x180 / 4]);
        g->inl += 4;
        return gm_wr(g->who, GM_V64(r[0x188 / 4], r[0x18c / 4]) + g->inl - 4, &v, 4) ? GM_ON : GM_FAULT;
    }
    for (i = 0; i < sizeof known / sizeof known[0]; i++) if (known[i].cls == cls && m >= known[i].first && m <= known[i].last) return GM_ON;
    if (model_lenient) { model_ignored++; return GM_ON; }
    GM_CHECK(!"known method");
    return GM_FAULT;
}

/* runs a push from dword *at on; GM_WAIT leaves *at where it goes on */
static int gm_push(struct gm *g, uint64_t va, uint32_t dwords, uint32_t *at)
{
    while (*at < dwords) {
        uint32_t h, n, op, m, i = *at, k, v;
        int rc;
        if (g->rest.n) {                /* only from the first dword on: a push that ends before that cannot be waited in */
            n = g->rest.n < dwords - i ? g->rest.n : dwords - i; m = g->rest.m;
            for (k = 0; k < n; k++) {
                if (!gm_rd(g->who, va + i++ * 4ull, &v, 4)) return GM_FAULT;
                if ((rc = gm_method(g, g->rest.s, m, v))) return rc;
                if (g->rest.op == 1) m += 4;
            }
            g->rest.n -= n; g->rest.m = m; *at = i;
            continue;
        }
        if (!gm_rd(g->who, va + i++ * 4ull, &h, 4)) return GM_FAULT;
        op = h >> 29; n = h >> 16 & 0x1fff; m = (h & 0xfff) << 2;
        if (op == 4) {                  /* the value is in the header */
            if ((rc = gm_method(g, h >> 13 & 7, m, n))) return rc;
            *at = i;
            continue;
        }
        if (model_lenient && (op == 1 || op == 3 || op == 5) && !n) { *at = i; continue; }
        if (model_lenient && (op == 1 || op == 3 || op == 5) && i + n > dwords) {              /* NVK: the next push brings the rest */
            g->rest.s = h >> 13 & 7; g->rest.op = op;
            for (k = 0; i < dwords; k++) {
                if (!gm_rd(g->who, va + i++ * 4ull, &v, 4)) return GM_FAULT;
                if ((rc = gm_method(g, g->rest.s, m, v))) return rc;
                if (op == 1 || (op == 5 && !k)) m += 4;
            }
            g->rest.n = n - k; g->rest.m = m; *at = i;
            if (op == 5 && !k) g->rest.op = 5;
            GM_CHECK(g->rest.op != 5 || k);         /* a "once" method split right after its header: nobody does that so far */
            continue;
        }
        GM_CHECK((op == 1 || op == 3 || op == 5) && n && i + n <= dwords);     /* incrementing, not, once */
        if (!n || i + n > dwords) return GM_FAULT;
        for (k = 0; k < n; k++) {
            if (!gm_rd(g->who, va + i++ * 4ull, &v, 4)) return GM_FAULT;
            if ((rc = gm_method(g, h >> 13 & 7, m, v))) return rc;
            if (op == 1 || (op == 5 && !k)) m += 4;
        }
        *at = i;
    }
    return GM_ON;
}
