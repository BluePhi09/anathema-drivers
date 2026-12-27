// SPDX-License-Identifier: MIT
// Memory of a network card that doesn't confirm, when its driver leaves, that it no longer transfers (pci_quiet.h, anaPCIQuiet()).
// Received frames would go on into whatever got that memory next: seen in macOS 27.3 with a card that ignored its driver and a
// slot that kept its power, as a panic in the page tables and as programs' pointers read for frame addresses. So rings and
// buffers stay allocated then, with their mapping. A card that was pulled out answers the same way (all ones), so this has to end:
//   the card is back        start() found bus mastering off at the same address: whoever is there now transfers nothing
//   kAnaKeptMost + 1 of them  the oldest goes: nothing was heard of that card while so many others left
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include "pci_quiet.h"

enum { kAnaKeptMost = 4 };   // times a driver left like this, over all cards of one driver

struct AnaKept { AnaKept *next; uint32_t card, time; IODMACommand *cmd; IOBufferMemoryDescriptor *md; };
struct AnaKeep { uint32_t card, time; };   // in the driver, zero at first; time != 0: its memory is not given back

static AnaKept *anaKeptList;
static uint32_t anaKeptTimes;

// Bus mastering is off, and it is the card that says so
static inline bool anaPCIConfirmsQuiet(IOPCIDevice *pci)
{
	const uint16_t is = anaPCIRead16(pci, kIOPCIConfigCommand), id = anaPCIRead16(pci, kIOPCIConfigVendorID);
	return !(is & 0xf804) && id && id != 0xffff;       // (the upper five bits are always 0)
}

static inline uint32_t anaKeepCard(IOPCIDevice *pci)
{
	return pci->space.bits >> 8 & 0xffff;              // bus, device, function
}

static inline void anaKeptAdd(AnaKept *k)
{
	k->next = __atomic_load_n(&anaKeptList, __ATOMIC_RELAXED);
	while (!__atomic_compare_exchange_n(&anaKeptList, &k->next, k, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {}
}

// Two cards may come and go at once: the list is taken as a whole, what stays is put back.
template <class F> static inline void anaKeptFree(F gone)
{
	AnaKept *k = __atomic_exchange_n(&anaKeptList, (AnaKept *)NULL, __ATOMIC_ACQ_REL);
	while (k) {
		AnaKept *next = k->next;
		if (gone(k)) {
			if (k->cmd) { k->cmd->clearMemoryDescriptor(); k->cmd->release(); }
			k->md->complete(); k->md->release();
			IOFree(k, sizeof *k);
		} else anaKeptAdd(k);
		k = next;
	}
}

// In start(), right after the first anaPCIQuiet()
static inline void anaKeepBack(IOPCIDevice *pci)
{
	if (!anaKeptList || !anaPCIConfirmsQuiet(pci)) return;
	const uint32_t card = anaKeepCard(pci);
	anaKeptFree([card](AnaKept *k) { return k->card == card; });
}

// In stop(), after the last anaPCIQuiet() and before the device is closed. any: the driver has memory the card may know of
static inline void anaKeepAsk(AnaKeep *keep, IOPCIDevice *pci, bool any, const char *who)
{
	if (!pci || !any || anaPCIConfirmsQuiet(pci)) { keep->time = 0; return; }
	if (keep->time) return;                            // stop() came twice
	keep->card = anaKeepCard(pci);
	const uint32_t time = keep->time = __atomic_add_fetch(&anaKeptTimes, 1, __ATOMIC_ACQ_REL);
	anaKeptFree([time](AnaKept *k) { return time - k->time >= kAnaKeptMost; });
	IOLog("%s: the card doesn't confirm that it no longer transfers (command 0x%04x): its memory is not given back yet\n", who,
	    anaPCIRead16(pci, kIOPCIConfigCommand));
}

// Where a piece of memory is given back. true: it is kept, the driver only forgets it
static inline bool anaKept(const AnaKeep *keep, IODMACommand *cmd, IOBufferMemoryDescriptor *md)
{
	if (!keep->time || !md) return false;
	AnaKept *k = (AnaKept *)IOMalloc(sizeof *k);
	if (k) { *k = {NULL, keep->card, keep->time, cmd, md}; anaKeptAdd(k); }
	return true;                                       // no room to remember it: it stays for good
}
