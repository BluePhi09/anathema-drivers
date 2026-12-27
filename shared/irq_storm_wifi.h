// SPDX-License-Identifier: MIT
// A card that interrupts without end, whatever its mask register says, keeps a processor busy: macOS takes every message,
// also those of a source that is switched off (disable() only keeps them from the driver). So for a few seconds the card is
// told not to send any (the enable bit of its message capability, in its configuration space) and the driver's timer looks
// at the rings every millisecond; then it may interrupt again, and if it still storms the same starts anew.
//
//   interrupt function   found = look at the rings; if (anaStormCount(&storm, now, count, found, pci, irq)) timer->setTimeoutMS(1);
//   timer function       next = anaStormTick(&storm, now, pci, irq) ? 1 : what it was; THEN look at the rings and clear what
//                        the card reports: a message it wanted to send before that is lost and does not come again
//   starting the card    anaStormOver() before the interrupt is needed
//   detaching            anaStormOver(&storm, pci, nullptr): the next driver finds the card as macOS set it up
// All in the work loop or while nothing of it runs; times in nanoseconds.
// (irq_storm.h is the network and sound drivers': its struct has the same name and other rules, never take both into one kext)
#pragma once
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>

// so many messages in a second beyond the pieces of work found. Not the messages alone: a fast link may well have more
enum { kAnaStormIrqs = 8000, kAnaStormSeconds = 5 };

struct AnaStorm {
	uint64_t burstAt, end;   // since when burst counts; until when the card is kept quiet, 0: it isn't
	uint32_t burst, times;
};

static inline void anaStormMessages(IOPCIDevice *pci, bool on)
{
	uint8_t at = 0;
	if (!pci->findPCICapability(kIOPCIMSICapability, &at) || !at) return;
	uint16_t control = pci->configRead16(at + 2);
	if (control == 0xffff || !!(control & 1) == on) return;   // gone: what comes back is set up by macOS
	if (!on)                                                   // without messages it would use its wire
		pci->configWrite16(kIOPCIConfigCommand, pci->configRead16(kIOPCIConfigCommand) | 0x400);
	pci->configWrite16(at + 2, on ? control | 1 : control & ~1);
}

static inline void anaStormOver(AnaStorm *s, IOPCIDevice *pci, IOInterruptEventSource *irq)
{
	if (!s->end) return;
	s->end = s->burstAt = 0;
	s->burst = 0;
	anaStormMessages(pci, true);
	if (irq) irq->enable();
}

// COUNT: macOS makes one call of the interrupts that came since the last one. FOUND: frames and reports that were there.
// True: a storm began just now
static inline bool anaStormCount(AnaStorm *s, uint64_t now, int count, uint32_t found, IOPCIDevice *pci, IOInterruptEventSource *irq)
{
	if (now - s->burstAt >= 1000000000ull) {
		s->burstAt = now;
		s->burst = 0;
	}
	uint32_t came = count > 0 ? (uint32_t)count : 1;
	s->burst += came > found ? came - found : 0;
	if (s->burst <= kAnaStormIrqs || s->end || !irq) return false;
	s->end = now + kAnaStormSeconds * 1000000000ull;
	s->times++;
	irq->disable();
	anaStormMessages(pci, false);
	return true;
}

// true: still kept quiet, look again in a millisecond
static inline bool anaStormTick(AnaStorm *s, uint64_t now, IOPCIDevice *pci, IOInterruptEventSource *irq)
{
	if (s->end && now >= s->end) anaStormOver(s, pci, irq);
	return s->end != 0;
}
