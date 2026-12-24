// cardlost.h: the card stopped answering while the desktop was drawn on it. RM gives a card up for good when it reads as all ones ("GPU
// has fallen off the bus", Xid 79), and no program gets a device from it any more in this start: the picture would stand still for ever.
// One lost read is nothing (seen with an RTX 3070: the driver goes on), so the driver's own look asks three times, a second apart.
// Header-only and without the kernel, so that tools/accelstatecheck runs the same code.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_CARDLOST_H
#define NVCLEAN_CARDLOST_H
#include <stdint.h>

static const uint32_t kCardSilentLooks = 3;
static const uint64_t kCardLookNs = 1000000000ULL;
struct CardWatch {
    uint64_t next = 0;
    uint32_t silent = 0;
};
enum CardWord { kCardAnswers, kCardGivenUp, kCardSilent };
// rm: RM said it. look(): PMC_BOOT_0, called once a second at most.
template <class Look> static inline CardWord cardWatch(CardWatch &w, uint64_t now, bool rm, Look look)
{
    if (rm) return kCardGivenUp;
    if (now < w.next) return w.silent >= kCardSilentLooks ? kCardSilent : kCardAnswers;
    w.next = now + kCardLookNs;
    w.silent = look() == 0xffffffffu ? w.silent + 1 : 0;
    return w.silent >= kCardSilentLooks ? kCardSilent : kCardAnswers;
}

// A channel of WindowServer's died, the card is well: that process has no working device again, a new one gets one. The second time in
// one start the desktop goes on without the card.
enum ServerWord { kServerWell, kServerAgain, kServerPlain };
static inline ServerWord serverLost(uint32_t &times, int lostPid, int serverPid, int &endedPid)
{
    if (!lostPid || lostPid != serverPid || lostPid == endedPid) return kServerWell;
    endedPid = lostPid;
    return ++times >= 2 ? kServerPlain : kServerAgain;
}
#endif
