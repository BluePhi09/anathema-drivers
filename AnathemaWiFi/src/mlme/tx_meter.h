/*
 * How many data frames a card may have at once: no more than it sends in half a second, ANX_TX_LEAST at least. At the lowest rates a full
 * queue lasts longer than an access point waits for an answer to a new key (some 3 s, asking again every second), and the answer goes
 * through the same queue. On a fast link the limit is the ring but for ANX_TX_SPARE places. Those stay free of data, so that an answer to a
 * key, or the empty frame a driver asks a silent card with, finds room even when every other place is taken by a frame whose report was
 * lost.
 *
 * Measured only while the card is never empty, a fifth of a second at least at a time: a link that has little to send says nothing about
 * its speed. The caller serialises; NOW in milliseconds; answers to keys (EAPOL) and management frames don't ask for the limit.
 *
 *   a frame goes to a card that has none:  anx_tx_meter_begin(m, now)
 *   N frames are done, LEFT remain:        anx_tx_meter_done(m, n, left, now)
 *   a data frame, LEFT in the card:        wait when left >= m->limit
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_MLME_TX_METER_H
#define ANX_MLME_TX_METER_H
#include <stdint.h>

#define ANX_TX_LEAST 32
#define ANX_TX_SPARE 8
#define ANX_TX_WINDOW_MS 200
#define ANX_TX_AHEAD_MS 500

struct anx_tx_meter { uint32_t limit, most, n; uint64_t at; };

/* PLACES: how many frames the ring holds, some hundreds */
static inline void anx_tx_meter_init(struct anx_tx_meter *m, uint32_t places)
{
	m->most = places - ANX_TX_SPARE;
	m->limit = 2 * ANX_TX_LEAST;
	m->n = 0;
	m->at = 0;
}

static inline void anx_tx_meter_begin(struct anx_tx_meter *m, uint64_t now)
{
	m->at = now;
	m->n = 0;
}

static inline void anx_tx_meter_done(struct anx_tx_meter *m, uint32_t n, uint32_t left, uint64_t now)
{
	uint64_t ms = now - m->at;
	m->n += n;
	if (ms >= ANX_TX_WINDOW_MS) {
		uint64_t may = (uint64_t)m->n * ANX_TX_AHEAD_MS / ms;
		m->limit = may < ANX_TX_LEAST ? ANX_TX_LEAST : may > m->most ? m->most : (uint32_t)may;
		anx_tx_meter_begin(m, now);
	} else if (!left && m->n >= m->limit / 2 && m->limit < m->most) {       /* that many gone sooner than that */
		m->limit = m->limit * 2 < m->most ? m->limit * 2 : m->most;
	}
}
#endif
