/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "../btsleep.h"
static int bad;
#define CHECK(x) do { if (!(x)) { printf("test_sleep.c:%d: %s\n", __LINE__, #x); bad = 1; } } while (0)

int main(void)
{
	struct btsleep s = { 0 };
	/* a port that keeps its adapter: never touched */
	for (int i = 0; i < 3; i++) {
		btsleep_down(&s, true, 0);
		CHECK(!btsleep_take(&s, true, 99999) && !btsleep_holds(&s, 1));
		btsleep_up(&s, true, true);
		CHECK(!s.lost);
	}
	/* called off, the adapter pulled out meanwhile: the sleep did not take it */
	btsleep_down(&s, true, 0); btsleep_up(&s, false, false); CHECK(!s.lost);
	/* no adapter, one plugged in during the sleep */
	btsleep_down(&s, false, 0); btsleep_given(&s); btsleep_up(&s, true, true); CHECK(!s.lost);
	/* awake, plugged in anew */
	btsleep_given(&s); CHECK(!s.lost);
	/* lost, the new one there only after the wake */
	struct btsleep t = s;
	btsleep_down(&t, true, 0); btsleep_up(&t, true, false); CHECK(t.lost);
	/* lost, the new one there before "has powered on": it is not held in this sleep, nor taken away */
	btsleep_down(&s, true, 0); btsleep_given(&s);
	CHECK(s.lost && !btsleep_holds(&s, 1) && !btsleep_take(&s, true, 99999)); btsleep_up(&s, true, true);
	CHECK(s.lost && !btsleep_holds(&s, 1));
	/* from then on: taken once, held through dark wakes, given back at the full wake */
	for (int i = 0; i < 3; i++) {
		uint64_t w = 1000 + BTSLEEP_WAIT_MS;
		btsleep_down(&s, true, 1000);
		CHECK(!btsleep_take(&s, false, 1000) && !btsleep_take(&s, false, w - 1) && !btsleep_holds(&s, w - 1));
		CHECK(btsleep_take(&s, false, w) && !btsleep_take(&s, false, w) && !btsleep_take(&s, true, w));
		btsleep_down(&s, true, w); CHECK(!btsleep_take(&s, true, w));
		CHECK(btsleep_holds(&s, w) && btsleep_holds(&s, 1000 + BTSLEEP_HOLD_MS - 1) && !btsleep_holds(&s, 1000 + BTSLEEP_HOLD_MS));
		btsleep_up(&s, true, false);
		CHECK(!btsleep_holds(&s, w) && s.lost);
	}
	/* certain before the time is up: at once */
	btsleep_down(&s, true, 0); CHECK(btsleep_take(&s, true, 1) && btsleep_holds(&s, 1)); btsleep_up(&s, true, false);
	/* called off before the time is up: never touched, however late one asks; the next sleep counts anew */
	btsleep_down(&s, true, 0); btsleep_up(&s, false, true);
	CHECK(!btsleep_take(&s, false, 99999) && !btsleep_take(&s, true, 99999) && !btsleep_holds(&s, 1));
	btsleep_down(&s, true, 50000); CHECK(!btsleep_take(&s, false, 50001));
	/* pulled and put in again before that: not held */
	btsleep_given(&s); CHECK(!btsleep_holds(&s, 50002)); btsleep_up(&s, true, true);
	/* called off after it was taken: given back at once */
	btsleep_down(&s, true, 0); CHECK(btsleep_take(&s, true, 1)); btsleep_up(&s, false, false); CHECK(!btsleep_holds(&s, 1));
	/* could not be taken: nothing is held */
	btsleep_down(&s, true, 0); CHECK(btsleep_take(&s, true, 1)); btsleep_failed(&s); CHECK(!btsleep_holds(&s, 1)); btsleep_up(&s, true, false);
	/* none there at "will sleep", one arrives before the machine is off: held */
	btsleep_down(&s, false, 0); CHECK(!btsleep_take(&s, true, 1) && btsleep_holds(&s, 1));
	if (!bad) puts("sleep ok");
	return bad;
}
