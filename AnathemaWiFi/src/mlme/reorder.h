/*
 * The receiving side of a block ack session (IEEE 802.11-2016 10.24.7.6): the frames of an aggregate come in any order, with holes that are filled
 * later or never; they go on in the order of their sequence numbers, each number once. Duplicate and replay checks come AFTER this, strict as ever.
 * One struct per station and TID. The driver keeps the frames itself, in ANX_REORDER_MAX places at most (up to the power of two that holds the window); this only says what goes where:
 *
 *   while ((v = anx_reorder_rx(r, sn, now)) == ANX_REORDER_MOVED) DRAIN;    the window moves: first what lies in it
 *   DROP: forget the frame. PASS: hand it on. Else: keep it in place v (no room for it: remember that place v is empty)
 *   a chip that says itself how far everything has come: anx_reorder_move(r, nssn)
 *   DRAIN = while ((v = anx_reorder_pop(r, now)) >= 0) hand on what is in place v
 *
 * DRAIN follows a block ack request (anx_reorder_move with its starting number), anx_reorder_tick (now and then) and anx_reorder_stop.
 * The caller serialises.
 */
#ifndef ANX_MLME_REORDER_H
#define ANX_MLME_REORDER_H
#include <stdint.h>
#include <string.h>

#define ANX_REORDER_MAX 256
#define ANX_REORDER_HOLE_MS 100     /* so long a missing frame holds up the ones after it */
enum { ANX_REORDER_DROP = -1, ANX_REORDER_PASS = -2, ANX_REORDER_MOVED = -3 };

struct anx_reorder {
	uint8_t on, begun;
	uint16_t head;              /* the next number to hand on */
	uint16_t to;                /* pop goes on to here, over holes */
	uint16_t size, kept;
	uint16_t mask;              /* places: a power of two, or two frames of one window would share one where the numbers wrap (4096 % 7) */
	uint64_t since;             /* the head stands still since then, with frames behind it */
	uint32_t have[ANX_REORDER_MAX / 32];
};

static inline uint16_t anx_sn_ahead(uint16_t a, uint16_t b) { return (uint16_t)((a - b) & 0xfff); }  /* a - b; 2048 and more: a is older */

static inline void anx_reorder_start(struct anx_reorder *r, uint16_t ssn, uint16_t size)
{
	memset(r, 0, sizeof *r);
	r->on = 1;
	r->head = r->to = ssn & 0xfff;
	r->size = size < 1 ? 1 : size > ANX_REORDER_MAX ? ANX_REORDER_MAX : size;
	while (r->mask + 1 < r->size)
		r->mask = (uint16_t)(r->mask * 2 + 1);
}

/* the frames before SN have come or never will */
static inline void anx_reorder_move(struct anx_reorder *r, uint16_t sn)
{
	sn &= 0xfff;
	if (r->on && anx_sn_ahead(sn, r->head) < 2048 && anx_sn_ahead(sn, r->head) > anx_sn_ahead(r->to, r->head))
		r->to = sn;
}

static inline int anx_reorder_rx(struct anx_reorder *r, uint16_t sn, uint64_t now)
{
	uint16_t d, at;

	if (!r->on)
		return ANX_REORDER_PASS;
	sn &= 0xfff;
	d = anx_sn_ahead(sn, r->head);
	if (d >= 2048)                  /* before the window. Those sent before the session began may still come in */
		return r->begun ? ANX_REORDER_DROP : ANX_REORDER_PASS;
	r->begun = 1;
	if (d == 0 && r->to == r->head) {
		r->head = r->to = (uint16_t)((sn + 1) & 0xfff);
		r->since = now;
		return ANX_REORDER_PASS;
	}
	if (d >= r->size) {             /* past the window: it moves, so that this is its last one */
		anx_reorder_move(r, (uint16_t)(sn - r->size + 1));
		return ANX_REORDER_MOVED;
	}
	at = sn & r->mask;
	if (r->have[at / 32] >> (at % 32) & 1)
		return ANX_REORDER_DROP;    /* here already */
	r->have[at / 32] |= 1u << (at % 32);
	if (!r->kept++)
		r->since = now;
	return at;
}

static inline int anx_reorder_pop(struct anx_reorder *r, uint64_t now)
{
	for (;;) {
		uint16_t at = r->head & r->mask;
		int here = r->kept && (r->have[at / 32] >> (at % 32) & 1);

		if (!here && r->head == r->to)
			return -1;
		if (r->head == r->to)
			r->to = (uint16_t)((r->to + 1) & 0xfff);
		r->head = (uint16_t)((r->head + 1) & 0xfff);
		r->since = now;
		if (here) {
			r->have[at / 32] &= ~(1u << (at % 32));
			r->kept--;
			return at;
		}
	}
}

/* Gives up on a missing frame that has held up others for too long. Often enough: every few ms while kept is not 0 */
static inline int anx_reorder_tick(struct anx_reorder *r, uint64_t now)
{
	if (!r->on || !r->kept || now - r->since < ANX_REORDER_HOLE_MS)
		return 0;
	for (uint16_t i = 1; i < r->size; i++) {
		uint16_t sn = (uint16_t)((r->head + i) & 0xfff), at = sn & r->mask;
		if (r->have[at / 32] >> (at % 32) & 1) {
			anx_reorder_move(r, sn);
			return 1;
		}
	}
	return 0;
}

/* No more waiting for what is missing: up to the last frame that is here. The session goes on */
static inline void anx_reorder_flush(struct anx_reorder *r)
{
	for (uint16_t i = r->size; r->on && r->kept && i-- > 0;) {
		uint16_t sn = (uint16_t)((r->head + i) & 0xfff), at = sn & r->mask;
		if (r->have[at / 32] >> (at % 32) & 1) {
			anx_reorder_move(r, sn);         /* pop takes it along */
			return;
		}
	}
}

/* The session is over: DRAIN hands on what is left, and frames pass from now on */
static inline void anx_reorder_stop(struct anx_reorder *r)
{
	anx_reorder_move(r, (uint16_t)(r->head + r->size));
	r->on = 0;
}
#endif
