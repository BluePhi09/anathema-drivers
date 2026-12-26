// SPDX-License-Identifier: MIT
// a made-up PCI card: 256 bytes of configuration space
#pragma once
#include <stdint.h>
#include <string.h>
typedef int IOReturn; typedef uint32_t IOOptionBits; class OSObject;
enum { kIOReturnSuccess = 0, kIOReturnError = -1, kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart = 2,
	kIOPCIConfigVendorID = 0, kIOPCIConfigCommand = 4, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIMSICapability = 5, kIOPCIMSIXCapability = 0x11, kIOPCIPCIExpressCapability = 0x10 };
struct IOWorkLoop { template <class F> void runAction(F, void *, void *) {} };
struct IOPCIDevice {
	uint8_t space[256];
	bool there = true, deaf = false;
	int writes = 0, early = 0, dropsAt = 0;            // dropsAt: pulled at this read; early: addresses changed while the card may use them
	int msi = 0x50, msix = 0, pcie = 0x70;
	uint32_t get(int r, int n) { if (dropsAt && !--dropsAt) there = false; uint32_t v = 0xffffffffu; if (there) { v = 0; memcpy(&v, space + r, n); } return v; }
	void put(int r, uint32_t v, int n) { writes++; early += r >= 0x10 && r < 0x34 && (space[4] & 6); if (there && !deaf) memcpy(space + r, &v, n); }
	uint32_t configRead32(int r) { return get(r, 4); }
	uint16_t configRead16(int r) { return (uint16_t)get(r, 2); }
	void configWrite32(int r, uint32_t v) { put(r, v, 4); }
	void configWrite16(int r, uint16_t v) { put(r, v, 2); }
	void configWrite8(int r, uint8_t v) { put(r, v, 1); }
	void bit(uint16_t b, bool on) { uint16_t c = 0; memcpy(&c, space + 4, 2); put(4, on ? c | b : c & ~b, 2); }
	void setBusMasterEnable(bool on) { bit(4, on); }
	void setMemoryEnable(bool on) { bit(2, on); }
	uint32_t findPCICapability(uint8_t id, uint8_t *at) { int a = id == 5 ? msi : id == 0x11 ? msix : id == 0x10 ? pcie : 0; if (a) *at = (uint8_t)a; return a ? configRead32(a) : 0; }
};
