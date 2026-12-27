/* plug.h: which monitor to light, from what the sockets say (kms.c; host test tools/plugcheck.c). No I/O here.
 *
 * Started without a monitor the driver shows its pictures to nobody ("dark": a surface in video memory, no head). The first monitor in any
 * socket is lit. One that was lit and went away (unplugged, or DisplayPort's switched off) has to be lit again when it is back: its link
 * was forgotten with it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_PLUG_H
#define NVCLEAN_PLUG_H

enum { PLUG_MAX = 16, PLUG_TRIES = 5 };

typedef struct {
    int lit;                            /* the one shown, -1: none (dark) */
    int gone;                           /* the lit one has been away since */
    unsigned char tries[PLUG_MAX];      /* in vain since it was connected: a monitor that nothing suits is left alone until it is plugged in again */
} plug_state;

static inline void plug_init(plug_state *p, int lit)
{
    int i;
    p->lit = lit;
    p->gone = 0;
    for (i = 0; i < PLUG_MAX; i++) p->tries[i] = 0;
}

/* One look at all sockets. The monitor to light now, or -1. */
static inline int plug_look(plug_state *p, const unsigned char *there, int n)
{
    int i;
    if (n > PLUG_MAX) n = PLUG_MAX;
    for (i = 0; i < n; i++) if (!there[i]) p->tries[i] = 0;
    if (p->lit >= 0) {
        if (p->lit >= n || !there[p->lit]) p->gone = 1;
        else if (!p->gone) return -1;                                   /* all is well: a second monitor stays dark */
        else if (p->tries[p->lit] < PLUG_TRIES) return p->lit;
    }
    for (i = 0; i < n; i++) if (there[i] && i != p->lit && p->tries[i] < PLUG_TRIES) return i;
    return -1;
}

static inline void plug_tried(plug_state *p, int i, int ok)
{
    if (i < 0 || i >= PLUG_MAX) return;
    if (!ok) { p->tries[i]++; return; }
    p->lit = i;
    p->gone = 0;
    p->tries[i] = 0;
}

/* A mode fits a surface of at most cap bytes: bytes per row, or 0. */
static inline unsigned plug_pitch(unsigned width, unsigned height, unsigned align, unsigned long long cap)
{
    const unsigned pitch = align ? (width * 4 + align - 1) / align * align : width * 4;
    return width && height && width <= 16384 && height <= 16384 && (unsigned long long)pitch * height <= cap ? pitch : 0;
}
#endif
