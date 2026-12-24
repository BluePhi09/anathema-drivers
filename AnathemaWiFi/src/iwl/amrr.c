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
/* From OpenBSD's net80211/ieee80211_amrr.c 1.12; see amrr.h for what is different here. */
#include "amrr.h"

#define AMRR_MIN_SUCCESS_THRESHOLD	 1
#define AMRR_MAX_SUCCESS_THRESHOLD	15

#define is_success(a)	((a)->retrycnt < (a)->txcnt / 10)
#define is_failure(a)	((a)->retrycnt > (a)->txcnt / 3)
#define is_enough(a)	((a)->txcnt > 10)
#define is_min_rate(a)	((a)->rate == 0)
#define is_max_rate(a)	((a)->rate + 1 >= (a)->nrates)

void anx_amrr_init(struct anx_amrr *a, unsigned nrates)
{
	a->rate = 0;
	a->nrates = nrates;
	a->success = 0;
	a->recovery = 0;
	a->txcnt = a->retrycnt = 0;
	a->success_threshold = AMRR_MIN_SUCCESS_THRESHOLD;
}

/* what iwm(4) counts (iwm_rx_tx_cmd_single): a retried frame once, one that was given up twice */
void anx_amrr_tx_done(struct anx_amrr *a, int retried, int failed)
{
	a->txcnt++;
	if (failed)
		a->retrycnt++;
	if (retried)
		a->retrycnt++;
}

int anx_amrr_choose(struct anx_amrr *a)
{
	int need_change = 0;

	if (is_success(a) && is_enough(a)) {
		if (a->recovery)                /* the rate just tried works: earlier failures count no more */
			a->success_threshold = AMRR_MIN_SUCCESS_THRESHOLD;
		a->success++;
		if (a->success >= a->success_threshold && !is_max_rate(a)) {
			a->recovery = 1;
			a->success = 0;
			a->rate++;
			need_change = 1;
		} else {
			a->recovery = 0;
		}
	} else if (is_failure(a)) {
		a->success = 0;
		if (!is_min_rate(a)) {
			if (a->recovery) {
				/* the rate just tried did not work: wait longer before the next try */
				a->success_threshold *= 2;
				if (a->success_threshold > AMRR_MAX_SUCCESS_THRESHOLD)
					a->success_threshold = AMRR_MAX_SUCCESS_THRESHOLD;
			} else {
				a->success_threshold = AMRR_MIN_SUCCESS_THRESHOLD;
			}
			a->rate--;
			need_change = 1;
		}
		a->recovery = 0;
	}

	if (is_enough(a) || need_change)
		a->txcnt = a->retrycnt = 0;
	return need_change;
}
