/*
 * ath9k_rate.h: which rate a frame goes out at, and how frames are put together to an aggregate. Nothing but arithmetic: no hardware, no
 * system, so that test/ath9k/test_rate.c can check all of it.
 *
 * The card takes up to four rates with a number of tries for each ("series") and says which one got through. Every rate has a share of
 * frames that arrived, a moving average over the last tenths of a second; the best is the one that brings the most data across, and now
 * and then a frame tries a neighbour.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ATH9K_RATE_H
#define ATH9K_RATE_H
#include <stdint.h>
#include <stdbool.h>

#define A9K_RATES 32
#define A9K_AIR_US 4000		/* an aggregate is on the air no longer than this [the limit in the regulations; 9.7 ms in the standard] */

struct a9k_rate { uint8_t code; bool ht, ht40, sgi, cck; uint16_t kbps100; };	/* kbps100: in 100 kbit/s */
struct a9k_rates {
	struct a9k_rate r[A9K_RATES];	/* sorted, slowest first */
	uint8_t n, best, second, safe, rts_code, probe_at, since_probe;
	struct a9k_rate basic;		/* what everybody understands: management, keys, the last resort */
	uint16_t part[A9K_RATES];	/* per mille that arrived; 0xffff: never tried */
	uint32_t tried[A9K_RATES], ok[A9K_RATES];
	uint64_t next_ms;
};
struct a9k_choice { uint8_t rate[4], tries[4]; };		/* rate: a place in r[], or A9K_BASIC */
#define A9K_BASIC 0xff

/* LEGACY: a mask of 1 2 5.5 11 6 9 12 18 24 36 48 54, the 5 GHz band has only the last eight (bits 4 to 11) */
void a9k_rates_init(struct a9k_rates *t, uint16_t legacy, uint16_t basic, const uint8_t mcs[3], bool ht40, bool sgi);
bool a9k_rates_update(struct a9k_rates *t, uint64_t now_ms);
void a9k_rates_pick(struct a9k_rates *t, bool aggr, struct a9k_choice *c);
void a9k_rates_report(struct a9k_rates *t, const struct a9k_choice *c, int series, int failed_there, bool arrived, unsigned frames, unsigned acked);
const struct a9k_rate *a9k_rate_at(const struct a9k_rates *t, uint8_t place);

uint32_t a9k_rate_us(const struct a9k_rate *r, uint32_t bytes);		/* preamble and all */
uint32_t a9k_aggr_most(const struct a9k_rates *t, const struct a9k_choice *c, uint8_t peer_factor);	/* bytes, for every rate chosen */
/* empty delimiters behind a frame of AIR bytes. FIRST_RTS: the first one after an RTS on the chips that need more there */
uint8_t a9k_delims(const struct a9k_rates *t, const struct a9k_choice *c, uint16_t air, uint8_t density, bool encrypted, bool first_rts);
/* what this frame adds to an aggregate; without what comes behind it for the last one */
static inline uint32_t a9k_aggr_part(uint16_t air, uint8_t delims, bool last) { return 4u + (last ? air : ((air + 3u) & ~3u) + delims * 4u); }

/* ---- the window of a block ack session, on the sender's side ---- */
struct a9k_window { uint16_t base, size; uint64_t open; };	/* OPEN: bit 0 is BASE: given to the card or waiting to be sent again */
static inline uint16_t a9k_sn_diff(uint16_t a, uint16_t b) { return (uint16_t)((a - b) & 0xfff); }
static inline bool a9k_window_room(const struct a9k_window *w, uint16_t next) { return !w->open || a9k_sn_diff(next, w->base) < w->size; }
void a9k_window_add(struct a9k_window *w, uint16_t sn);
void a9k_window_done(struct a9k_window *w, uint16_t sn);
/* does a block ack that starts at START have SN? */
static inline bool a9k_acked(uint16_t start, uint64_t map, uint16_t sn) { uint16_t d = a9k_sn_diff(sn, start); return d < 64 && (map >> d & 1); }
#endif
