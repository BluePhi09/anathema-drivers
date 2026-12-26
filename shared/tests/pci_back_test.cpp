// SPDX-License-Identifier: MIT
// pci_back.h against a made-up configuration space
#include <stdio.h>
#include <initializer_list>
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

struct XCard : Card {                                    // on MSI-X, as the RTL8125: two interrupts in use, one of them masked
	uint32_t tableWas[4 + 40 * 4]; int size;
	explicit XCard(int n) : Card(0x0180), size(n) {
		msix = 0xb0; set(0xb0, 0x11, 1); set(0xb2, 0x8000 | (n - 1), 2); set(0xb4, 16 | 4, 4); for (int r = 0x54; r < 0x64; r += 4) set(r, 0, 4);
		blank(); for (int i = 0; i < 2 && i < n; i++) { uint32_t *v = memory + 4 + i * 4; v[0] = 0xfee00000 + i * 0x1000; v[1] = i; v[2] = 0x4071 + i; v[3] = i; }
		memcpy(was, space, sizeof was); memcpy(tableWas, memory, sizeof memory);
	}
	void blank() { memset(memory, 0, 16); for (int i = 0; i < 40; i++) { uint32_t *v = memory + 4 + i * 4; v[0] = v[1] = v[2] = 0; v[3] = 1; } }
	void gone() { lost(); empty(); blank(); set(0xb2, size - 1, 2); }
	bool tableBefore() { return !memcmp(memory, tableWas, sizeof memory); }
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
	for (int size : {1, 4, 32, 40}) {                               // MSI-X: the table in the card's memory comes back too
		XCard c(size); CHECK(!c.tick(true)); CHECK(!c.tick(true)); CHECK(c.maps == 1 && !c.mapped && !c.writes);
		for (int n = 1; n <= 2; n++) {
			c.gone(); c.noMap = 1; CHECK(!c.tick(false)); CHECK(!(c.at(4, 2) & 6) && c.at(0x18, 4) == 4);     // no memory for the map: later
			c.noMap = 0; CHECK(c.tick(false)); CHECK(c.asBefore()); CHECK(c.tableBefore()); CHECK(!c.mapped); CHECK(!c.early);
			CHECK(c.turn[0].control == 0xc000u + size - 1 && !c.turn[0].table && (c.turn[0].command & 6) == 2);
			CHECK(c.turn[1].control == 0x8000u + size - 1 && c.turn[1].table); int w = c.writes; CHECK(!c.tick(false)); CHECK(c.writes == w); c.set(4, 0x0406, 2);
	} }
	{ XCard c(4); c.tick(true); anaPCIBackForget(&c.b); c.set(0xb2, 3, 2); c.tick(true); int m = c.maps; c.gone(); CHECK(c.tick(false)); CHECK(c.maps == m && !c.memory[4]); }  // macOS took MSI-X away
	{ XCard c(4); c.noMap = 1; c.tick(true); CHECK(!c.b.saved); c.noMap = 0; c.tick(true); CHECK(c.b.saved); }      // no memory while it is kept
	{ XCard c(4); c.length = 16 + 63; c.tick(true); CHECK(!c.b.saved && !c.mapped); }                                // a table that ends outside
	{ XCard c(4); c.length = 16 + 64; c.tick(true); CHECK(c.b.saved); }
	{ XCard c(4); c.set(0xb4, 0x16, 4); c.tick(true); CHECK(!c.b.saved && !c.maps); }                                // a BAR there is none of
	{ XCard c(4); c.tick(true); c.gone(); c.deaf = true; CHECK(!c.tick(false)); CHECK(!c.mapped); for (int k = 0; k < 4; k++) CHECK(c.memory[4 + k] == (k == 3)); }
	{ XCard c(4); c.tick(true); anaPCIBackForget(&c.b); c.memory[4 + 2] = 0x4999; memcpy(c.tableWas, c.memory, sizeof c.memory); c.tick(true); c.gone(); CHECK(c.tick(false)); CHECK(c.tableBefore()); }
	{ Card c; c.msix = 0xb0; c.set(0xb0, 0x11, 1); c.set(0xb2, 0x0003, 2); c.tick(true); CHECK(c.b.saved); }        // there, not in use
	{ Card c; c.msi = c.pcie = 0; c.tick(true); c.empty(); CHECK(c.tick(false)); CHECK(c.at(0x54, 4) == 0 && c.at(0x18, 4) == 0x81100004); }
	{ Card c; c.tick(true); anaPCIBackForget(&c.b); c.set(0x18, 0x90000004, 4); c.tick(true); c.empty(); CHECK(c.tick(false)); CHECK(c.at(0x18, 4) == 0x90000004); }  // after sleep
	puts(bad ? "FAILED" : "pci_back: ok");
	return bad != 0;
}
