/* ath9k_rate.c: see ath9k_rate.h. Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#include "ath9k_rate.h"

#define PERIOD_MS 100
#define PROBE_EVERY 16		/* frames or aggregates between two attempts at another rate */
#define UNKNOWN 0xffff

static const struct a9k_rate legacy_rates[12] = {
	{ 0x1b, .cck = true, .kbps100 = 10 }, { 0x1a, .cck = true, .kbps100 = 20 }, { 0x19, .cck = true, .kbps100 = 55 }, { 0x18, .cck = true, .kbps100 = 110 },
	{ 0x0b, .kbps100 = 60 }, { 0x0f, .kbps100 = 90 }, { 0x0a, .kbps100 = 120 }, { 0x0e, .kbps100 = 180 },
	{ 0x09, .kbps100 = 240 }, { 0x0d, .kbps100 = 360 }, { 0x08, .kbps100 = 480 }, { 0x0c, .kbps100 = 540 },
};
static const uint16_t bits20[8] = { 26, 52, 78, 104, 156, 208, 234, 260 }, bits40[8] = { 54, 108, 162, 216, 324, 432, 486, 540 };

static uint32_t symbol_bits(const struct a9k_rate *r) { return (uint32_t)(r->ht40 ? bits40 : bits20)[r->code & 7] * ((r->code >> 3 & 3) + 1u); }

static void put(struct a9k_rates *t, struct a9k_rate r)
{
	int i = t->n;
	if (t->n == A9K_RATES)
		return;
	for (; i > 0 && t->r[i - 1].kbps100 > r.kbps100; i--)
		t->r[i] = t->r[i - 1];
	t->r[i] = r;
	t->n++;
}

void a9k_rates_init(struct a9k_rates *t, uint16_t legacy, uint16_t basic, const uint8_t mcs[3], bool ht40, bool sgi)
{
	*t = (struct a9k_rates){ 0 };
	if (!(legacy & 0xfff))
		legacy = basic & 0xfff ? basic : 0x010;		/* 6 Mbit/s: every band has it */
	if (!(basic & legacy))
		basic = legacy;
	basic &= legacy;
	t->basic = legacy_rates[__builtin_ctz(basic)];
	t->rts_code = t->basic.code;
	for (int i = 0; i < 12; i++)
		if ((basic >> i & 1) && legacy_rates[i].kbps100 <= 240)
			t->rts_code = legacy_rates[i].code;	/* (OFDM comes later in the table: preferred, as the frames behind it are) */
	for (int s = 0; mcs && s < 3; s++)
		for (int m = 0; m < 8; m++)
			if (mcs[s] >> m & 1) {
				struct a9k_rate r = { .code = (uint8_t)(0x80 | s << 3 | m), .ht = true, .ht40 = ht40, .sgi = sgi };
				/* 4 us a symbol, 3.6 with the short interval */
				r.kbps100 = (uint16_t)(symbol_bits(&r) * 10 / (sgi ? 36 : 40) * 10 + symbol_bits(&r) * 10 % (sgi ? 36 : 40) * 10 / (sgi ? 36 : 40));
				put(t, r);
			}
	for (int i = 0; i < 12 && !t->n; )
		for (; i < 12; i++)
			if (legacy >> i & 1)
				put(t, legacy_rates[i]);
	for (int i = 0; i < A9K_RATES; i++)
		t->part[i] = UNKNOWN;
	/* a third of the way up until there is something to go by; trying the neighbours leads away from there in tenths of a second */
	t->best = (uint8_t)(t->n / 3);
	t->second = t->best ? (uint8_t)(t->best - 1) : 0;
	t->safe = 0;
}

const struct a9k_rate *a9k_rate_at(const struct a9k_rates *t, uint8_t place) { return place < t->n ? &t->r[place] : &t->basic; }

/* data across: what arrives of it. A rate that loses nine of ten isn't worth its place whatever the product says */
static uint32_t worth(const struct a9k_rates *t, int i) { return t->part[i] == UNKNOWN || t->part[i] < 100 ? 0 : (uint32_t)t->part[i] * t->r[i].kbps100; }

bool a9k_rates_update(struct a9k_rates *t, uint64_t now_ms)
{
	int best = -1, second = -1, safe = -1;
	bool news = false;
	if (now_ms < t->next_ms)
		return false;
	t->next_ms = now_ms + PERIOD_MS;
	for (int i = 0; i < t->n; i++) {
		if (t->tried[i]) {
			uint32_t p = (uint32_t)((uint64_t)t->ok[i] * 1000 / t->tried[i]);
			p = p > 1000 ? 1000 : p;
			t->part[i] = (uint16_t)(t->part[i] == UNKNOWN ? p : p > t->part[i] ? (t->part[i] + p) / 2 : (t->part[i] * 3u + p) / 4);
			t->tried[i] = t->ok[i] = 0;
			news = true;
		}
	}
	if (!news)
		return false;
	for (int i = 0; i < t->n; i++)
		if (worth(t, i) && (best < 0 || worth(t, i) >= worth(t, best)))
			best = i;
	if (best < 0) {						/* nothing gets through at all: down, step by step */
		t->best = t->best ? (uint8_t)(t->best - 1) : 0;
		t->second = t->best ? (uint8_t)(t->best - 1) : 0;
		t->safe = 0;
		return true;
	}
	for (int i = 0; i < t->n; i++) {
		if (i != best && worth(t, i) && (second < 0 || worth(t, i) >= worth(t, second)))
			second = i;
		if (i <= best && t->part[i] != UNKNOWN && t->part[i] >= 900)
			safe = i;				/* the fastest that hardly ever fails */
	}
	t->best = (uint8_t)best;
	t->second = (uint8_t)(second >= 0 ? second : best ? best - 1 : 0);
	t->safe = (uint8_t)(safe >= 0 && safe < best ? safe : best > 2 ? best / 2 : 0);
	return true;
}

