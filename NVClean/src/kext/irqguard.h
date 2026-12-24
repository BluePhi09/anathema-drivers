/* irqguard.h: when the card's interrupt is taken for stuck and left alone for a while. No IOKit here: tools/hostcheck.c tests it.
 *
 * A level-triggered line that the card keeps asserting while RM is not ready to clear it would run the interrupt thread
 * without pause. An MSI is one message for one event and cannot stay asserted, but RM clears everything pending in one
 * pass, so messages of events it has cleared already find nothing to do (one register read each). With thousands of
 * short jobs a second those are many, and they come among claimed ones: no reason to give up the interrupt.
 *
 * The pause is kept here as well as with IOInterruptEventSource::disable(): should a message still come meanwhile, it does
 * not reach RM. By IOPCIFamily's published source messages could go on coming after disable(); on an RTX 3070 none came in
 * ten such pauses (2026-12-24), so that is not shown to happen. The pause doubles while it goes on being stuck.
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_IRQGUARD_H
#define NVCLEAN_IRQGUARD_H
#include <stdint.h>

#define NVC_IRQ_LIMIT 2000u     /* unclaimed ones in one second */
#define NVC_IRQ_SHARE 16u       /* MSI: stuck only if fewer than one in so many is claimed */

struct nvc_irq_guard {
    uint64_t from, on_from;             /* this second began; on again since */
    uint32_t ours, not_ours;            /* claimed by RM or not, in this second */
    uint32_t all_ours, all_not_ours;    /* since the start */
    uint32_t pause_ms;                  /* the last pause, 0: none yet */
    int paused, busy_said;
};

enum { NVC_IRQ_FINE, NVC_IRQ_BUSY /* once: many unclaimed, but not stuck */, NVC_IRQ_STUCK /* a pause of pause_ms begins */, NVC_IRQ_PAUSED };

/* One interrupt: rm is RM's handler (1: it was the card's), clock gives ns. */
static inline int nvc_irq_message(struct nvc_irq_guard *g, int msi, int (*rm)(void), uint64_t (*clock)(void))
{
    uint64_t now;
    int ours;
    if (g->paused) return NVC_IRQ_PAUSED;
    ours = rm();
    now = clock();
    if (now - g->from >= 1000000000ull) { g->from = now; g->ours = g->not_ours = 0; }
    if (ours) { g->ours++; g->all_ours++; } else { g->not_ours++; g->all_not_ours++; }
    if (g->not_ours <= NVC_IRQ_LIMIT) return NVC_IRQ_FINE;
    if (msi && g->ours >= g->not_ours / NVC_IRQ_SHARE) {
        if (g->busy_said) return NVC_IRQ_FINE;
        g->busy_said = 1;
        return NVC_IRQ_BUSY;
    }
    if (!g->pause_ms || now - g->on_from >= 60000000000ull) g->pause_ms = 1000;
    else g->pause_ms = g->pause_ms >= 32000 ? 64000 : g->pause_ms * 2;
    g->paused = 1;
    return NVC_IRQ_STUCK;
}

/* The pause is over: 1, and the caller lets RM look once for what came meanwhile. */
static inline int nvc_irq_resume(struct nvc_irq_guard *g, uint64_t now)
{
    if (!g->paused) return 0;
    g->paused = 0;
    g->ours = g->not_ours = 0;
    g->from = g->on_from = now;
    return 1;
}
#endif
