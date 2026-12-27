// SPDX-License-Identifier: MIT
// a made-up PCI card: 256 bytes of configuration space
#pragma once
#include <stdint.h>
#include <string.h>
typedef int IOReturn; typedef uint32_t IOOptionBits; class OSObject;
enum { kIOReturnSuccess = 0, kIOReturnError = -1, kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart = 2,
	kIOPCIConfigVendorID = 0, kIOPCIConfigCommand = 4, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIMSICapability = 5, kIOPCIMSIXCapability = 0x11, kIOPCIPCIExpressCapability = 0x10 };
struct IOWorkLoop { template <class F> void runAction(F, void *, void *) {} };
struct IOPCIDevice;
struct IOMemoryMap { IOPCIDevice *card; uint64_t getVirtualAddress(); uint64_t getLength(); void release(); };
struct IOPCIAddressSpace { uint32_t bits = 0; };
struct IOPCIDevice {
	bool inactive = false; IOPCIAddressSpace space;    // the address form of the accesses goes through the bridge: it still works after macOS has ended the device
	bool isInactive() const { return inactive; }
	uint16_t configRead16(IOPCIAddressSpace, int r) { return (uint16_t)get(r, 2); }
	void configWrite16(IOPCIAddressSpace, int r, uint16_t v) { put(r, v, 2); }
	uint32_t memory[4 + 40 * 4];      // BAR 4 with the MSI-X table at 16; not all of it is there if "length" is small
	uint64_t length = sizeof memory; int maps = 0, mapped = 0, noMap = 0; IOMemoryMap map{this};
	IOMemoryMap *mapDeviceMemoryWithRegister(uint8_t r) { if (noMap || r != 0x20) return 0; maps++; mapped++; return &map; }
	uint8_t conf[256];
	bool there = true, deaf = false;
	int writes = 0, early = 0, dropsAt = 0;            // dropsAt: pulled at this read; early: addresses changed while the card may use them
	int msi = 0x50, msix = 0, pcie = 0x70;
	uint32_t get(int r, int n) { if (dropsAt && !--dropsAt) there = false; uint32_t v = 0xffffffffu; if (there) { v = 0; memcpy(&v, conf + r, n); } return v; }
	void put(int r, uint32_t v, int n) { writes++; early += r >= 0x10 && r < 0x34 && (conf[4] & 6); if (there && !deaf) memcpy(conf + r, &v, n);
		if (msix && r == msix + 2) { turn[0] = turn[1]; turn[1] = {v, memory[4], conf[4]}; } }
	struct { uint32_t control, table, command; } turn[2] = {};       // the last two writes to the MSI-X control word, and what was there then
	uint32_t configRead32(int r) { return get(r, 4); }
	uint16_t configRead16(int r) { return (uint16_t)get(r, 2); }
	void configWrite32(int r, uint32_t v) { put(r, v, 4); }
	void configWrite16(int r, uint16_t v) { put(r, v, 2); }
	void configWrite8(int r, uint8_t v) { put(r, v, 1); }
	void bit(uint16_t b, bool on) { uint16_t c = 0; memcpy(&c, conf + 4, 2); put(4, on ? c | b : c & ~b, 2); }
	void setBusMasterEnable(bool on) { bit(4, on); }
	void setMemoryEnable(bool on) { bit(2, on); }
	uint32_t findPCICapability(uint8_t id, uint8_t *at) { int a = id == 5 ? msi : id == 0x11 ? msix : id == 0x10 ? pcie : 0; if (a) *at = (uint8_t)a; return a ? configRead32(a) : 0; }
};
inline uint64_t IOMemoryMap::getVirtualAddress() { return (uint64_t)card->memory; }
inline uint64_t IOMemoryMap::getLength() { return card->length; }
inline void IOMemoryMap::release() { card->mapped--; }
