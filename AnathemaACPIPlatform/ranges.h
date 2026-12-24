// Which addresses of a root bridge's window the PCI devices get. Plain C++, tested on the host (tests/ranges_test.cpp).
// Copyright Anathema.
#pragma once
#include <stdint.h>

struct AnRange { uint64_t start, end; };     // end is the last address in it

static inline void anSortRanges(AnRange *r, unsigned n) {
    for (unsigned i = 1; i < n; i++)
        for (unsigned k = i; k && r[k].start < r[k - 1].start; k--) { AnRange t = r[k]; r[k] = r[k - 1]; r[k - 1] = t; }
}

static inline void anPutRange(AnRange *out, unsigned max, unsigned *count, uint64_t start, uint64_t end) {
    if (*count < max) { out[*count].start = start; out[*count].end = end; }
    ++*count;
}

// Cuts `taken` (any order, overlaps allowed; it is sorted here) out of `window`. A piece left between two taken ranges
// that is smaller than `minGap` is not given out: what lies between the chipset's registers is the chipset's as well,
// whether the firmware lists it or not. Returns the number of pieces, the first `max` of them in `out`.
static inline unsigned anFreeRanges(AnRange window, AnRange *taken, unsigned n, uint64_t minGap, AnRange *out, unsigned max) {
    anSortRanges(taken, n);
    unsigned count = 0;
    uint64_t at = window.start;
    bool afterTaken = false;
    for (unsigned i = 0; i < n; i++) {
        if (taken[i].end < taken[i].start || taken[i].end < at) continue;
        if (taken[i].start > window.end) break;
        if (taken[i].start > at && (!afterTaken || taken[i].start - at >= minGap))
            anPutRange(out, max, &count, at, taken[i].start - 1);
        if (taken[i].end >= window.end) return count;
        at = taken[i].end + 1;
        afterTaken = true;
    }
    anPutRange(out, max, &count, at, window.end);
    return count;
}

// Adds the parts of `add` that lie in `window` to the `n` ranges in `r` and joins what overlaps or touches. Returns the
// number of ranges, sorted; more than `max`: there was no room, and `r` is of no use.
static inline unsigned anAddRanges(AnRange window, const AnRange *add, unsigned nadd, AnRange *r, unsigned n, unsigned max) {
    for (unsigned i = 0; i < nadd; i++) {
        uint64_t start = add[i].start > window.start ? add[i].start : window.start;
        uint64_t end = add[i].end < window.end ? add[i].end : window.end;
        if (add[i].end >= add[i].start && start <= end) anPutRange(r, max, &n, start, end);
    }
    if (n > max) return n;
    anSortRanges(r, n);
    unsigned count = 0;
    for (unsigned i = 0; i < n; i++) {
        if (count && (r[i].start <= r[count - 1].end || r[i].start - r[count - 1].end == 1)) {
            if (r[i].end > r[count - 1].end) r[count - 1].end = r[i].end;
        } else r[count++] = r[i];
    }
    return count;
}

static inline bool anInside(AnRange a, const AnRange *r, unsigned n) {
    for (unsigned i = 0; i < n; i++) if (a.start >= r[i].start && a.end <= r[i].end) return true;
    return false;
}

// The furthest a register block at `base` can reach: its size is a power of two and it lies at a multiple of it.
static inline uint64_t anFurthestEnd(uint64_t base) { return base + ((base & -base) - 1); }

// The size of a base address register's block from what the register reads after all ones were written to it, as
// IOPCIFamily computes it. 0: it cannot be told (a register that does not take the write, or an impossible answer).
static inline uint64_t anBarSize(uint64_t base, uint64_t readBack, bool io, bool is64) {
    uint64_t ones = is64 ? 0 : ~0ULL << 32;
    uint64_t mask = readBack & (io ? ~3ULL : ~15ULL);
    if (!mask) return 0;
    if (io && !(mask & 0xffff0000)) ones |= 0xffff0000;      // a device may leave out the upper half of a port address
    mask |= ones;
    uint64_t size = -mask;
    return mask == (base | ones) || (size & (size - 1)) || (base & (size - 1)) ? 0 : size;
}

// What to give out of `window`: what is free in it, and besides exactly what the firmware gave to a PCI device there
// (`assigned`), whatever the board's list says about it. If the pieces do not fit in `out` (or `useList` is false, see
// anListLeavesRoom) it is the whole window, as the firmware offers it: then no device loses its addresses.
static inline unsigned anUsableRanges(AnRange window, bool useList, AnRange *taken, unsigned ntaken, uint64_t minGap,
                                      const AnRange *assigned, unsigned nassigned, AnRange *out, unsigned max) {
    unsigned n = useList ? anFreeRanges(window, taken, ntaken, minGap, out, max) : max + 1;
    if (n <= max) n = anAddRanges(window, assigned, nassigned, out, n, max);
    if (n <= max) return n;
    out[0] = window;
    return 1;
}

// Is there room for a device between `low` and `high` (what IOPCIFamily uses) in what is free? A list that leaves none
// in any window describes the windows themselves and says nothing about what is in them.
static inline bool anListLeavesRoom(const AnRange *free, unsigned n, uint64_t low, uint64_t high) {
    for (unsigned i = 0; i < n; i++) if (free[i].end >= low && free[i].start <= high) return true;
    return false;
}
