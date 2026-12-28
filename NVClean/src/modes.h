/* modes.h: the list of modes macOS is offered, from what the modesetting core says the monitor and the card can do together (kms.c fills it, fb.cpp offers it;
 * host test tools/modescheck.c). No I/O here. Included by mk.h.
 *
 * A mode is a picture's size and the monitor's timing. The two sizes differ when the monitor has no mode of the picture's size and the card scales it.
 * macOS knows a mode by its number, also in what it wrote down before a restart: the same mode keeps its number as long as the machine runs, a monitor's modes
 * are numbered in the same order at every start, and a number is never given to another mode. After another monitor came macOS goes on asking about numbers
 * of the one before until it has read the new list: modes_past() still knows what they were.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_MODES_H
#define NVCLEAN_MODES_H

enum { MODES_MAX = 64, MODES_KNOWN = 256, MODES_FIRST = 2 /* 1 is the firmware's mode */, MODES_SAME_MHZ = 20 };
enum { MODE_INTERLACED = 1, MODE_DOUBLESCAN = 2, MODE_HPOS = 4, MODE_HNEG = 8, MODE_VPOS = 16, MODE_VNEG = 32 };

typedef struct {
    uint32_t mhz, pclk_hz;                      /* mhz: thousandths of a hertz */
    uint32_t h, h_sync_start, h_sync_end, h_total, h_skew;
    uint32_t v, v_sync_start, v_sync_end, v_total;
    uint32_t flags, width_mm, height_mm;
} nvc_timing;

typedef struct { int32_t id; uint32_t w, h; int preferred; nvc_timing t; uint32_t pitch; /* bytes per row in the surface, kms.c */ } nvc_listed;

typedef struct {
    uint32_t serial;                            /* nvc_display_serial() of the monitor it is about */
    uint32_t n;
    uint32_t lit_w, lit_h;                      /* the picture on the screen; 0: not added yet */
    nvc_listed m[MODES_MAX];
    int32_t next;                               /* the next number nobody had; 0: none given yet */
    uint32_t known;
    nvc_listed had[MODES_KNOWN];                /* each as it was offered last; pitch 0: its list still stands */
} nvc_modelist;

