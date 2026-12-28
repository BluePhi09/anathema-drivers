/* heads.h: which of the card's heads shows which monitor (kms.c, tools/headscheck.c). A monitor's mask says which heads can drive its socket.
 * SPDX-License-Identifier: MIT */
#ifndef NVC_HEADS_H
#define NVC_HEADS_H

/* How many of n monitors can be lit at once on the free heads. */
static inline int heads_fit(const unsigned *mask, int n, unsigned free)
{
    int best, b;
    if (n <= 0 || !free) return 0;
    best = heads_fit(mask + 1, n - 1, free);
    for (b = 0; b < 32; b++) if (mask[0] & free & 1u << b) {
        const int v = 1 + heads_fit(mask + 1, n - 1, free & ~(1u << b));
        if (v > best) best = v;
    }
    return best;
}

/* The head for one monitor: the one that leaves most of the others (n, not lit yet) a head of theirs. Of equal ones the one it has now
 * (now, -1: none), then the lowest: for a monitor alone that is the lowest it can have. -1: all of its heads are taken. */
static inline int heads_pick(unsigned mask, unsigned free, int now, const unsigned *others, int n)
{
    int at = -1, most = -1, b;
    for (b = 0; b < 32; b++) if (mask & free & 1u << b) {
        const int v = heads_fit(others, n, free & ~(1u << b));
        if (v > most || (v == most && b == now)) { most = v; at = b; }
    }
    return at;
}

#endif
