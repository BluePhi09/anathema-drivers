// SPDX-License-Identifier: MIT
// How long may a call wait (net_card.h)? On a made-up clock: a register access costs `dear` microseconds, a pause may last longer than asked for.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
static uint64_t now, oversleep, paused;      // nanoseconds
uint64_t mach_absolute_time() { return now; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
#define IODelay(us) (now += (us) * 1000ull)
#define IOSleep(ms) (now += (ms) * 1000000ull + oversleep, paused += oversleep)
#include "../net_card.h"
static volatile uint32_t reg = 1; static int bad;
static void check(bool ok, const char *what, double v) { if (!ok) { printf("FAIL  %s (%.1f)\n", what, v); bad++; } }
static double lasts(uint32_t ms, uint32_t wait, uint32_t dear) {      // a loop that never gets its answer, in ms, without the time slept too long
	AnaCard c = {}; c.alive = &reg; uint64_t t = now; paused = 0; anaBegin(&c, ms);
	while (anaInTime(&c)) { now += dear * 1000ull; anaWait(&c, wait); }
	return (now - t - paused) / 1e6;
}
int main() {
	for (uint32_t dear : {0u, 1u, 30u, 300u}) for (uint32_t wait : {1u, 10u, 100u, 5000u}) {
		oversleep = 0; double d = lasts(1700, wait, dear); check(d > 1690 && d < 1720, "1700 ms last 1700 ms", d);
		oversleep = 9000000; d = lasts(1700, wait, dear); check(d > 1690 && d < 1720, "also when every pause lasts 9 ms too long", d);
	}
	AnaCard c = {}; c.alive = &reg; anaBegin(&c, 200); now += 5000000000ull; anaWait(&c, 10);
	check(anaInTime(&c) && c.left > 170000, "a processor away for 5 s does not use the time up", c.left / 1e3);
	anaBegin(&c, 1700); reg = 0xffffffff; c.gone = false; int n = 0; while (anaInTime(&c)) { now += 300000; anaWait(&c, 10); n++; }
	check(c.gone && n <= 5, "slow registers and a card that is gone: seen after about a millisecond", n);
	printf("net_card: %d failed\n", bad);
	return bad != 0;
}
