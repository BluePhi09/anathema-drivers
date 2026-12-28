/* SPDX-License-Identifier: MIT */
/* Sleep and a port that loses its adapter in it (S3 with the USB controller's power off: every device is enumerated anew
 * at each wake). Apple's Bluetooth service (26C62) then often takes the new adapter and says nothing to it: "On", and dead
 * until the next sleep. Losing the adapter while the machine still runs, before the sleep, it starts afresh afterwards and
 * works. So once a port has lost its adapter in a sleep we take it away before the next one, and hold what
 * comes back until the machine has fully woken.
 * Not at "will sleep" itself: the service then keeps the machine half awake for 15 s before it looks at its adapter, and a
 * key or the lid calls the sleep off in that time. An adapter taken away and given back in a machine that stays awake is a
 * plain replug, which an idle service doesn't notice. So we wait until shortly before that look. A port that keeps its adapter is left alone: there nothing is dead, and
 * a paired keyboard can wake the machine.
 * No IOKit here: test/test_sleep.c plays the kernel. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { BTSLEEP_WAIT_MS = 13000 };       /* the look comes after 15.0 s, seen as early as 14.3 */
enum { BTSLEEP_HOLD_MS = 600000 };      /* of running time: should the machine never say that it woke, Bluetooth comes back all the same */

struct btsleep {
	bool asleep;            /* between "will sleep" and "has powered on"/"will not sleep"; dark wakes lie inside */
	bool had;               /* the service had an adapter when it began */
	bool cure;              /* in this sleep: take away, hold */
	bool pending;           /* ... but it is not away yet */
	bool lost;              /* an adapter went in an earlier sleep without our doing */
	uint64_t since;
};

/* "will sleep" */
static inline void btsleep_down(struct btsleep *s, bool adapter, uint64_t now)
{
	if (s->asleep)
		return;                 /* said twice, one sleep */
	s->asleep = true;
	s->had = adapter;
	s->cure = s->lost;
	s->since = now;
	s->pending = s->cure && adapter;
}
/* take the adapter away now? `last`: nothing calls this sleep off any more. Says yes once */
static inline bool btsleep_take(struct btsleep *s, bool last, uint64_t now)
{
	if (!s->pending || (!last && now - s->since < BTSLEEP_WAIT_MS))
		return false;
	s->pending = false;
	return true;
}
/* it could not be taken away: this sleep goes as it always did */
static inline void btsleep_failed(struct btsleep *s) { s->cure = false; }
/* may the service have an adapter that has just come? */
static inline bool btsleep_holds(const struct btsleep *s, uint64_t now) { return s->asleep && s->cure && !s->pending && now - s->since < BTSLEEP_HOLD_MS; }
/* the service gets an adapter: in the middle of a sleep it had one before, so that one went */
static inline void btsleep_given(struct btsleep *s)
{
	if (s->asleep && s->had && !s->cure)
		s->lost = true;
}
/* `woke`: has powered on, else the sleep was called off; `adapter`: the one the service had is still there */
static inline void btsleep_up(struct btsleep *s, bool woke, bool adapter)
{
	if (woke && s->asleep && s->had && !s->cure && !adapter)
		s->lost = true;
	s->asleep = s->cure = s->pending = false;
}