static inline uint32_t modes_apart(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

/* 59.94 and 60 Hz are two modes; two timings of one size less than 0.02 Hz apart are one to anybody who chooses */
static inline int modes_same(const nvc_listed *a, uint32_t w, uint32_t h, uint32_t mhz)
{
    return a->w == w && a->h == h && modes_apart(a->t.mhz, mhz) < MODES_SAME_MHZ;
}

static inline int modes_usable(const nvc_timing *t)
{
    return t->mhz && t->pclk_hz && t->h && t->v && t->h_total > t->h && t->v_total > t->v && t->h_total <= 0xffff && t->v_total <= 0xffff &&
           !(t->flags & (MODE_INTERLACED | MODE_DOUBLESCAN));
}

/* Why the modesetting core refuses a mode: out of its many lines about it, the one that says so. 0: it gives no reason. */
static inline int modes_why(char *out, uint32_t size, const char *said)
{
    static const char mark[] = "Mode is rejected: ";
    uint32_t i, n = 0;
    out[0] = 0;
    for (; *said; said++) {
        for (i = 0; mark[i] && said[i] == mark[i]; i++) { }
        if (mark[i]) continue;
        for (said += i; said[n] && said[n] != '\n' && n + 1 < size; n++) out[n] = said[n];
        while (n && (out[n - 1] == '.' || out[n - 1] == ' ')) n--;
        out[n] = 0;
        return n != 0;
    }
    return 0;
}

static inline void modes_clear(nvc_modelist *l, uint32_t serial)
{
    uint32_t i, k;
    for (i = 0; i < l->n; i++) for (k = 0; k < l->known; k++) if (l->had[k].id == l->m[i].id) { l->had[k] = l->m[i]; l->had[k].preferred = 0; break; }
    l->n = l->lit_w = l->lit_h = 0; l->serial = serial;
}

/* a before b: the one that is lit now, the monitor's own choice, then the larger ones, then the faster ones */
static inline int modes_before(const nvc_modelist *l, const nvc_listed *a, const nvc_listed *b, uint32_t lit_mhz)
{
    const int la = a->t.mhz == lit_mhz && a->w == l->lit_w && a->h == l->lit_h, lb = b->t.mhz == lit_mhz && b->w == l->lit_w && b->h == l->lit_h;
    const uint64_t pa = (uint64_t)a->w * a->h, pb = (uint64_t)b->w * b->h;
    if (la != lb) return la;
    if (a->preferred != b->preferred) return a->preferred;
    if (pa != pb) return pa > pb;
    if (a->w != b->w) return a->w > b->w;
    return a->t.mhz > b->t.mhz;
}

/* One more, in its place. The list is full: the last one goes. lit_mhz: the rate that is on the screen, which must be in the list; the first mode with
 * that rate is taken for the lit one, so whoever fills the list adds it first. */
static inline void modes_add(nvc_modelist *l, uint32_t w, uint32_t h, const nvc_timing *t, int preferred, uint32_t lit_mhz)
{
    nvc_listed x;
    uint32_t i, k;
    if (!w || !h || !modes_usable(t)) return;
    x.id = 0; x.w = w; x.h = h; x.preferred = preferred != 0; x.t = *t; x.pitch = 0;
    if (!l->lit_w && t->mhz == lit_mhz) { l->lit_w = w; l->lit_h = h; }
    for (i = 0; i < l->n; i++) {
        if (!modes_same(&l->m[i], w, h, t->mhz)) continue;
        x.preferred |= l->m[i].preferred;
        l->m[i].preferred = x.preferred;
        if (!modes_before(l, &x, &l->m[i], lit_mhz)) return;
        for (k = i; k + 1 < l->n; k++) l->m[k] = l->m[k + 1];
        l->n--;
        break;
    }
    for (i = 0; i < l->n && !modes_before(l, &x, &l->m[i], lit_mhz); i++) { }
    if (i >= MODES_MAX) return;
    if (l->n < MODES_MAX) l->n++;
    for (k = l->n - 1; k > i; k--) l->m[k] = l->m[k - 1];
    l->m[i] = x;
}

/* All are in: one must be the monitor's own choice for macOS, and each gets its number. More modes than there is room to remember: still numbers nobody had, only not the same ones next time. */
static inline void modes_number(nvc_modelist *l)
{
    uint32_t i, k = 0;
    for (i = 0; i < l->n && !l->m[i].preferred; i++) if (l->m[i].w == l->m[0].w && l->m[i].h == l->m[0].h && modes_apart(l->m[i].t.mhz, 60000) < modes_apart(l->m[k].t.mhz, 60000)) k = i;
    if (i == l->n && l->n) l->m[k].preferred = 1;
    if (!l->next) l->next = MODES_FIRST;
    for (i = 0; i < l->n; i++) {
        nvc_listed *m = &l->m[i];
        for (k = 0; k < l->known; k++) if (l->had[k].w == m->w && l->had[k].h == m->h && l->had[k].t.mhz == m->t.mhz) break;
        if (k < l->known) { m->id = l->had[k].id; continue; }
        m->id = l->next++;
        if (k == MODES_KNOWN) continue;
        l->had[k] = *m;
        l->known++;
    }
}

static inline const nvc_listed *modes_find(const nvc_modelist *l, int32_t id)
{
    uint32_t i;
    for (i = 0; i < l->n; i++) if (l->m[i].id == id) return &l->m[i];
    return 0;
}

/* one that an earlier list had and this one has not: it can be told about, not chosen */
static inline const nvc_listed *modes_past(const nvc_modelist *l, int32_t id)
{
    uint32_t i;
    if (modes_find(l, id)) return 0;
    for (i = 0; i < l->known; i++) if (l->had[i].id == id) return l->had[i].pitch ? &l->had[i] : 0;
    return 0;
}

/* the one that is on the screen */
static inline const nvc_listed *modes_lit(const nvc_modelist *l, uint32_t w, uint32_t h, uint32_t mhz)
{
    uint32_t i;
    for (i = 0; i < l->n; i++) if (l->m[i].w == w && l->m[i].h == h && l->m[i].t.mhz == mhz) return &l->m[i];
    return 0;
}

/* What macOS is told: the picture's size with the monitor's blanks. */
static inline void modes_tell(nvc_mode *o, uint32_t w, uint32_t h, const nvc_timing *t)
{
    const uint32_t dw = w - t->h, dh = h - t->v;
    o->width = w; o->height = h; o->refresh_mhz = t->mhz;
    o->h_active = (uint16_t)w; o->h_sync_start = (uint16_t)(t->h_sync_start + dw); o->h_sync_end = (uint16_t)(t->h_sync_end + dw); o->h_total = (uint16_t)(t->h_total + dw);
    o->v_active = (uint16_t)h; o->v_sync_start = (uint16_t)(t->v_sync_start + dh); o->v_sync_end = (uint16_t)(t->v_sync_end + dh); o->v_total = (uint16_t)(t->v_total + dh);
    o->pclk_khz = dw || dh ? (uint32_t)((uint64_t)t->mhz * o->h_total * o->v_total / 1000000) : t->pclk_hz / 1000;
    o->h_sync_pos = (t->flags & MODE_HPOS) != 0;
    o->v_sync_pos = (t->flags & MODE_VPOS) != 0;
}
#endif
