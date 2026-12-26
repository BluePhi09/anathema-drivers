// SPDX-License-Identifier: MIT
// a made-up PCI card: a configuration space, and a store as IOPCIFamily keeps it (used up by one restore)
#pragma once
#include <stdint.h>
#include <string.h>
typedef int IOReturn; typedef uint32_t IOOptionBits; class OSObject;
enum { kIOReturnSuccess = 0, kIOReturnError = -1, kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart = 2,
	kIOPCIConfigVendorID = 0, kIOPCIConfigCommand = 4, kIOPCIConfigSubSystemVendorID = 0x2c };
struct IOWorkLoop { template <class F> void runAction(F, void *, void *) {} };
struct IOPCIDevice {
	uint32_t space[16], store[16];
	bool there = true, stored = false, deaf = false, dropsSoon = false, refuses = false, memoryOff = false;
	int saves = 0, restores = 0, writes = 0;
	uint32_t configRead32(int r) { return there ? space[r / 4] : 0xffffffffu; }
	uint16_t configRead16(int r) { return (uint16_t)(configRead32(r & ~3) >> (r & 2) * 8); }
	void bit(uint32_t b, bool on) { writes++; if (there) space[1] = on ? space[1] | b : space[1] & ~b; }
	void setBusMasterEnable(bool on) { bit(4, on); }
	void setMemoryEnable(bool on) { bit(2, on); }
	IOReturn saveDeviceState(IOOptionBits = 0) {
		saves++; if (dropsSoon) there = false;
		for (int i = 0; i < 16; i++) store[i] = configRead32(i * 4);
		stored = true; return kIOReturnSuccess;
	}
	IOReturn restoreDeviceState(IOOptionBits = 0) {
		restores++; if (!stored || refuses) return kIOReturnError;
		stored = false;
		if (there && !deaf) { memcpy(space, store, sizeof space); if (memoryOff) space[1] &= ~2u; }
		return kIOReturnSuccess;
	}
};
