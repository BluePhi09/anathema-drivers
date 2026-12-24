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
// docs/kext-citizenship.md.
#pragma once
#include <IOKit/IOMessage.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>

static inline void anaPCIMaster(IOPCIDevice *pci, bool on)
{
	if (!pci) return;
	pci->setBusMasterEnable(on);
	(void)pci->configRead16(kIOPCIConfigCommand);      // the write has reached the card once this is answered
}

// "Stop" on the chip is a request, and a start() that failed half way never made it; a card that goes on writing writes
// into memory that belongs to somebody else by then. In stop(): while the device is still open, before memory is freed.
static inline void anaPCIQuiet(IOPCIDevice *pci) { anaPCIMaster(pci, false); }

// A network driver's systemWillShutdown(): the interface goes down as for "ifconfig down".
template <class T> static inline void anaNetShutdown(T *driver, IOWorkLoop *workLoop, IOOptionBits specifier)
{
	if (!workLoop || (specifier != kIOMessageSystemWillPowerOff && specifier != kIOMessageSystemWillRestart)) return;
	workLoop->runAction([](OSObject *, void *d, void *, void *, void *) -> IOReturn { return ((T *)d)->disable(NULL); },
	    driver, driver);
}
