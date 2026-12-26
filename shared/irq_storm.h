// SPDX-License-Identifier: MIT
// A card that sends interrupt messages without end. The chip's own mask doesn't help (the message didn't ask it), and
// macOS has no brake: at 20000 a second a card in QEMU kept 1.3 processors busy for as long as it lasted.
//   the filter      anaCame() for every interrupt that is ours or may be
//   the work loop   anaStorm() with whether there was anything to do. True: more in a second than a healthy card sends, or
//                   thousands for nothing. Then the messages go off (anaPCIMute), anaRest() of net_card.h says for how long
//                   (1 to 16 s), and the timer looks at the rings every ANA_POLL_MS meanwhile, so the network goes on.
//   after the rest  anaPCIMute(off) and anaStormFrom(): the next second counts afresh.
// Intel's chips are told to send at most 8000 a second, so ANA_STORM_ALL never meets a healthy one at full load.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>

#define ANA_STORM_ALL  12000	// a second, whatever they brought; 0 for a card without a limit of its own
#define ANA_STORM_IDLE 4000	// a second, in looks that found nothing

struct AnaStorm {
	volatile uint32_t came;     // written by the filters only
	uint32_t seen, all, idle;   // by the work loop only
	uint64_t since;
};

static inline uint64_t anaNow() { uint64_t t, ns; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns); return ns; }
static inline void anaCame(AnaStorm *s) { __sync_fetch_and_add(&s->came, 1); }
static inline void anaStormFrom(AnaStorm *s) { s->seen = s->came; s->all = s->idle = 0; s->since = anaNow(); }

static inline bool anaStorm(AnaStorm *s, bool worked, uint32_t most = ANA_STORM_ALL)
{
	uint32_t n = s->came - s->seen;
	s->seen += n;
	s->all += n;
	if (!worked) s->idle += n;
	if ((!most || s->all < most) && s->idle < ANA_STORM_IDLE) return false;
	uint64_t from = s->since;
	anaStormFrom(s);
	return s->since - from < 1000000000ull;     // else it took its time, and that is no storm
}

// Message interrupts off and on at the card's PCI side: the mask of MSI-X or MSI where there is one (the card then keeps what
// it wanted to say), else MSI off with the wired line shut, or the card would use that. Nothing is written after an odd answer.
// `kept`: MSI's control word from before. A card with neither says nothing here: it has a line, IOKit's disable() does it.
static inline void anaPCIMute(IOPCIDevice *pci, bool mute, uint16_t *kept)
{
	UInt8 at = 0;
	bool x = pci->findPCICapability(kIOPCIMSIXCapability, &at) && (pci->configRead16(at + 2) & 0x8000);
	if (!x && !pci->findPCICapability(kIOPCIMSICapability, &at)) return;
	uint16_t c = pci->configRead16(at + 2);
	if (c == 0xffff || c != pci->configRead16(at + 2)) return;
	if (x) {
		pci->configWrite16(at + 2, mute ? c | 0x4000 : c & ~0x4000);
	} else if (c & 0x100) {
		uint8_t mask = at + (c & 0x80 ? 16 : 12);
		uint32_t m = pci->configRead32(mask);
		pci->configWrite32(mask, mute ? m | 1 : m & ~1u);
	} else if (mute) {
		if (!(c & 1)) return;
		*kept = c;
		pci->configWrite16(kIOPCIConfigCommand, pci->configRead16(kIOPCIConfigCommand) | 0x400);
		pci->configWrite16(at + 2, c & ~1);
	} else if (*kept & 1) {
		pci->configWrite16(at + 2, *kept);
		*kept = 0;
	}
	(void)pci->configRead16(at + 2);            // the write has reached the card once this is answered
}
