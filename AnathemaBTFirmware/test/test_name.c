/* SPDX-License-Identifier: MIT */
/* btname.h: when a test machine's adapter carries the other name, and when it gets its own back */
#include <stdio.h>
#include "../btname.h"

int main(void)
{
	unsigned bad = 0, n = 0;
#define IS(what, want) do { n++; if ((what) != (want)) bad++, printf("BAD line %d: " #what "\n", __LINE__); } while (0)
	for (int i = 0; i < 16; i++)            /* only in a VM, not switched off, one value or both missing */
		IS(btname_wanted(i & 1, i & 2, i & 4, i & 8), i == 1 || i == 5 || i == 9);
	IS(btname_next(false, false, false, 0), BTNAME_WAIT);
	IS(btname_next(false, true, false, 1000), BTNAME_WAIT);
	IS(btname_next(false, false, true, BTNAME_MS - 1), BTNAME_WAIT);
	IS(btname_next(false, true, true, 0), BTNAME_BACK_WRITTEN);
	IS(btname_next(false, true, true, BTNAME_MS), BTNAME_BACK_WRITTEN);
	IS(btname_next(false, false, false, BTNAME_MS), BTNAME_BACK_LATE);
	IS(btname_next(false, true, false, BTNAME_MS), BTNAME_BACK_LATE);
	IS(btname_next(true, true, true, BTNAME_MS), BTNAME_LEFT);
	IS(btname_next(true, false, false, 0), BTNAME_LEFT);
	printf("name: %u checks, %u failed\n", n, bad);
	return bad != 0;
}
