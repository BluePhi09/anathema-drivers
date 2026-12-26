// SPDX-License-Identifier: MIT
// A PCI card that lost its power for a moment (a slot switched off and on, a card that fell off the bus and was reset) comes
// back with an empty configuration space: no addresses, memory and bus mastering off, no message interrupt. Seen in macOS
// 27.3 with QEMU's RTL8168: command 0x406 before, 0 after; BAR2 0x81100004 before, 4 after; the message interrupt's address
// gone. macOS writes it back only after sleep, so every register reads all ones for ever and the driver waits in vain.
//
// anaPCIBack(), once a second from the driver's timer, in the work loop and never while the machine goes to sleep or wakes
// (anaPCIBackForget() in the driver's own sleep and wake code: macOS may give other addresses then):
//   the card runs       keeps the standard registers, the message interrupt and the PCIe control words, once; only reads
//   it does not run     the same card with an empty address: writes them back. true = its registers are back. Bus
//                       mastering is off then: the card's set-up switches it on when the rings are in (pci_quiet.h).
// Another card in the slot (other ids) never gets the old one's values, and one that does not take them counts as gone.
//
// Not IOPCIDevice's own saveDeviceState(): it also marks the device as dozing until restoreDeviceState(). The driver runs on,
// but once it is unloaded nothing can be loaded on the card again: "nub ethernet is not powered, retrying matching", then
// "did not power on, giving up matching" (27.3, 10 of 10; without the call 2 of 2 load). Restoring at once uses the copy up.
// MSI-X (RTL8125, I225, 82599, AR8171, AQC, vmxnet3): the table with every interrupt's address and mask lies in the card's
// memory and is lost as well. Its first 32 entries (macOS gives a driver the first ones) are copied and written back too, mapped
// only for that moment; the card's own registers are not touched.
#pragma once
#include <IOKit/IOLib.h>
#include "pci_quiet.h"

struct AnaPCIBack {
	uint32_t id, subsystem, address;    // as read while the card ran
	uint32_t head[16], msi[5], tableAt; // standard registers; message interrupt: control, address, data, mask
	uint32_t vector[32][4];             // MSI-X: address, address, data, mask
	uint16_t command, device, link, device2, msixControl;
	uint8_t bar, msiAt, msiWords, pcieAt, msixAt, vectors;
	bool saved;
};

static inline void anaPCIBackForget(AnaPCIBack *b) { b->saved = false; }

static inline bool anaPCIBackSame(const AnaPCIBack *b, IOPCIDevice *pci)
{
	return pci->configRead32(kIOPCIConfigVendorID) == b->id && pci->configRead32(kIOPCIConfigSubSystemVendorID) == b->subsystem;
}

// Where macOS mapped the MSI-X table, for as long as the caller keeps the map. "where": which BAR, and the place in it.
static inline IOMemoryMap *anaPCIBackTable(IOPCIDevice *pci, uint32_t where, uint32_t vectors, volatile uint32_t **table)
{
	IOMemoryMap *map = pci->mapDeviceMemoryWithRegister((uint8_t)(kIOPCIConfigBaseAddress0 + (where & 7) * 4));
	if (!map) return NULL;
	uint64_t at = where & ~7u;
	if (at + vectors * 16 > map->getLength()) { map->release(); return NULL; }
	*table = (volatile uint32_t *)(map->getVirtualAddress() + at);
	return map;
}

