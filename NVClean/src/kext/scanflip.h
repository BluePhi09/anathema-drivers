// scanflip.h: whether the display pipe (scanpipe.cpp) makes the next picture in the surface that is not shown and switches
// to it at the vertical blank. A switch that comes late, or is refused, holds that up for a rest; then it is tried again,
// after longer rests if it keeps happening. No IOKit here: tools/scancheck.cpp tests it on the build machine.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_SCANFLIP_H
#define NVCLEAN_SCANFLIP_H
#include <stdint.h>

static const uint64_t kFlipWaitNs = 100000000ULL;      // a switch that has not happened after this is late
static const uint64_t kFlipRestNs = 250000000ULL;      // the first rest; twice as long each time it happens again soon
static const uint64_t kFlipRestMaxNs = 30000000000ULL;
static const uint64_t kFlipSoonNs = 10000000000ULL;    // "soon" after the last rest
static const uint64_t kFlipLostNs = 2000000000ULL;     // a report that has not come after this never will

struct ScanFlip {
    bool on, resting;
    uint64_t since, until, rest, resumedAt;
    uint64_t late, refused, lost, resumed;             // since the start

    // pending: nvc_display_flip_pending. true: use the hidden surface. *forget: the last switch's report counts as lost.
    bool use(uint64_t now, int pending, bool *forget)
    {
        *forget = false;
        if (pending < 0) on = false;
        if (!on || !resting) return on;
        if (now < until || (pending && now - since < kFlipLostNs)) return false;
        if (pending) { *forget = true; lost++; }
        resting = false;
        resumedAt = now;
        resumed++;
        return true;
    }
    void hold(uint64_t now, bool wasRefused)
    {
        rest = resumed && now - resumedAt < kFlipSoonNs ? (rest * 2 < kFlipRestMaxNs ? rest * 2 : kFlipRestMaxNs) : kFlipRestNs;
        (wasRefused ? refused : late)++;
        resting = true;
        since = now;
        until = now + rest;
    }
};

#endif
