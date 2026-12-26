/* host test of ath9k_rate.c. Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#include "../../src/ath9k/ath9k_rate.h"
#include <stdio.h>
#include <stdlib.h>
static int bad;
#define CHECK(c) do { if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static const uint8_t one[3] = { 0xff }, two[3] = { 0xff, 0xff }, three[3] = { 0xff, 0xff, 0xff };

/* a link where rate i arrives with chance p(i): how fast is it after S seconds of single frames or aggregates? */
static double run(struct a9k_rates *t, const double *p, int frames, int rounds, uint64_t *now)
{
	double sent = 0, us = 0;
	const uint64_t start = *now;
	for (int i = 0; i < rounds; i++) {
		struct a9k_choice c;
		int s, f = 0, got = 0;
		bool arrived = false;
		a9k_rates_pick(t, frames > 1, &c);
		for (s = 0; s < 4 && !arrived; s++)
			for (f = 0; f < c.tries[s] && !arrived; f++) {
				double q = c.rate[s] == A9K_BASIC ? 1 : p[c.rate[s]];
				us += a9k_rate_us(a9k_rate_at(t, c.rate[s]), 1500u * (unsigned)frames) + 100;
				got = 0;
				for (int k = 0; k < frames; k++)
					got += drand48() < q;
				arrived = got > 0;
			}
		s--;
		if (!arrived) { while (s > 0 && !c.tries[s]) s--; f = c.tries[s] + 1; }
		a9k_rates_report(t, &c, s, f - 1, arrived, (unsigned)frames, (unsigned)got);
		sent += got;
		while (us / 1000 > (double)(*now - start)) (*now)++;
		a9k_rates_update(t, *now);
	}
	return sent * 12000 / us;
}

