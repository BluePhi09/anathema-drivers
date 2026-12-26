// host test of virtio_park.h: a virtio PCI device that is put to rest, slept over by its host and woken
#include "virtio_park.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct Dev {
	uint8_t c[256] = {};
	uint8_t st = 15;
	bool on[2] = {true, true}, bus = true;
	uint64_t at[2] = {0x1234567000, 0x2345678000};
	uint8_t pm = 0;
	bool stuckD0 = false, stuckD3 = false, keepsDriverOk = true;
	int slept = 0;
	// a program that writes its ring in the device's memory all the time: a word between any two steps of the driver
	bool held = false;
	int written = 0, lost = 0;
	void program() { if (held) return; written++; if (d3() || !bus) lost++; }
	void programs(bool go) { program(); held = !go; program(); }
	uint8_t cfg8(int o) { program(); assert(o < 256); return c[o]; }
	uint16_t cfg16(int o) { program(); assert(o < 255); return (uint16_t)(c[o] | c[o + 1] << 8); }
	void setCfg16(int o, uint16_t v)
	{
		assert(pm && o == pm + 4);                       // nothing else in configuration space is written
		assert(!(v & 0x8000));                           // PME_Status would be cleared
		if ((v & 3) == 3 && stuckD0) return;
		if ((v & 3) == 0 && stuckD3) return;
		program();
		c[o] = (uint8_t)((c[o] & ~3) | (v & 3));
		program();
	}
	bool d3() { return pm && (c[pm + 4] & 3) == 3; }
	void busOn() { program(); assert(!d3()); bus = true; }
	uint8_t status() { assert(!d3() && slept >= 10); return st; }
	void setStatus(uint8_t v) { assert(bus && !d3()); st = v; }
	bool queueOn(int q) { assert(!d3()); return on[q]; }
	uint64_t queueAt(int q) { return at[q]; }
	void ms(uint32_t n) { program(); slept += (int)n; }
	Dev(bool noSoftReset, bool hasPm = true)
	{
		c[0x34] = 0x40; c[0x40] = 0x09; c[0x41] = hasPm ? 0x80 : 0;
		if (hasPm) { pm = 0x80; c[0x80] = 0x01; c[0x81] = 0; c[0x84] = noSoftReset ? 8 : 0; c[0x85] = 0x80; }
	}
	void busReset()                                          // what the machine's wake does
	{
		program();
		bus = false;
		program();
		if (d3() && (c[pm + 4] & 8)) { if (!keepsDriverOk) st &= (uint8_t)~4; return; }
		st = 0; on[0] = on[1] = false; at[0] = at[1] = 0;
		if (pm) c[pm + 4] &= (uint8_t)~3;
	}
};

int main()
{
	const uint64_t q[2] = {0x1234567000, 0x2345678000};
	{ Dev d(true); assert(parkOffered(d) == 0x84); assert(parkDown(d, 0x84)); d.busReset(); assert(parkUp(d, 0x84, q, 2)); assert(d.st == 15 && d.bus && !d.d3()); d.program(); assert(!d.held && d.written && !d.lost); }
	{ Dev d(true); d.keepsDriverOk = false; assert(parkDown(d, 0x84)); d.busReset(); assert(parkUp(d, 0x84, q, 2)); assert(d.st == 15); }
	{ Dev d(false); assert(!parkOffered(d)); assert(!parkDown(d, 0)); }              // today's hosts: nothing is touched
	{ Dev d(true, false); assert(!parkOffered(d)); }
	{ Dev d(true); d.c[0x41] = 0x40; assert(!parkOffered(d)); }                      // a list that goes round ends
	{ Dev d(true); d.stuckD0 = true; assert(!parkDown(d, 0x84)); assert(!d.d3() && !d.held && !d.lost); }
	{ Dev d(true); assert(parkDown(d, 0x84)); d.stuckD3 = true; assert(!parkUp(d, 0x84, q, 2)); }
	{ Dev d(true); assert(parkDown(d, 0x84)); d.c[0x84] = 3; d.busReset(); assert(!parkUp(d, 0x84, q, 2)); assert(d.held && !d.lost); }   // promised, not kept
	{ Dev d(true); assert(parkDown(d, 0x84)); d.busReset(); d.st |= 0x40; assert(!parkUp(d, 0x84, q, 2)); }
	{ Dev d(true); assert(parkDown(d, 0x84)); d.busReset(); d.on[1] = false; assert(!parkUp(d, 0x84, q, 2)); }
	{ Dev d(true); assert(parkDown(d, 0x84)); d.busReset(); d.at[0] += 4096; assert(!parkUp(d, 0x84, q, 2)); }
	{ Dev d(true); assert(parkDown(d, 0x84)); d.busReset(); d.on[1] = false; const uint64_t one[2] = {q[0], 0}; assert(parkUp(d, 0x84, one, 2)); }  // no cursor queue
	puts("park_test: ok");
}
