// SPDX-License-Identifier: MIT
// Driver and card lose each other in the receive ring when one word the card writes is wrong or written twice: a finished place
// still says "card's", so the driver waits there while the card goes on; or a place says "finished" too early, and the driver
// is ahead of the card. Both end only after a whole ring of frames (256), on a quiet network after minutes; no register
// shows it, and sending works. The sign: the place we wait at is the card's, and another one is finished. A healthy card
// fills the places in order, so that is never so for longer than a look takes; an idle ring is the card's all over.
// anaRxLook(), once a second in the work loop while the interface runs, looks at our own memory only:
//   kRxServe    the place we wait at has been finished for a second and nobody came: its interrupt was lost, serve the ring
//   kRxRestart  they lost each other: set the chip up again
// tests/rx_watch_test.cpp.
#pragma once
#include <stdint.h>

struct AnaRxWatch { uint32_t at; uint8_t was; };
enum { kRxFine, kRxServe, kRxRestart };

template <class F> static inline int anaRxLook(AnaRxWatch *w, uint32_t at, uint32_t places, F cards)
{
	int now = cards(at) ? kRxFine : kRxServe;
	for (uint32_t i = 0; !now && i < places; i++)
		if (!cards(i)) now = kRxRestart;
	bool twice = now && now == w->was && at == w->at;      // once may be the moment between two places
	w->at = at;
	w->was = (uint8_t)(twice ? kRxFine : now);
	return twice ? now : kRxFine;
}
