// accelstate.h: may this start draw the desktop on the card? Kept from start to start (persist.cpp, nvclean.accel), so that a card,
// a Vulkan driver or a Metal layer that fails costs two bad starts at most and never a loop:
//
//   a start that hung or was reset within half an hour of pictures      -> the next one is plain, the one after tries once more
//   a start that ended in order after some minutes of pictures          -> good
//   one that ended in order before that (shut down at the login)        -> no verdict, the next one tries as this one did
//   a start in which acceleration failed and was switched off by itself -> the next one tries once more
//   the card stopped answering under the desktop (cardlost.h): the PC is
//   started again by the driver, however long it had run                -> the next one is plain and says why, the one after tries once more
//   the same before the first picture, or twice within a day            -> off, until the user turns it on again
//   the second bad one in a row                                         -> off, until the driver is another build, the card another one or the
//                                                                          file is deleted (the companion app's "Try again")
//   the card itself did not finish starting, twice in a row             -> it is not even started any more: nobody waits at every start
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

enum AccelState { kAccelNew, kAccelTrying, kAccelGood, kAccelFailed, kAccelRest, kAccelOff, kAccelEnded, kAccelLost, kAccelGone, kAccelStates };
static const char *const kAccelName[kAccelStates] = { "new", "trying", "good", "failed", "rest", "off", "ended", "lost", "gone" };
struct AccelRecord {
    AccelState state = kAccelNew;
    uint32_t bad = 0;
    uint32_t hung = 0;      // starts in a row in which the card did not finish starting: the time limit, or the machine stopped
    bool late = false;  // the last one ran into the time limit
    uint32_t lostAt = 0;    // when the card was last lost under the desktop (accelLost), 0: never
    bool lostOff = false;   // off because of that: not even another build of the driver tries it by itself
};
static const uint32_t kAccelBadMax = 2;

static inline AccelState accelStateOf(const char *name)
{
    for (int i = 0; i < kAccelStates; i++) if (!strcmp(name, kAccelName[i])) return (AccelState)i;
    return kAccelNew;
}

// The card's own start, whoever draws the desktop. Before accelAtStart. died: the machine stopped while the card was being started.
// kCardShort: the last one ran into the time limit, which gives the slowest machine many times what it needs; this one gets less.
enum AccelCard { kCardStart, kCardShort, kCardLeave };
static const uint32_t kAccelHungMax = 2;
static const uint32_t kAccelShortS = 40;        // the slowest start of 64 on real cards took 13 s
static inline AccelCard accelCardAtStart(AccelRecord &r, bool same, bool force, bool died)
{
    if (!same || force) r = {};
    const bool late = r.late;
    r.late = false;
    if (died && !late && r.hung < kAccelHungMax) r.hung++;      // a late start that was then reset is one, not two
    if (r.hung >= kAccelHungMax) { r.state = kAccelOff; return kCardLeave; }
    return late ? kCardShort : kCardStart;
}
// True when the record has changed.
static inline bool accelCardOver(AccelRecord &r, bool late)
{
    if (late) { r.late = true; if (r.hung < kAccelHungMax) r.hung++; return true; }
    const bool was = r.hung != 0;
    r.hung = 0;
    return was;
}

// At a start, with the record the last one left: true when acceleration may be tried. r is what to write before it is.
static inline bool accelAtStart(AccelRecord &r, bool same, bool force)
{
    if (!same || force) r = {};
    if (r.state == kAccelTrying) {                      // it never got to a working desktop, nor to switching itself off
        r.bad++;
        r.state = r.bad >= kAccelBadMax ? kAccelOff : kAccelRest;
        return false;
    }
    if (r.state == kAccelLost) { r.state = kAccelGone; return false; }      // counted when it was lost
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
// The card is gone from under the desktop, and only a new start brings it back, if anything does. shown: this start had shown pictures by then.
// now: seconds since 1970. Never a loop: lost before the first picture, or for the second time within a day, whatever was good in between, it
// stays off until the user turns it on again, over updates of the driver, too. A clock that went back counts as the same day.
static const uint32_t kAccelLostAgainS = 86400;
static inline void accelLost(AccelRecord &r, uint32_t now, bool shown)
{
    if (!now) now = 1;
    const bool again = r.lostAt && (now < r.lostAt || now - r.lostAt < kAccelLostAgainS);
    if (r.state != kAccelFailed && r.state != kAccelOff) r.bad++;       // else accelFailed has counted this start already
    r.lostAt = now;
    r.lostOff = !shown || again || r.bad >= kAccelBadMax;
    if (r.lostOff) r.bad = kAccelBadMax;
    r.state = r.lostOff ? kAccelOff : kAccelLost;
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
// From WindowServer's opening the display pipe to its first picture. Seen: 9 s on an RTX 3070, up to 19 s on a busy machine with a CPU for a card.
static const uint64_t kAccelFirstPictureNs = 45000000000ULL;
// A PC with a slow disk needs longer for it, and its card is not to blame: with 150 reads a second WindowServer opened the display after 307 s and
// had drawn nothing 48 s later. How slow it is shows in the time macOS took to the first WindowServer's open; half as long again is given, five
// minutes at most.
static inline uint64_t accelPictureLimitNs(uint64_t firstOpenNs)
{
    const uint64_t half = firstOpenNs / 2, most = 300000000000ULL;
    return half <= kAccelFirstPictureNs ? kAccelFirstPictureNs : half < most ? half : most;
}
// From its first picture, which is the login screen's: long enough to say something when WindowServer then ends in order, and
// long enough to say it while it still runs.
static const uint64_t kAccelSomeNs = 180000000000ULL;
// While WindowServer has a pipe and no picture came through it: does it draw into the lit surface itself? Then the desktop is there, by the
// processor, and nothing is wrong. It opens a pipe in any case, also where the shared cache or com.apple.CoreDisplay.plist make it
// draw that way. A quarter of the points looked at must have changed, for the
// kernel's own mouse pointer changes some as well, and to more than one colour: a screen that was only cleared shows nothing.
static inline bool accelDrawnPlain(const uint32_t *before, const uint32_t *now, uint32_t points)
{
    uint32_t n = 0, other = 0, first = 0;
    for (uint32_t i = 0; i < points; i++) {
        if (before[i] == now[i]) continue;
        if (!n++) first = now[i];
        other += now[i] != first;
    }
    return n * 4 >= points && other * 8 >= n;
}
static const uint64_t kAccelGoodNs = 1800000000000ULL;
static const uint64_t kAccelNoPipeNs = 60000000000ULL;          // WindowServer has opened no pipe by then: it draws without the card
#endif