int main(void)
{
	struct a9k_rates t;
	struct a9k_choice c;
	double p[A9K_RATES], v;
	uint64_t now = 0;
	srand48(7);
	/* the table: numbers from the standard, 802.11-2016 tables 19-27 to 19-32 and 17-4 */
	a9k_rates_init(&t, 0xfff, 0x00f, one, false, false);
	CHECK(t.n == 8 && t.r[0].kbps100 == 65 && t.r[7].kbps100 == 650 && t.r[7].code == 0x87);
	CHECK(t.basic.code == 0x1b && t.rts_code == 0x18);
	a9k_rates_init(&t, 0xfff, 0x15f, two, true, true);
	CHECK(t.n == 16 && t.r[15].kbps100 == 3000 && t.r[0].kbps100 == 150 && t.r[15].code == 0x8f && t.rts_code == 0x09);
	for (int i = 1; i < t.n; i++) CHECK(t.r[i].kbps100 >= t.r[i - 1].kbps100);
	a9k_rates_init(&t, 0xff0, 0x150, three, true, false);
	CHECK(t.n == 24 && t.r[23].kbps100 == 4050 && t.r[23].code == 0x97 && t.basic.code == 0x0b);
	a9k_rates_init(&t, 0xfff, 0, NULL, false, false);
	CHECK(t.n == 12 && t.r[11].code == 0x0c && t.r[0].code == 0x1b && t.r[3].code == 0x0b && t.r[5].code == 0x18);
	a9k_rates_init(&t, 0, 0, NULL, false, false);
	CHECK(t.n == 1 && t.basic.code == 0x0b);
	a9k_rates_pick(&t, false, &c);
	CHECK(c.rate[0] == 0 && c.tries[0]);
	/* times: 1536 bytes at 54: 248 us; 14 bytes at 1: 304; 1500 at MCS 7 of 20 MHz: 36 + 47 symbols */
	CHECK(a9k_rate_us(&(struct a9k_rate){ 0x0c, .kbps100 = 540 }, 1536) == 248);
	CHECK(a9k_rate_us(&(struct a9k_rate){ 0x1b, .cck = true, .kbps100 = 10 }, 14) == 304);
	CHECK(a9k_rate_us(&(struct a9k_rate){ 0x87, .ht = true, .kbps100 = 650 }, 1500) == 36 + 47 * 4);
	CHECK(a9k_rate_us(&(struct a9k_rate){ 0x0b, .kbps100 = 60 }, 14) == 44);
	/* links: good to the top; good to the middle; a cliff that moves; nothing at all */
	a9k_rates_init(&t, 0xfff, 0x00f, one, true, true);
	for (int i = 0; i < 32; i++) p[i] = 0.98;
	run(&t, p, 16, 2000, &now); v = run(&t, p, 16, 2000, &now);
	CHECK(t.best == 7); CHECK(v > 125);
	printf("top: %.0f Mbit/s at %u\n", v, t.best);
	for (int i = 0; i < 32; i++) p[i] = i <= 4 ? 0.97 : i == 5 ? 0.5 : 0;
	run(&t, p, 16, 1000, &now); v = run(&t, p, 16, 2000, &now);
	CHECK(t.best == 4); CHECK(v > 70);
	printf("middle: %.0f Mbit/s at %u\n", v, t.best);
	for (int i = 0; i < 32; i++) p[i] = i == 0 ? 0.9 : 0;
	run(&t, p, 1, 300, &now); v = run(&t, p, 1, 1000, &now);
	CHECK(t.best == 0); CHECK(v > 7);
	if (getenv("V")) for (int i = 0; i < 8; i++) printf("part %d %u\n", i, t.part[i]);
	printf("low: %.1f Mbit/s at %u\n", v, t.best);
	for (int i = 0; i < 32; i++) p[i] = 0;
	run(&t, p, 1, 300, &now); CHECK(t.best == 0);
	for (int i = 0; i < 32; i++) p[i] = 0.99;
	run(&t, p, 1, 3000, &now); CHECK(t.best == 7);
	/* aggregates: never longer on the air than allowed, at any rate they may be sent at; HT rates only */
	for (int k = 0; k < 20000; k++) {
		uint32_t most;
		a9k_rates_init(&t, 0xfff, 0x00f, k % 3 ? k % 3 > 1 ? three : two : one, k >> 2 & 1, k >> 3 & 1);
		t.best = (uint8_t)(lrand48() % t.n); t.second = (uint8_t)(lrand48() % t.n); t.safe = (uint8_t)(lrand48() % t.n);
		a9k_rates_pick(&t, true, &c);
		most = a9k_aggr_most(&t, &c, (uint8_t)(k & 3));
		CHECK(most < 8192u << (k & 3));
		for (int i = 0; i < 4; i++) if (c.tries[i]) { CHECK(a9k_rate_at(&t, c.rate[i])->ht); CHECK(a9k_rate_us(a9k_rate_at(&t, c.rate[i]), most) <= A9K_AIR_US); }
	}
	/* distances: two frames never start closer together than the peer asks */
	for (int k = 0; k < 200000; k++) {
		uint16_t air = (uint16_t)(30 + lrand48() % 1600);
		uint8_t dens = (uint8_t)(lrand48() & 7), d;
		static const double us[8] = { 0, .25, .5, 1, 2, 4, 8, 16 };
		a9k_rates_init(&t, 0xfff, 0x00f, three, true, true);
		t.best = (uint8_t)(lrand48() % t.n);
		a9k_rates_pick(&t, true, &c);
		d = a9k_delims(&t, &c, air, dens, k & 1, k & 2);
		if (d < 255) CHECK(a9k_aggr_part(air, d, false) * 8 / (a9k_rate_at(&t, c.rate[0])->kbps100 / 10.0) >= us[dens] - 0.01);
		if (k & 2) CHECK(d >= 60);
		if (k & 1) CHECK(d >= 10);
		CHECK(air + 4 + d * 4 >= 253);
	}
	CHECK(a9k_aggr_part(101, 3, false) == 4 + 104 + 12 && a9k_aggr_part(101, 3, true) == 105);
	/* the window, against a plain list, over the end of the numbers */
	for (int k = 0; k < 300; k++) {
		struct a9k_window w = { 0, 60, 0 };
		uint8_t open[4096] = { 0 };
		uint16_t next = (uint16_t)(lrand48() & 0xfff), first = next;
		for (int i = 0; i < 600; i++) {
			if (lrand48() % 3 && a9k_window_room(&w, next)) {
				a9k_window_add(&w, next); open[next] = 1; next = (next + 1) & 0xfff;
			} else if (w.open) {
				uint16_t sn = (uint16_t)((w.base + lrand48() % 60) & 0xfff);
				if (open[sn]) { open[sn] = 0; a9k_window_done(&w, sn); }
			}
			while (first != next && !open[first]) first = (first + 1) & 0xfff;
			if (first != next) { CHECK(w.open & 1); CHECK(w.base == first); CHECK(a9k_sn_diff(next, first) <= 60); }
			else CHECK(!w.open);
		}
	}
	CHECK(a9k_acked(4090, 1ull << 10, 4)); CHECK(!a9k_acked(4090, 1ull << 10, 5)); CHECK(!a9k_acked(4, ~0ull, 3)); CHECK(!a9k_acked(4, ~0ull, 68));
	printf(bad ? "test_rate: %d FAILED\n" : "test_rate: passed\n", bad);
	return bad != 0;
}