static inline void anaPCIBackKeep(AnaPCIBack *b, IOPCIDevice *pci, uint8_t bar)
{
	b->bar = bar;
	b->id = pci->configRead32(kIOPCIConfigVendorID);
	b->subsystem = pci->configRead32(kIOPCIConfigSubSystemVendorID);
	b->address = pci->configRead32(bar);
	if (!(b->address & ~0xfu) || b->address == 0xffffffff) return;
	b->command = pci->configRead16(kIOPCIConfigCommand);
	for (int i = 0; i < 16; i++) b->head[i] = pci->configRead32(i * 4);
	if (pci->findPCICapability(kIOPCIMSICapability, &b->msiAt)) {
		uint16_t control = pci->configRead16(b->msiAt + 2);
		b->msiWords = 3 + !!(control & 0x80) + !!(control & 0x100);     // 64-bit address, mask bits
		for (int i = 0; i < b->msiWords; i++) b->msi[i] = pci->configRead32(b->msiAt + i * 4);
	}
	if (pci->findPCICapability(kIOPCIPCIExpressCapability, &b->pcieAt)) {
		b->device = pci->configRead16(b->pcieAt + 8);
		b->link = pci->configRead16(b->pcieAt + 0x10);
		b->device2 = (pci->configRead16(b->pcieAt + 2) & 15) > 1 ? pci->configRead16(b->pcieAt + 0x28) : 0;
	}
	b->vectors = 0;
	if (pci->findPCICapability(kIOPCIMSIXCapability, &b->msixAt) && ((b->msixControl = pci->configRead16(b->msixAt + 2)) & 0x8000)) {
		uint32_t n = (b->msixControl & 0x7ff) + 1;
		b->vectors = (uint8_t)(n < 32 ? n : 32);
		volatile uint32_t *table;
		IOMemoryMap *map = anaPCIBackTable(pci, b->tableAt = pci->configRead32(b->msixAt + 4), b->vectors, &table);
		if (!map) return;               // no memory just now: again in a second
		for (int i = 0; i < b->vectors * 4; i++) b->vector[i / 4][i % 4] = table[i];
		map->release();
	}
	// asked again afterwards: a card that went away in between left all ones in the copy
	b->saved = anaPCIBackSame(b, pci) && pci->configRead32(bar) == b->address;
}

static inline bool anaPCIBack(AnaPCIBack *b, IOPCIDevice *pci, uint8_t bar, bool runs)
{
	if (runs) {
		if (!b->saved) anaPCIBackKeep(b, pci, bar);
		return false;
	}
	if (!b->saved || !anaPCIBackSame(b, pci) || (pci->configRead32(b->bar) & ~0xfu)) return false;
	volatile uint32_t *table = NULL;
	IOMemoryMap *map = b->vectors ? anaPCIBackTable(pci, b->tableAt, b->vectors, &table) : NULL;
	if (b->vectors && !map) return false;
	anaPCIMaster(pci, false);
	pci->setMemoryEnable(false);
	if (b->pcieAt) {
		pci->configWrite16(b->pcieAt + 8, b->device);
		pci->configWrite16(b->pcieAt + 0x10, b->link);
		if (b->device2) pci->configWrite16(b->pcieAt + 0x28, b->device2);
	}
	for (int i = 4; i < 10; i++) pci->configWrite32(i * 4, b->head[i]);     // the addresses
	pci->configWrite32(0x30, b->head[12]);
	pci->configWrite32(0x3c, b->head[15]);
	pci->configWrite8(0x0c, (uint8_t)b->head[3]);
	if (b->msiAt) {
		for (int i = 1; i < b->msiWords; i++) pci->configWrite32(b->msiAt + i * 4, b->msi[i]);
		pci->configWrite16(b->msiAt + 2, (uint16_t)(b->msi[0] >> 16));  // last: it switches the interrupt on
	}
	bool took = anaPCIBackSame(b, pci) && pci->configRead32(b->bar) == b->address;
	if (took) pci->configWrite16(kIOPCIConfigCommand, (uint16_t)(b->command & ~4));    // memory on, bus mastering off
	if (took && map) {
		pci->configWrite16(b->msixAt + 2, b->msixControl | 0x4000);     // on, all masked: some cards have no table before
		for (int i = 0; i < b->vectors; i++)
			for (int k = 0; k < 4; k++) table[i * 4 + k] = b->vector[i][k];     // the mask last
		(void)table[0];
		pci->configWrite16(b->msixAt + 2, b->msixControl);
	}
	if (map) map->release();
	return took;
}
