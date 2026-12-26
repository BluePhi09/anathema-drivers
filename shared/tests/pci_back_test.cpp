// SPDX-License-Identifier: MIT
// pci_back.h against a made-up configuration space
#include <stdio.h>
#include "../pci_back.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)
static const uint32_t kUsed[16] = {0x816810ec, 0x00100406, 0x02000007, 0x40, 0x1001, 0, 0x81100004, 0, 0, 0, 0, 0x012310ec};
static const int kBar = 0x18;

struct Card : IOPCIDevice {
	AnaPCIBack b = {};
	Card() { memcpy(space, kUsed, sizeof space); }
	bool tick(bool runs) { return anaPCIBack(&b, this, kBar, runs); }
	void lost() { there = false; }
	void empty() { there = true; for (int i = 1; i < 11; i++) space[i] = 0; space[2] = 0x02000007; space[4] = 1; space[6] = 4; }
	bool untouched() { return !restores && !writes; }
};

int main() {
	{ Card c;                                       // the way it should go, twice
	  for (int n = 1; n <= 2; n++) {
		CHECK(!c.tick(true)); CHECK(!c.tick(true)); CHECK(c.saves == n);
		c.lost(); CHECK(!c.tick(false)); CHECK(c.restores == n - 1);
		c.empty(); CHECK(c.tick(false));
		CHECK(c.space[6] == 0x81100004); CHECK(c.space[3] == 0x40);
		CHECK((c.space[1] & 6) == 2);               // memory on, bus mastering off
		CHECK(!c.tick(false)); CHECK(c.restores == n);
		c.space[1] |= 4;
	  } }
	{ Card c; c.tick(true); CHECK(!c.tick(false)); CHECK(c.untouched()); }                        // stopped for another reason
	{ Card c; c.empty(); CHECK(!c.tick(false)); CHECK(c.untouched()); }                           // never ran
	{ Card c; c.tick(true); c.empty(); c.space[0] = 0x812510ec; CHECK(!c.tick(false)); CHECK(c.untouched()); }     // other card
	{ Card c; c.tick(true); c.empty(); c.space[11] = 0x86d31043; CHECK(!c.tick(false)); CHECK(c.untouched()); }    // same chip, other maker
	{ Card c; c.tick(true); c.empty(); c.space[6] = 0x90000004; CHECK(!c.tick(false)); CHECK(c.untouched()); }     // macOS gave a new address
	{ Card c; c.tick(true); c.empty(); c.deaf = true; CHECK(!c.tick(false)); CHECK(!(c.space[1] & 6)); }           // takes nothing
	{ Card c; c.tick(true); c.empty(); c.refuses = true; CHECK(!c.tick(false)); CHECK(!c.writes); }
	{ Card c; c.tick(true); c.empty(); c.memoryOff = true; CHECK(c.tick(false)); CHECK((c.space[1] & 6) == 2); }
	{ Card c; c.dropsSoon = true; c.tick(true); CHECK(!c.b.saved); c.empty(); CHECK(!c.tick(false)); CHECK(!c.restores); }   // gone while saving
	{ Card c; c.lost(); c.tick(true); CHECK(!c.saves); }
	{ Card c; c.tick(true); anaPCIBackForget(&c.b); c.stored = false; c.tick(true); CHECK(c.saves == 2); }          // after sleep
	puts(bad ? "FAILED" : "pci_back: ok");
	return bad != 0;
}
