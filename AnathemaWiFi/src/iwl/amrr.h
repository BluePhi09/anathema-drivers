/*
 * Copyright (c) 2006
 *	Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
/*
 * Adaptive Multi Rate Retry, from OpenBSD's net80211/ieee80211_amrr.h 1.4 and .c 1.12:
 *
 * "IEEE 802.11 Rate Adaptation: A Practical Approach"
 *  Mathieu Lacage, Hossein Manshaei, Thierry Turletti
 *  INRIA Sophia - Projet Planete
 *  http://www-sop.inria.fr/rapports/sophia/RR-5208.html
 *
 * Changed here: the rate is an index into the caller's list (slowest first) kept in the state, instead of the rate set
 * of a net80211 node; and when a higher rate turns out to work, the wait before the next try goes back to its minimum.
 * Upstream keeps it, so after a bad spell the way back up takes 7.5 s per rate. For firmware that leaves the choice of
 * rate to the driver.
 */
#ifndef ANX_AMRR_H
#define ANX_AMRR_H

struct anx_amrr {
	unsigned rate, nrates;          /* the rate in use, 0 to nrates - 1 */
	unsigned success;
	unsigned recovery;
	unsigned success_threshold;
	unsigned txcnt;
	unsigned retrycnt;
};

#ifdef __cplusplus
extern "C" {
#endif
/* starts at the slowest rate, as net80211 does after an association */
void anx_amrr_init(struct anx_amrr *a, unsigned nrates);
/* a frame sent at the current rate is done: whether it was sent again, and whether it never got through */
void anx_amrr_tx_done(struct anx_amrr *a, int retried, int failed);
/* every 500 ms: whether a->rate changed */
int anx_amrr_choose(struct anx_amrr *a);
#ifdef __cplusplus
}
#endif
#endif
