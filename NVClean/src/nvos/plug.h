/* plug.h: which monitor to light, from what the sockets say (kms.c; host test tools/plugcheck.c). No I/O here.
 *
 * Started without a monitor the driver shows its pictures to nobody ("dark": a surface in video memory, no head). The first monitor in any
 * socket is lit. One that was lit and went away (unplugged, or DisplayPort's switched off) has to be lit again when it is back: its link
 * was forgotten with it. Pulled and plugged in faster than anybody looks, it was never seen missing: NVKMS's report about its socket counts
 * then (plug_told). A loose cable or a monitor that reports for ever gets a mode set only now and then, and never two looks a moment apart.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_PLUG_H
#define NVCLEAN_PLUG_H

enum {
    PLUG_MAX = 16, PLUG_TRIES = 5,
    PLUG_HOLD = 1000, PLUG_HOLD_MAX = 8000,             /* ms from one mode set to the next, twice as long each time */
    PLUG_CALM = 60000,                                  /* and from the start again after this long without one */
    PLUG_REPORTS = 6,                                   /* reports about a monitor that is there all the time are believed this often, until it is calm */
    PLUG_QUIET = 500, PLUG_PATIENCE = 3000              /* a look when no report has come for the one, or the first is as old as the other */
};
typedef unsigned long long plug_ms;

typedef struct {
    int lit;                            /* the one shown, -1: none (dark) */
    int gone;                           /* the lit one has been away since */
    int again;                          /* the lit one is there, but was pulled for a moment */
    int late;                           /* there is one to light, but not yet */
    int reports;
    plug_ms reported, tried, next;      /* the last report, the last mode set, no other one before */
    unsigned hold;
    unsigned char tries[PLUG_MAX];      /* in vain since it was connected: a monitor that nothing suits is left alone until it is plugged in again */
} plug_state;

static inline void plug_init(plug_state *p, int lit)
{
    int i;
    p->lit = lit;
    p->gone = p->again = p->late = p->reports = 0;
    p->reported = p->tried = p->next = 0;
    p->hold = 0;
    for (i = 0; i < PLUG_MAX; i++) p->tries[i] = 0;
}

/* NVKMS reported a change of this socket, and not because of our own mode set. */
static inline void plug_told(plug_state *p, int i, plug_ms now)
{
    if (i < 0 || i >= PLUG_MAX) return;
    if (now - p->reported >= PLUG_CALM) p->reports = 0;
    p->reported = now;
    if (p->reports >= PLUG_REPORTS) return;
    p->reports++;
    p->tries[i] = 0;
    if (i == p->lit) p->again = 1;
}

/* One look at all sockets. The monitor to light now, or -1. */
static inline int plug_look(plug_state *p, const unsigned char *there, int n, plug_ms now)
{
    const int early = p->hold && now < p->next;
    int i;
    p->late = 0;
    if (n > PLUG_MAX) n = PLUG_MAX;
    for (i = 0; i < n; i++) if (!there[i]) p->tries[i] = 0;
    if (p->lit >= 0) {
        if (p->lit >= n || !there[p->lit]) { p->gone = 1; p->again = 0; }
        else if (!p->gone && !p->again) return -1;                      /* all is well: a second monitor stays dark */
        else if (p->tries[p->lit] < PLUG_TRIES) { p->late = early; return early ? -1 : p->lit; }
        else if (!p->gone) { p->again = 0; return -1; }                 /* it may well show its picture: nothing else takes its place */
    }
    for (i = 0; i < n; i++) if (there[i] && i != p->lit && p->tries[i] < PLUG_TRIES) { p->late = early; return early ? -1 : i; }
    return -1;
}

static inline void plug_tried(plug_state *p, int i, int ok, plug_ms now)
{
    if (i < 0 || i >= PLUG_MAX) return;
    if (!p->hold || now - p->tried >= PLUG_CALM) p->hold = PLUG_HOLD;
    else if ((p->hold *= 2) > PLUG_HOLD_MAX) p->hold = PLUG_HOLD_MAX;
    p->tried = now;
    p->next = now + p->hold;
    if (!ok) { p->tries[i]++; return; }
    p->lit = i;
    p->gone = p->again = 0;
    p->tries[i] = 0;
}

/* Reports come in bunches (a plug that goes in makes and breaks contact, a loose one never stops). events: how many there have been.
 * 0: none that nobody has looked after; -1: look now; else ms to wait before asking again. */
typedef struct { unsigned seen; int pending; plug_ms first, last; } plug_bunch;
static inline int plug_settle(plug_bunch *b, unsigned events, plug_ms now)
{
    if (events != b->seen) {
        if (!b->pending) b->first = now;
        b->pending = 1;
        b->seen = events;
        b->last = now;
    }
    if (!b->pending) return 0;
    if (now - b->last >= PLUG_QUIET || now - b->first >= PLUG_PATIENCE) { b->pending = 0; return -1; }
    {
        const plug_ms a = PLUG_QUIET - (now - b->last), c = PLUG_PATIENCE - (now - b->first);
        return (int)(a < c ? a : c);
    }
}

/* Where a picture of sw x sh goes on a monitor of mw x mh that has no mode of its size: as large as fits, in proportion, in the middle. */
typedef struct { unsigned x, y, w, h; } plug_rect;
static inline plug_rect plug_fit(unsigned sw, unsigned sh, unsigned mw, unsigned mh)
{
    plug_rect r = { 0, 0, mw, mh };
    if (!sw || !sh) return r;
    if ((unsigned long long)sw * mh > (unsigned long long)sh * mw) r.h = (unsigned)((unsigned long long)sh * mw / sw) & ~1u;
    else r.w = (unsigned)((unsigned long long)sw * mh / sh) & ~1u;
    if (r.w < 2) r.w = mw;
    if (r.h < 2) r.h = mh;
    r.x = (mw - r.w) / 2;
    r.y = (mh - r.h) / 2;
    return r;
}

/* The size and rate somebody chose for a monitor, told by its EDID's sum: when it is back after another one it gets them again. The one not used for longest makes room. */
enum { PLUG_CHOICES = 8 };
typedef struct { unsigned sum, w, h, mhz, used; } plug_choice;
static inline const plug_choice *plug_recall(plug_choice *c, unsigned sum, unsigned *clock)
{
    int i;
    for (i = 0; sum && i < PLUG_CHOICES; i++) if (c[i].sum == sum) { c[i].used = ++*clock; return &c[i]; }
    return (const plug_choice *)0;
}
static inline void plug_remember(plug_choice *c, unsigned sum, unsigned w, unsigned h, unsigned mhz, unsigned *clock)
{
    int i, to = 0;
    if (!sum) return;
    for (i = 0; i < PLUG_CHOICES; i++) {
        if (c[i].sum == sum) { to = i; break; }
        if (c[i].used < c[to].used) to = i;
    }
    c[to].sum = sum; c[to].w = w; c[to].h = h; c[to].mhz = mhz; c[to].used = ++*clock;
}

/* A mode fits a surface of at most cap bytes: bytes per row, or 0. */
static inline unsigned plug_pitch(unsigned width, unsigned height, unsigned align, unsigned long long cap)
{
    const unsigned pitch = align ? (width * 4 + align - 1) / align * align : width * 4;
    return width && height && width <= 16384 && height <= 16384 && (unsigned long long)pitch * height <= cap ? pitch : 0;
}
#endif