void a9k_rates_pick(struct a9k_rates *t, bool aggr, struct a9k_choice *c)
{
	uint8_t first = t->best, next = t->second;
	if (++t->since_probe >= PROBE_EVERY && t->n > 1) {
		/* above, two above, below: in turn. Far above is a waste; what is worth it gets there by steps */
		static const int8_t step[4] = { 1, 2, 1, -1 };
		int p = t->best + step[t->probe_at++ & 3];
		t->since_probe = 0;
		if (p >= 0 && p < t->n) {
			first = (uint8_t)p;
			next = t->best;
		}
	}
	*c = (struct a9k_choice){ { first, next, t->safe, A9K_BASIC }, { 3, 3, 3, 3 } };
	if (first != t->best)
		c->tries[0] = 1;
	if (aggr && t->r[0].ht) {				/* an aggregate has HT rates only */
		c->tries[2] = 4;
		c->tries[3] = 0;
	}
}

void a9k_rates_report(struct a9k_rates *t, const struct a9k_choice *c, int series, int failed_there, bool arrived, unsigned frames, unsigned acked)
{
	for (int i = 0; i <= series && i < 4; i++) {
		unsigned n = i < series ? c->tries[i] : (unsigned)failed_there + (arrived ? 1 : 0);
		if (c->rate[i] >= t->n || !c->tries[i])
			continue;
		if (n > c->tries[i])
			n = c->tries[i];
		t->tried[c->rate[i]] += n * frames;
		if (i == series && arrived)
			t->ok[c->rate[i]] += acked;
	}
}

uint32_t a9k_rate_us(const struct a9k_rate *r, uint32_t bytes)
{
	uint32_t bits = bytes * 8;
	if (r->ht) {
		uint32_t s = (r->code >> 3 & 3) + 1u, n = (bits + 22 + symbol_bits(r) - 1) / symbol_bits(r);
		/* mixed format: 20 us as of old, HT-SIG 8, STF 4, a training field of 4 for each stream (4 of them for three) */
		return 32 + 4 * (s == 3 ? 4 : s) + (r->sgi ? (n * 36 + 9) / 10 : n * 4);
	}
	if (r->cck)
		return 192 + (bits * 10 + r->kbps100 - 1) / r->kbps100;		/* the long preamble */
	return 20 + 4 * ((bits + 22 + r->kbps100 * 4u / 10 - 1) / (r->kbps100 * 4u / 10));
}

uint32_t a9k_aggr_most(const struct a9k_rates *t, const struct a9k_choice *c, uint8_t peer_factor)
{
	uint32_t most = (8192u << (peer_factor > 3 ? 3 : peer_factor)) - 1;
	for (int i = 0; i < 4; i++) {
		const struct a9k_rate *r = a9k_rate_at(t, c->rate[i]);
		uint32_t n = (uint32_t)((uint64_t)(A9K_AIR_US - 48 - 8) * r->kbps100 / 80);
		if (c->tries[i] && n < most)
			most = n;
	}
	return most;
}

uint8_t a9k_delims(const struct a9k_rates *t, const struct a9k_choice *c, uint16_t air, uint8_t density, bool encrypted, bool first_rts)
{
	static const uint8_t quarter_us[8] = { 0, 1, 2, 4, 8, 16, 32, 64 };
	uint32_t n = air + 4u < 256 ? (256 - air - 4u) >> 2 : 0, fastest = 0, apart;	/* the card can't fetch short frames fast enough */
	if (encrypted)
		n += 10;					/* nor its cipher keep up */
	if (first_rts && n < 60)
		n = 60;
	for (int i = 0; i < 4; i++)
		if (c->tries[i] && a9k_rate_at(t, c->rate[i])->kbps100 > fastest)
			fastest = a9k_rate_at(t, c->rate[i])->kbps100;
	/* what the peer asks between the starts of two frames, in bytes at the fastest rate */
	apart = (quarter_us[density & 7] * fastest + 319) / 320;
	if (apart > air && n < (apart - air + 3) / 4)
		n = (apart - air + 3) / 4;
	return (uint8_t)(n > 255 ? 255 : n);
}

void a9k_window_add(struct a9k_window *w, uint16_t sn)
{
	uint16_t d;
	if (!w->open)
		w->base = sn;
	d = a9k_sn_diff(sn, w->base);
	if (d < 64)
		w->open |= 1ull << d;
}
void a9k_window_done(struct a9k_window *w, uint16_t sn)
{
	uint16_t d = a9k_sn_diff(sn, w->base);
	if (d < 64)
		w->open &= ~(1ull << d);
	while (w->open && !(w->open & 1)) {
		w->open >>= 1;
		w->base = (w->base + 1) & 0xfff;
	}
}
