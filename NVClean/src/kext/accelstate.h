// accelstate.h: may this start draw the desktop on the card? Kept from start to start (persist.cpp, nvclean.accel), so that a card,
// a Vulkan driver or a Metal layer that fails costs two bad starts at most and never a loop:
//
//   a start that hung or was reset before the desktop had run a while   -> the next one is plain, the one after tries once more
//   a start in which acceleration failed and was switched off by itself -> the next one tries once more
//   the second bad one in a row                                         -> off, until the driver is another build or the file is deleted
//   a desktop that has run a while                                      -> all forgotten
//
// Header-only and without the kernel, so that tools/hostcheck runs the same code.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_ACCELSTATE_H
#define NVCLEAN_ACCELSTATE_H
#include <stdint.h>
#include <string.h>

enum AccelState { kAccelNew, kAccelTrying, kAccelGood, kAccelFailed, kAccelRest, kAccelOff, kAccelStates };
static const char *const kAccelName[kAccelStates] = { "new", "trying", "good", "failed", "rest", "off" };
struct AccelRecord { AccelState state; uint32_t bad; };
static const uint32_t kAccelBadMax = 2;

static inline AccelState accelStateOf(const char *name)
{
    for (int i = 0; i < kAccelStates; i++) if (!strcmp(name, kAccelName[i])) return (AccelState)i;
    return kAccelNew;
}

// At a start, with the record the last one left: true when acceleration may be tried. r is what to write before it is.
static inline bool accelAtStart(AccelRecord &r, bool sameBuild, bool force)
{
    if (!sameBuild || force) r = { kAccelNew, 0 };
    if (r.state == kAccelTrying) {                      // it never got to a working desktop, nor to switching itself off
        r.bad++;
        r.state = r.bad >= kAccelBadMax ? kAccelOff : kAccelRest;
        return false;
    }
    if (r.state == kAccelOff || r.bad >= kAccelBadMax) { r.state = kAccelOff; return false; }
    if (r.state == kAccelGood) r.bad = 0;
    r.state = kAccelTrying;
    return true;
}

// Acceleration failed in this start and the desktop goes on without it.
static inline void accelFailed(AccelRecord &r)
{
    if (r.state == kAccelGood) r.bad = 0;
    r.bad++;
    r.state = r.bad >= kAccelBadMax ? kAccelOff : kAccelFailed;
}
static inline void accelGood(AccelRecord &r) { r = { kAccelGood, 0 }; }

// WindowServer opened the display again: did the one before live so briefly that it must have crashed? The second such end in
// a row switches acceleration off for this start. (It also ends at a log out, which nobody does within these seconds twice.)
static const uint64_t kAccelShortLifeNs = 90000000000ULL;
static const uint32_t kAccelShortLives = 2;
static inline bool accelServerGone(uint32_t &shortLives, uint64_t lifeNs)
{
    shortLives = lifeNs < kAccelShortLifeNs ? shortLives + 1 : 0;
    return shortLives >= kAccelShortLives;
}
static const uint64_t kAccelFirstPictureNs = 25000000000ULL;    // from WindowServer's opening the display pipe to its first picture
static const uint64_t kAccelGoodNs = 30000000000ULL;            // from its first picture until the start counts as good
#endif
