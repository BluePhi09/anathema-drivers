/*
 * A card that interrupts 20 times a millisecond, whatever it is told, for a backend's own source on kit.h (shared/irq_storm.h).
 * macOS as it is: it takes every message the card sends, also when the driver switched its source off; only the enable bit
 * of the message capability ends that. What macOS had to take is counted.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
static int stormTest(const char *who, IOPCIDevice *pci, IOInterruptEventSource *irq, IOTimerEventSource *poller, AnaStorm *storm)
{
	enum { kCap = 0x50 };
	int bad = 0;
	unsigned long taken, looks, shut, gap, wait;
#define S(c, ...) do { if (!(c)) { bad++; printf("FAIL %s, storm: ", who); printf(__VA_ARGS__); putchar('\n'); } } while (0)
	pci->cfg[0x34] = kCap; pci->cfg[kCap] = kIOPCIMSICapability; pci->cfg[kCap + 1] = 0; pci->configWrite16(kCap + 2, 0x81);
	auto on = [&] { return pci->cfg[kCap + 2] & 1; };
	auto run = [&](unsigned ms, int perMs) {
		taken = looks = shut = gap = wait = 0;
		for (; ms; ms--) {
			kitNs += 1000000;
			if (perMs && on()) { taken += perMs; if (irq->on) irq->act(irq->owner, irq, perMs); }
			if (!on()) { shut++; S(pci->configRead16(kIOPCIConfigCommand) & 0x400, "no messages, and its wire is free to storm"); if (bad) return; }
			if (poller->due && poller->due <= kitNs) { poller->due = 0; looks++; wait = 0; poller->act(poller->owner, poller); }
			else if (!on() && ++wait > gap) gap = wait;
		}
	};
	poller->setTimeoutMS(5);
	run(10000, 5);
	S(!shut && irq->on && taken == 50000, "5000 interrupts a second are taken for a storm");
	run(20000, 20);
	S(taken < 45000, "macOS had to take %lu of 400000", taken);
	S(shut > 17000 && looks > shut * 9 / 10, "looked at the rings %lu times in %lu quiet ms", looks, shut);
	S(gap <= 2, "nobody looked at the rings for %lu quiet ms", gap);
	run(6000, 0);
	S(on() && irq->on, "no interrupts any more after the storm");
	run(1000, 1);
	S(taken == 1000 && looks < 220, "after the storm: %lu taken, %lu looks", taken, looks);
	/* the driver goes in the middle of one */
	run(1000, 20);
	S(!on(), "not quiet in a storm");
	anaStormOver(storm, pci, nullptr);
	S(on(), "the next driver would get no message");
	irq->on = true;
	/* the card goes in the middle of one: nothing is written to what isn't there */
	run(1000, 20);
	uint8_t was[4]; memcpy(was, pci->cfg + kCap, 4);
	pci->configWrite16(kCap + 2, 0xffff);
	anaStormMessages(pci, false);
	S(pci->configRead16(kCap + 2) == 0xffff, "wrote to a card that is gone");
	kitNs += 6000000000ull;
	poller->act(poller->owner, poller);
	S(pci->configRead16(kCap + 2) == 0xffff, "wrote to a card that is gone");
	S(irq->on && !storm->end, "the storm of a card that is gone goes on");
#undef S
	return bad;
}
