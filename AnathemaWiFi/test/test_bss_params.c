/* SPDX-License-Identifier: MIT */
/* host test: what the driver reads from a beacon's elements (src/iwl/bss_params.c) */
#include <stdio.h>
#include "../src/iwl/bss_params.h"

static int fails;
#define IS(what, got, want) do { if ((got) != (want)) { \
	printf("FAIL %s: 0x%x, want 0x%x\n", what, (unsigned)(got), (unsigned)(want)); fails++; } } while (0)

int main(void)
{
	struct anx_bss_params p, q;
	/* 802.11b/g as most access points have it: 1, 2, 5.5, 11 basic; DTIM 2; no 802.11b station about */
	static const uint8_t bg[] = { 0, 1, 'x', 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 3, 1, 6, 5, 4, 1, 2, 0, 0,
	    42, 1, 0, 50, 4, 48, 72, 96, 108 };
	anx_bss_params_parse(&p, bg, sizeof bg, 0x0421, 6);
	IS("bg cck", p.ackCck, 0xf); IS("bg ofdm", p.ackOfdm, 0x15); IS("bg lowest", p.lowestBasic, 2);
	IS("bg protect", p.erpProtect, 0); IS("bg slot", p.shortSlot, 1); IS("bg preamble", p.shortPreamble, 1);
	IS("bg dtim", p.dtimPeriod, 2); IS("bg count", p.dtimCount, 1); IS("bg csa", p.csa, 0);
	/* low rates off, an 802.11b station in range, long preambles */
	static const uint8_t g[] = { 1, 4, 0x98, 36, 0xb0, 72, 42, 1, 0x07 };
	anx_bss_params_parse(&q, g, sizeof g, 0x0021, 11);
	IS("g cck", q.ackCck, 0xf); IS("g ofdm", q.ackOfdm, 0x15); IS("g lowest", q.lowestBasic, 24);
	IS("g protect", q.erpProtect, 1); IS("g slot", q.shortSlot, 0); IS("g preamble", q.shortPreamble, 0);
	IS("g dtim", q.dtimPeriod, 1); IS("differ", anx_bss_params_differ(&p, &q), 1);
	/* only 5.5 and 11 basic: 1 and 2 are mandatory below them */
	static const uint8_t b[] = { 1, 4, 2, 4, 0x8b, 0x96 };
	anx_bss_params_parse(&p, b, sizeof b, 0, 1);
	IS("b cck", p.ackCck, 0xf); IS("b lowest", p.lowestBasic, 11);
	static const uint8_t one[] = { 1, 4, 0x82, 4, 11, 22 };
	anx_bss_params_parse(&p, one, sizeof one, 0, 1);
	IS("1 Mb/s only", p.ackCck, 0x1);
	/* 5 GHz, 54 Mb/s basic as well, a switch to channel 52 announced, nobody may send; a membership selector; cut short */
	static const uint8_t a[] = { 1, 5, 0x8c, 0x98, 0xb0, 0xec, 0xff, 42, 1, 2, 37, 3, 1, 52, 4, 5, 9, 1 };
	anx_bss_params_parse(&p, a, sizeof a, 0, 36);
	IS("a cck", p.ackCck, 0); IS("a ofdm", p.ackOfdm, 0x95); IS("a lowest", p.lowestBasic, 12);
	IS("a slot", p.shortSlot, 1); IS("a protect", p.erpProtect, 0); IS("a csa", p.csa && p.csaQuiet, 1);
	IS("a csa channel", p.csaChannel, 52); IS("a csa count", p.csaCount, 4); IS("a dtim", p.dtimPeriod, 1);
	static const uint8_t x[] = { 60, 4, 0, 115, 149, 3 };
	anx_bss_params_parse(&p, x, sizeof x, 0, 36);
	IS("extended csa", p.csaChannel, 149); IS("extended csa quiet", p.csaQuiet, 0);
	anx_bss_params_parse(&p, NULL, 0, 0, 6);
	IS("nothing", p.lowestBasic, 2); IS("nothing cck", p.ackCck, 0xf);
	printf("%s: what a beacon asks for\n", fails ? "FAILED" : "ok");
	return fails != 0;
}
