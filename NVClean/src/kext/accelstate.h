// accelstate.h: may this start draw the desktop on the card? Kept from start to start (persist.cpp, nvclean.accel), so that a card,
// a Vulkan driver or a Metal layer that fails costs two bad starts at most and never a loop:
//
//   a start that hung or was reset within half an hour of pictures      -> the next one is plain, the one after tries once more
//   a start that ended in order after some minutes of pictures          -> good
//   one that ended in order before that (shut down at the login)        -> no verdict, the next one tries as this one did
//   a start in which acceleration failed and was switched off by itself -> the next one tries once more
//   the second bad one in a row                                         -> off, until the driver is another build or the file is deleted
//   a good one, without a failure after it                              -> all forgotten at the next start
//
// What it does not see: a machine that hangs only after more than half an hour. A hang cannot be told from a power cut, and somebody who
// always switches off at the plug must not lose the card for that.
// Header-only and without the kernel, so that tools/hostcheck runs the same code.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_ACCELSTATE_H
#define NVCLEAN_ACCELSTATE_H
#include <stdint.h>
#include <string.h>

enum AccelState { kAccelNew, kAccelTrying, kAccelGood, kAccelFailed, kAccelRest, kAccelOff, kAccelEnded, kAccelStates };
static const char *const kAccelName[kAccelStates] = { "new", "trying", "good", "failed", "rest", "off", "ended" };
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
    r.bad++;
    r.state = r.bad >= kAccelBadMax ? kAccelOff : kAccelFailed;
}
// The desktop has run a while. The bad ones before it are forgotten at the next start only (accelAtStart): one that is good for
// some minutes and then fails, start after start, would never be switched off otherwise.
static inline void accelGood(AccelRecord &r) { r.state = kAccelGood; }

// WindowServer is gone while the kernel is well (shut down, logged out, crashed: the last is accelServerGone's), or it is back:
// only a machine that stops while it draws on the card says something against the card.
// some: it has shown pictures for some minutes. That makes the start good, and it is a try again when WindowServer comes back.
static inline bool accelServerThere(AccelRecord &r, bool there, bool some)
{
    if (there ? r.state != kAccelEnded && r.state != kAccelGood : r.state != kAccelTrying) return false;
    r.state = there ? kAccelTrying : some ? kAccelGood : kAccelEnded;
    return true;
}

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
// From its first picture, which is the login screen's: long enough to say something when WindowServer then ends in order, and
// long enough to say it while it still runs.
static const uint64_t kAccelSomeNs = 180000000000ULL;
static const uint64_t kAccelGoodNs = 1800000000000ULL;
static const uint64_t kAccelNoPipeNs = 60000000000ULL;          // WindowServer has opened no pipe by then: it draws without the card
#endif
