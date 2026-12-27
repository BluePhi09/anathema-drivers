// SPDX-License-Identifier: MIT
// When may a PCI card start transfers of its own? One rule for all our drivers:
//   start()             off. The card may still hold the ring addresses of whoever had it last (the firmware's network
//                       boot, another system before a warm restart), and it reads, or with a receive ring writes, there
//                       as soon as it may. Seen on an RTL8111G behind an IOMMU; without one nobody notices.
//   setting the card up reset, our ring addresses in, then anaPCIMaster(). Before interrupts are asked for: MSI is a
//                       transfer too.
//   the interrupt       registered (filterInterruptEventSource) only after the chip's first reset, then anaPCIQuiet() again:
//                       macOS 27.3 switches bus mastering on by itself for a message interrupt, whatever we set before
//                       (command 0x2 before the call, 0x406 after it). Realtek's chips keep the ring addresses over a
//                       reset, so there ours go in first.
//   stopping it         transmit and receive off, reset, then anaPCIQuiet(). Interface down, sleep, stop(), and
//                       anaNetShutdown() for shutdown and restart, where stop() isn't called.
//   unloading           the same, then anaPCIOff() after the interrupt source is gone.
// docs/kext-citizenship.md.
#pragma once
#include <IOKit/IOMessage.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>

// A card that is taken out of its slot in order: macOS ends its device first, and only when the driver has left, seconds later,
// does the slot lose power. Until then the card is there and may write to memory, but IOPCIDevice no longer lets its driver
// at the configuration space: reads give ones, writes are dropped (IOPCIFamily, configAccess()). Bus mastering stayed on while
// the driver freed its rings, and no card ever confirmed that it was off. The form with an address asks the bridge, which
// still reaches the card; one that is really gone or hung answers ones there too.
static inline uint16_t anaPCIRead16(IOPCIDevice *pci, uint8_t reg)
{
	return pci->isInactive() ? pci->configRead16(pci->space, reg) : pci->configRead16(reg);
}

static inline void anaPCICommand(IOPCIDevice *pci, uint16_t command)
{
	if (pci->isInactive()) pci->configWrite16(pci->space, kIOPCIConfigCommand, command);
	else pci->configWrite16(kIOPCIConfigCommand, command);
}

static inline void anaPCIMaster(IOPCIDevice *pci, bool on)
{
	if (!pci) return;
	if (!pci->isInactive()) {
		pci->setBusMasterEnable(on);
	} else if (!on) {                                  // (never on again: nobody would switch it off)
		const uint16_t is = anaPCIRead16(pci, kIOPCIConfigCommand);
		anaPCICommand(pci, is == 0xffff ? 2 : is & ~4);  // registers stay: the driver still stops the chip with them
	}
	(void)anaPCIRead16(pci, kIOPCIConfigCommand);      // the write has reached the card once this is answered
}

// "Stop" on the chip is a request, and a start() that failed half way never made it; a card that goes on writing writes
// into memory that belongs to somebody else by then. In stop(): while the device is still open, before memory is freed.
static inline void anaPCIQuiet(IOPCIDevice *pci) { anaPCIMaster(pci, false); }

// The last word to a card at unload, once its interrupt source is off the work loop and before its memory is freed. With a
// message interrupt's source macOS switches the messages off and the card's wire on, and nobody answers there: a card that
// goes on interrupting keeps a processor busy. So no wire, no bus mastering, no registers. Not made from what the card
// answers, which may be nonsense by now; the next start switches on what it needs.
// False: the card doesn't confirm it (all ones, zeros, nonsense). It may still write to memory it was told about, which must
// not be given back then: received frames ended up in page tables. (A card without a wire may leave bit 10 at 0.)
static inline bool anaPCIOff(IOPCIDevice *pci)
{
	anaPCICommand(pci, 0x400);
	const uint16_t is = anaPCIRead16(pci, kIOPCIConfigCommand), id = anaPCIRead16(pci, kIOPCIConfigVendorID);
	return !(is & ~0x400) && id && id != 0xffff;
}

// A network driver's systemWillShutdown(): the interface goes down as for "ifconfig down".
template <class T> static inline void anaNetShutdown(T *driver, IOWorkLoop *workLoop, IOOptionBits specifier)
{
	if (!workLoop || (specifier != kIOMessageSystemWillPowerOff && specifier != kIOMessageSystemWillRestart)) return;
	workLoop->runAction([](OSObject *, void *d, void *, void *, void *) -> IOReturn { return ((T *)d)->disable(NULL); },
	    driver, driver);
}
