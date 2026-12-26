// SPDX-License-Identifier: MIT
// A PCI card that lost its power for a moment (a slot switched off and on, a card that fell off the bus and was reset) comes
// back with an empty configuration space: no addresses, memory and bus mastering off, no message interrupt. Seen in macOS
// 27.3 with QEMU's RTL8168: command 0x406 before, 0 after; BAR2 0x81100004 before, 4 after; the message interrupt's address
// gone. macOS writes it back only after sleep, so every register reads all ones for ever and the driver waits in vain.
//
// anaPCIBack(), once a second from the driver's timer, in the work loop and never while the machine goes to sleep or wakes
// (macOS uses the same store then; anaPCIBackForget() in the driver's own sleep and wake code makes the next call save again):
//   the card runs       keeps the configuration space with the family's own saveDeviceState(), once
//   it does not run     the same card with an empty address: restoreDeviceState(). true = its registers are back. Bus
//                       mastering is off then: the card's set-up switches it on when the rings are in (pci_quiet.h).
// Another card in the slot (other ids) never gets the old one's values, and one that does not take them counts as gone.
#pragma once
#include "pci_quiet.h"

struct AnaPCIBack {
	uint32_t id, subsystem, address;    // as read while the card ran
	uint8_t bar;                        // where its registers' address is in the configuration space
	bool saved;
};

static inline void anaPCIBackForget(AnaPCIBack *b) { b->saved = false; }

static inline bool anaPCIBackSame(const AnaPCIBack *b, IOPCIDevice *pci)
{
	return pci->configRead32(kIOPCIConfigVendorID) == b->id && pci->configRead32(kIOPCIConfigSubSystemVendorID) == b->subsystem;
}

static inline bool anaPCIBack(AnaPCIBack *b, IOPCIDevice *pci, uint8_t bar, bool runs)
{
	if (runs) {
		if (b->saved) return false;
		b->bar = bar;
		b->id = pci->configRead32(kIOPCIConfigVendorID);
		b->subsystem = pci->configRead32(kIOPCIConfigSubSystemVendorID);
		b->address = pci->configRead32(bar);
		if (!(b->address & ~0xfu) || b->address == 0xffffffff) return false;
		// asked again afterwards: a card that went away in between left all ones in the copy
		b->saved = pci->saveDeviceState() == kIOReturnSuccess && anaPCIBackSame(b, pci) && pci->configRead32(bar) == b->address;
		return false;
	}
	if (!b->saved || !anaPCIBackSame(b, pci) || (pci->configRead32(b->bar) & ~0xfu)) return false;
	if (pci->restoreDeviceState() != kIOReturnSuccess) return false;
	anaPCIMaster(pci, false);
	if (!anaPCIBackSame(b, pci) || pci->configRead32(b->bar) != b->address) return false;
	pci->setMemoryEnable(true);     // whatever the copy says of it
	b->saved = false;       // macOS's store is used up; the running card fills it again
	return true;
}
