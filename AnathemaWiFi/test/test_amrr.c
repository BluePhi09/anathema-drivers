/* SPDX-License-Identifier: BSD-3-Clause */
/* amrr.c on a link where everything above one rate is lost: it settles there, stays, and comes back */
#include <stdio.h>
#include "../src/iwl/amrr.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)

/* half a second of traffic: `frames` at the chosen rate, all retried when it is above `best` */
static int tick(struct anx_amrr *a, int frames, int best)
{
	for (int i = 0; i < frames; i++)
		anx_amrr_tx_done(a, (int)a->rate > best, 0);
	return anx_amrr_choose(a);
}

int main(void)
{
	struct anx_amrr a;
	int above = 0, at = 0;

	anx_amrr_init(&a, 12);
	CHECK(a.rate == 0);
	for (int i = 0; i < 11; i++)
		CHECK(tick(&a, 50, 11));                /* one step up at every tick */
	CHECK(a.rate == 11 && !tick(&a, 50, 11));       /* the fastest, and no further */

	for (int i = 0; i < 7; i++)
		CHECK(tick(&a, 50, 4));                 /* now only the five slowest work: down, one by one */
	CHECK(a.rate == 4);
	for (int i = 0; i < 200; i++) {
		tick(&a, 50, 4);
		above += a.rate > 4;
		at += a.rate == 4;
	}
	CHECK(above + at == 200 && above >= 1 && above <= 20);  /* tries the next one now and then, seldom */

	above = 0;
	while (a.rate < 11 && above++ < 100)
		tick(&a, 50, 11);
	CHECK(a.rate == 11 && above <= 15 + 11);        /* the loss is over: one long wait at most, then step by step */

	anx_amrr_init(&a, 12);
	for (int i = 0; i < 50; i++)
		CHECK(!tick(&a, 0, 11));                /* no traffic, no change */
	for (int i = 0; i < 5; i++)
		anx_amrr_tx_done(&a, 1, 1);
	CHECK(!anx_amrr_choose(&a) && a.rate == 0);     /* nothing below the slowest */
	anx_amrr_init(&a, 1);
	CHECK(!tick(&a, 50, 0) && a.rate == 0);
	if (!bad)
		printf("ok: rate adaptation\n");
	return bad;
}
