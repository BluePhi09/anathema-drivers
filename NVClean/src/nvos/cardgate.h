/* cardgate.h: who may call into the resource manager, over a system sleep that keeps it (nvc_sleep=2, pm.c). While the gate is shut, everybody who
 * comes waits before his call and nobody is inside one; a card that did not come back lets everybody through with "no". No kernel and no NVIDIA
 * headers: tools/gatecheck.c runs it with threads.
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_CARDGATE_H
#define NVCLEAN_CARDGATE_H

enum { NVC_GATE_OPEN, NVC_GATE_SHUT, NVC_GATE_LOST /* for the rest of this start */ };
struct nvc_gate { volatile int state; volatile int inside; };

/* 1: go on, nvc_gate_leave follows. 0: no call: the card is lost, or the gate is shut and the caller can't wait. Never twice by one
 * thread: the second would wait for a gate that waits for the first. Counted before the look, so that the one who shuts it can't miss anybody. */
static inline int nvc_gate_enter(struct nvc_gate *g, int wait, void (*nap)(unsigned ms))
{
    for (;;) {
        int s;
        __atomic_add_fetch(&g->inside, 1, __ATOMIC_SEQ_CST);
        s = __atomic_load_n(&g->state, __ATOMIC_SEQ_CST);
        if (__builtin_expect(s == NVC_GATE_OPEN, 1)) return 1;
        __atomic_sub_fetch(&g->inside, 1, __ATOMIC_SEQ_CST);
        if (s == NVC_GATE_LOST || !wait) return 0;
        nap(10);
    }
}

static inline void nvc_gate_leave(struct nvc_gate *g) { __atomic_sub_fetch(&g->inside, 1, __ATOMIC_SEQ_CST); }

/* 1: shut and nobody is inside. 0: somebody still is after limit_ms (a call that hangs); the gate stays shut. */
static inline int nvc_gate_shut(struct nvc_gate *g, unsigned limit_ms, void (*nap)(unsigned ms))
{
    unsigned ms = 0;
    int open = NVC_GATE_OPEN;
    __atomic_compare_exchange_n(&g->state, &open, NVC_GATE_SHUT, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    for (;; ms++) {
        /* one that comes now is counted for a moment and goes again: only "nobody" counts */
        if (!__atomic_load_n(&g->inside, __ATOMIC_SEQ_CST)) return 1;
        if (ms >= limit_ms) return 0;
        nap(1);
    }
}

static inline void nvc_gate_set(struct nvc_gate *g, int state) { __atomic_store_n(&g->state, state, __ATOMIC_SEQ_CST); }
static inline int nvc_gate_is(struct nvc_gate *g) { return __atomic_load_n(&g->state, __ATOMIC_SEQ_CST); }

#endif
