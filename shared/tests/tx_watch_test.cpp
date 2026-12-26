// SPDX-License-Identifier: MIT
// tx_watch.h: when the transmit watchdog sets the chip up again, second by second
#include "../tx_watch.h"
#include <cstdio>
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
// seconds until the next reset, with the ring standing still at `at`
static unsigned wait(AnaTxWatch &w, uint32_t at) { for (unsigned s = 1; s < 1000; s++) if (w.stalled(true, at, false)) return s; return 0; }
int main()
{
	{ AnaTxWatch w {}; w.stalled(true, 7, false); unsigned a = wait(w, 7); w.stalled(true, 0, false); unsigned b = wait(w, 0), c = wait(w, 0);
	  CHECK(a == 5 && b >= 10 && c >= 20, "resets that bring nothing come after %u, %u, %u s", a, b, c); }
	{ AnaTxWatch w {}; w.stalled(true, 7, false); wait(w, 7);          // the reset helped, and all frames left within the same second
	  w.stalled(false, 3, false); w.stalled(false, 3, false); unsigned s = wait(w, 3);
	  CHECK(s == 5, "the next stall after a reset that helped is seen after %u s, not 5", s); }
	{ AnaTxWatch w {}; w.stalled(true, 7, false); wait(w, 7); w.stalled(false, 0, false); w.stalled(true, 0, false); w.stalled(true, 2, false); unsigned s = wait(w, 2);
	  CHECK(s == 5, "a frame left a second later: %u s, not 5", s); }
	{ AnaTxWatch w {}; w.stalled(true, 7, false); unsigned at = 7, s[4];   // every reset lands on another value than 0 (AQ begins at the chip's tail), nothing is sent
	  for (auto &x : s) { x = wait(w, at); w.start = at += 9; w.stalled(true, at, false); }
	  CHECK(s[0] == 5 && s[1] >= 10 && s[2] >= 20 && s[3] >= 40, "a reset that lands elsewhere is no progress: %u, %u, %u, %u s", s[0], s[1], s[2], s[3]);
	  w.stalled(true, at + 1, false); unsigned y = wait(w, at + 1); CHECK(y == 5, "one frame from there is: %u s, not 5", y); }
	{ AnaTxWatch w {}; w.stalled(true, 7, false); unsigned at = 7, s[4];   // the same, and the driver sets its ring up a second time a second later (AQC107)
	  for (auto &x : s) { x = wait(w, at); for (int i = 0; i < 2; i++) { w.start = at += 9; w.stalled(true, at, false); } }
	  CHECK(s[1] >= 10 && s[2] >= 20 && s[3] >= 40, "two ring setups are no progress: %u, %u, %u, %u s", s[0], s[1], s[2], s[3]); }
	{ AnaTxWatch w {}; for (int i = 0; i < 100; i++) CHECK(!w.stalled(true, 7, true), "reset while the chip may wait"); }
	printf("tx_watch: %d failed\n", bad); return bad != 0;
}
