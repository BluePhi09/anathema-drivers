/*
 * A link whose packet numbers are lost. A receiver refuses every frame whose number is not above the highest one it took. One frame with
 * a damaged number, far too high, that gets through (its header lay in memory when it was damaged, long after the card had
 * checked it) and every genuine frame after it is a replay: the link stays up, and nothing comes in, for as long as the key lives.
 *
 * No number is ever forgiven here. When one counter has refused ANX_ROW frames one after the other without taking any, and more
 * come in ANX_ROW_SECONDS different seconds, the link has to be made anew, with new keys. Only frames count that were never
 * taken (anx_ccmp_replay_skipped): sending recorded ones again must not throw anybody off his network. Each time doubles the wait for the next, up to ANX_ROW_MOST: an
 * access point that numbers one kind of its frames wrongly must not cost the rest of the link every few seconds.
 *
 * Plain C, the caller serialises. Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_REPLAY_ROW_H
#define ANX_REPLAY_ROW_H
#include "ccmp_replay.h"

enum { ANX_ROW = 16, ANX_ROW_SECONDS = 5, ANX_ROW_MOST = 640 };

struct anx_replay_row {
	uint8_t row[2][ANX_CCMP_NCTR];          /* refused since the last one taken: [0] pairwise key, [1] group key */
	uint8_t came;                           /* one more since the last second */
	uint16_t seconds, wait;                 /* WAIT: 0 before the first time */
	uint64_t at;                            /* anx_replay_row_refused() */
};

/* a new link */
static inline void anx_replay_row_anew(struct anx_replay_row *r)
{
	for (int i = 0; i < ANX_CCMP_NCTR; i++)
		r->row[0][i] = r->row[1][i] = 0;
	r->seconds = 0;
	r->came = 0;
}

/* a frame that K was asked about: COUNTER of anx_ccmp_replay_counter(), its number, whether it was taken */
static inline void anx_replay_row_note(struct anx_replay_row *r, const struct anx_ccmp_replay *k, int group, int counter, uint64_t pn, int fresh)
{
	uint8_t *n;
	if (counter < 0 || counter >= ANX_CCMP_NCTR || (!fresh && !anx_ccmp_replay_skipped(k, counter, pn)))
		return;
	n = &r->row[!!group][counter];
	*n = fresh ? 0 : *n < ANX_ROW ? *n + 1 : ANX_ROW;
	r->came |= *n >= ANX_ROW;
}

/* once a second. True: make the link anew (said once, then it counts from the beginning) */
static inline int anx_replay_row_second(struct anx_replay_row *r)
{
	int lost = 0;
	for (int g = 0; g < 2; g++)
		for (int i = 0; i < ANX_CCMP_NCTR; i++)
			lost |= r->row[g][i] >= ANX_ROW;
	r->seconds = lost ? r->seconds + r->came : 0;
	r->came = 0;
	if (r->seconds < (r->wait ? r->wait : ANX_ROW_SECONDS))
		return 0;
	anx_replay_row_anew(r);
	r->wait = r->wait ? r->wait * 2 : 2 * ANX_ROW_SECONDS;
	if (r->wait > ANX_ROW_MOST)
		r->wait = ANX_ROW_MOST;
	return 1;
}

/* both in one, for a driver without a tick of its own where frames come in: a frame refused at NOW (milliseconds) */
static inline int anx_replay_row_refused(struct anx_replay_row *r, const struct anx_ccmp_replay *k, int group, int counter, uint64_t pn, uint64_t now)
{
	anx_replay_row_note(r, k, group, counter, pn, 0);
	if (now - r->at < 1000)
		return 0;
	r->at = now;
	return anx_replay_row_second(r);
}
#endif
