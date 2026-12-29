/*
 * card_back.h: a card whose slot lost its power for a moment comes back with an empty configuration space (shared/pci_back.h):
 * without its addresses every register reads all ones, and no reset of ours reaches it. So powerOn() keeps the configuration
 * whenever a start went well, and writes it back before the next one if it is gone. Behind the StartGate: never while the
 * machine sleeps. macOS may have moved the card since (waking, a dock): then the old address is not written.
 * A copy hangs on the PCI device, which stays while the driver is unloaded: a card that lost its power, and whose driver was
 * then taken out and loaded again by hand, has the configuration before the new driver looks at its first register (found()).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include "../../../shared/pci_back.h"

class CardBack {
	AnaPCIBack kept = {};
	uint8_t bar = 0;

	/* the first memory window: 0 everywhere but on Realtek's cards, where 0 is an I/O window and the registers are in 2 */
	static uint8_t window(IOPCIDevice *pci)
	{
		for (uint8_t r = kIOPCIConfigBaseAddress0; r <= kIOPCIConfigBaseAddress4; r += 4) {
			uint32_t v = pci->configRead32(r);
			if (!(v & 1) && (v & ~0xfu))
				return r;
		}
		return 0;
	}
	bool sameplace(IOPCIDevice *pci) const
	{
		IODeviceMemory *m = pci->getDeviceMemoryWithRegister(bar);
		return m && (uint32_t)m->getPhysicalAddress() == (kept.address & ~0xfu);
	}
	static constexpr const char *kKept = "AnathemaWiFi-configuration";
public:
	/* before a driver is made for PCI: true: the driver before it left a copy, the card had lost it, it is written back */
	static bool found(IOPCIDevice *pci)
	{
		CardBack b;
		OSObject *o = pci->copyProperty(kKept);
		OSData *d = OSDynamicCast(OSData, o);
		if (d && d->getLength() == sizeof b.kept)       /* another version's may be longer */
			memcpy(&b.kept, d->getBytesNoCopy(), sizeof b.kept);
		OSSafeReleaseNULL(o);
		b.bar = b.kept.bar;
		if (!b.restore(pci))
			return false;
		IOLog("AnathemaWiFi: the card had lost its power before this driver came: its configuration is written back\n");
		return true;
	}
	/* true: it was gone and is written back */
	bool restore(IOPCIDevice *pci) { return kept.saved && sameplace(pci) && anaPCIBack(&kept, pci, bar, false); }
	void keep(IOPCIDevice *pci)
	{
		anaPCIBackForget(&kept);
		if ((bar = window(pci)))
			anaPCIBack(&kept, pci, bar, true);
		if (kept.saved)
			pci->setProperty(kKept, &kept, sizeof kept);
		else
			pci->removeProperty(kKept);
	}
	template <class Start> int start(IOPCIDevice *pci, Start go)
	{
		if (restore(pci))
			IOLog("AnathemaWiFi: the card had lost its power: its configuration is written back\n");
		int r = go();
		if (!r)
			keep(pci);
		return r;
	}
};
