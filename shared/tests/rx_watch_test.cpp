// SPDX-License-Identifier: MIT
// rx_watch.h against a ring in memory
#include <stdio.h>
#include "../rx_watch.h"
static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)
struct Ring { bool done[8] = {}; AnaRxWatch w = {}; uint32_t at = 0; int look() { return anaRxLook(&w, at, 8, [this](uint32_t i) { return !done[i]; }); } };
int main() {
	{ Ring r; for (int i = 0; i < 300; i++) CHECK(r.look() == kRxFine); }                                                     // idle
	{ Ring r; for (int i = 0; i < 300; i++) { r.done[i % 8] = true; r.at = i % 8; CHECK(r.look() == kRxFine); r.done[i % 8] = false; } }   // busy: another place each time
	for (int at = 0; at < 8; at++) for (int d = 0; d < 8; d++) { Ring r; r.at = at; r.done[d] = true; int want = d == at ? kRxServe : kRxRestart;
		CHECK(r.look() == kRxFine); CHECK(r.look() == want); CHECK(r.look() == kRxFine); CHECK(r.look() == want); }           // and not every second
	{ Ring r; r.done[5] = true; CHECK(!r.look()); r.done[5] = false; CHECK(!r.look()); r.done[5] = true; CHECK(!r.look()); }   // gone in between
	{ Ring r; r.done[5] = true; CHECK(!r.look()); r.at = 1; CHECK(!r.look()); CHECK(r.look() == kRxRestart); }                 // it moved on
	{ Ring r; r.done[0] = true; CHECK(!r.look()); r.done[0] = false; r.done[1] = true; CHECK(!r.look()); CHECK(r.look() == kRxRestart); }  // another sign
	puts(bad ? "FAILED" : "rx_watch: ok"); return bad != 0;
}
