// SPDX-License-Identifier: MIT
// A PCI device that lost its power for a moment, or was slower than macOS after waking (which restores the configuration space once,
// at that moment), answers its ID again but has no addresses: its registers read all ones for ever (zeros on some virtual machines' buses). This puts back what a
// driver needs. Keep: when the device is set up, and again before sleep. Back: whenever the registers read all ones
// or the device has lost what the driver set; it does nothing to a device that is gone, is another one, or has its addresses.
// Not put back: MSI-X, whose table is in the device's own memory. Such a driver has to look by the clock from then on.
#pragma once
#include <IOKit/pci/IOPCIDevice.h>

struct AnaPCIKept {
	uint32_t id, command, bar[6], line, msi[6];
	uint8_t msiAt, msiWords;
};

static inline void anaPCIKeep(IOPCIDevice *pci, AnaPCIKept *k)
{
	uint32_t id = pci->configRead32(kIOPCIConfigVendorID), command = pci->configRead16(kIOPCIConfigCommand);
	if (id == 0xffffffff || !(command & kIOPCICommandMemorySpace)) return;  // nothing worth keeping: what we have is better
	k->id = id;
	k->command = command;
	for (int i = 0; i < 6; i++) k->bar[i] = pci->configRead32((UInt8)(kIOPCIConfigBaseAddress0 + 4 * i));
	k->line = pci->configRead32(kIOPCIConfigInterruptLine);
	k->msiWords = 0;
	if (pci->findPCICapability(kIOPCIMSICapability, &k->msiAt) && k->msiAt >= 0x40) {
		uint32_t head = pci->configRead32(k->msiAt);
		k->msiWords = (uint8_t)(3 + (head >> 23 & 1) + (head >> 24 & 1));      // 64-bit address, masks
		for (int i = 0; i < k->msiWords; i++) k->msi[i] = pci->configRead32((UInt8)(k->msiAt + 4 * i));
	}
}

// true: something was put back
static inline bool anaPCIBack(IOPCIDevice *pci, const AnaPCIKept *k)
{
	if (!k->id || pci->configRead32(kIOPCIConfigVendorID) != k->id) return false;
	bool same = (pci->configRead16(kIOPCIConfigCommand) & kIOPCICommandMemorySpace) != 0;
	for (int i = 0; same && i < 6; i++) same = pci->configRead32((UInt8)(kIOPCIConfigBaseAddress0 + 4 * i)) == k->bar[i];
	if (same) return false;
	for (int i = 0; i < 6; i++) pci->configWrite32((UInt8)(kIOPCIConfigBaseAddress0 + 4 * i), k->bar[i]);
	pci->configWrite32(kIOPCIConfigInterruptLine, k->line);
	for (int i = k->msiWords - 1; i >= 0; i--) pci->configWrite32((UInt8)(k->msiAt + 4 * i), k->msi[i]);    // the switch is in the first word
	pci->configWrite16(kIOPCIConfigCommand, (UInt16)k->command);
	return (pci->configRead16(kIOPCIConfigCommand) & kIOPCICommandMemorySpace) != 0;
}
