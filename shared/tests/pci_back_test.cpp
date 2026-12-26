// SPDX-License-Identifier: MIT
// pci_back.h against a made-up configuration space
#include <stdio.h>
#include "../pci_back.h"
int logs;

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)
static const int kBar = 0x18;

struct Card : IOPCIDevice {
	AnaPCIBack b = {}; uint8_t was[256];
	void set(int r, uint32_t v, int n) { memcpy(space + r, &v, n); }
	uint32_t at(int r, int n) { uint32_t v = 0; memcpy(&v, space + r, n); return v; }
	explicit Card(uint16_t msiControl = 0x0181) {            // a card in use
		memset(space, 0, sizeof space); set(0, 0x816810ec, 4); set(4, 0x0406, 2); set(8, 0x02000007, 4); set(0xc, 0x40, 1);
		set(0x10, 0x1001, 4); set(0x18, 0x81100004, 4); set(0x20, 0x8110000c, 4); set(0x24, 0x2, 4); set(0x30, 0x81200000, 4); set(0x2c, 0x012310ec, 4); set(0x3c, 0x010b, 2);
		set(0x50, 5, 1); set(0x52, msiControl, 2); set(0x54, 0xfee00000, 4); set(0x58, 0x11, 4); set(0x5c, 0x4071, 4); set(0x60, 0xfe, 4);
		set(0x70, 0x10, 1); set(0x72, 2, 2); set(0x78, 0x2010, 2); set(0x80, 0x40, 2); set(0x98, 0x9, 2);
		memcpy(was, space, sizeof was);
	}
	bool tick(bool runs) { return anaPCIBack(&b, this, kBar, runs); }
	void lost() { there = false; }
	void empty() {                                           // back, as after a reset
		there = true; set(4, 0, 2); set(0xc, 0, 1); set(0x30, 0, 4); for (int r = 0x10; r < 0x28; r += 4) set(r, r == 0x10 ? 1 : r == 0x18 ? 4 : r == 0x20 ? 0xc : 0, 4);
		set(0x3c, 0x0100, 2); set(0x52, 0x0180, 2); for (int r = 0x54; r < 0x64; r += 4) set(r, 0, 4); set(0x78, 0x2810, 2); set(0x80, 0, 2); set(0x98, 0, 2);
	}
	bool asBefore() { was[4] &= ~4; bool same = !memcmp(space, was, sizeof was); was[4] |= 4; return same; }        // but for bus mastering
};

int main() {
	static const int kControls[] = {0x0181, 0x0081, 0x0101, 0x0001};
	for (int control : kControls) {    // the way it should go, twice; every shape of the message interrupt
		Card c((uint16_t)control); if (!(control & 0x80)) { c.set(0x60, 0, 4); memcpy(c.was, c.space, 256); }
		if (!(control & 0x100)) c.set(control & 0x80 ? 0x60 : 0x5c, 0, 4), memcpy(c.was, c.space, 256);
		for (int n = 1; n <= 2; n++) {
			CHECK(!c.tick(true)); CHECK(!c.tick(true)); if (n == 1) CHECK(!c.writes);
			c.lost(); int w = c.writes; CHECK(!c.tick(false)); CHECK(c.writes == w);
			c.empty(); c.set(0x52, control & ~1, 2); CHECK(c.tick(false)); CHECK(c.asBefore());
			w = c.writes; CHECK(!c.tick(false)); CHECK(c.writes == w);
			if (n == 1) { c.lost(); c.empty(); c.set(0x52, control & ~1, 2); CHECK(c.tick(false)); CHECK(c.asBefore()); }  // lost again before it ran
			c.set(4, 0x0406, 2);
	} }
	{ Card c; c.tick(true); c.empty(); c.set(4, 6, 2); CHECK(c.tick(false)); CHECK(!c.early); CHECK(c.asBefore()); }  // empty, but switched on
	{ Card c; c.tick(true); CHECK(!c.tick(false)); CHECK(!c.writes); }                              // stopped for another reason
	{ Card c; c.empty(); CHECK(!c.tick(false)); CHECK(!c.writes); }                                 // never ran
	{ Card c; c.empty(); c.tick(true); CHECK(!c.b.saved); }
	{ Card c; c.tick(true); c.empty(); c.set(0, 0x812510ec, 4); CHECK(!c.tick(false)); CHECK(!c.writes); }          // other card
	{ Card c; c.tick(true); c.empty(); c.set(0x2c, 0x86d31043, 4); CHECK(!c.tick(false)); CHECK(!c.writes); }       // same chip, other maker
	{ Card c; c.tick(true); c.empty(); c.set(0x18, 0x90000004, 4); CHECK(!c.tick(false)); CHECK(!c.writes); }       // macOS gave a new address
	{ Card c; c.tick(true); c.empty(); c.deaf = true; CHECK(!c.tick(false)); CHECK(!(c.at(4, 2) & 6)); }            // takes nothing
	for (int n = 1; n < 40; n++) { Card c; c.dropsAt = n; c.tick(true); bool all = c.there; c.dropsAt = 0;          // gone while it is being read
		CHECK(c.b.saved == all); c.empty(); if (!all) { CHECK(!c.tick(false)); CHECK(!c.writes); } }
	{ Card c; c.msix = 0xb0; c.set(0xb0, 0x11, 1); c.set(0xb2, 0x8003, 2); logs = 0; c.tick(true); c.tick(true); CHECK(!c.b.saved); CHECK(logs == 1);
	  c.empty(); CHECK(!c.tick(false)); CHECK(!c.writes); }       // MSI-X in use
	{ Card c; c.msix = 0xb0; c.set(0xb0, 0x11, 1); c.set(0xb2, 0x0003, 2); c.tick(true); CHECK(c.b.saved); }        // there, not in use
	{ Card c; c.msi = c.pcie = 0; c.tick(true); c.empty(); CHECK(c.tick(false)); CHECK(c.at(0x54, 4) == 0 && c.at(0x18, 4) == 0x81100004); }
	{ Card c; c.tick(true); anaPCIBackForget(&c.b); c.set(0x18, 0x90000004, 4); c.tick(true); c.empty(); CHECK(c.tick(false)); CHECK(c.at(0x18, 4) == 0x90000004); }  // after sleep
	puts(bad ? "FAILED" : "pci_back: ok");
	return bad != 0;
}
