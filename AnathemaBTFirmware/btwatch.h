/* SPDX-License-Identifier: MIT */
/* An adapter that nobody uses. Apple's Bluetooth service (26C62) opens an adapter only while it starts, or when a command of
 * its own fails for lack of one. One that comes back to an idle service (pulled out and plugged in, a sleep that was called
 * off), or that comes first long after the start, is seen and left alone: Bluetooth stays dead until it is switched off and on, or macOS restarts. A service
 * that starts afresh takes it. So an adapter that stays unopened beside a service that has long finished starting gets that
 * service ended once; launchd starts it again within a second or two. Nothing is connected then: it has no adapter.
 * No IOKit here: test/test_watch.c plays the kernel. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
	BTWATCH_FREE_MS = 5000,         /* so long beside a running service without being opened */
	BTWATCH_AGE_MS = 30000,         /* a younger service may still be looking for its adapter */
	BTWATCH_OFF_MS = 30000,         /* switched off: how often to look at the switch; and moved to on, the service opens the adapter itself */
	BTWATCH_WOKE_MS = 30000,        /* after a sleep, or one that was called off, it finds its adapter again by itself */
	BTWATCH_AFTER_MS = 60000,       /* so long the new service has for it */
	BTWATCH_TRIES = 3,              /* in a row without success, then only one in BTWATCH_REST_MS: an adapter with a loose contact */
	BTWATCH_REST_MS = 600000,
};

enum btwatch_next { BTWATCH_WAIT, BTWATCH_USED, BTWATCH_ASK, BTWATCH_UNUSED };

struct btwatch {
	bool over;              /* nothing more to look for at this adapter */
	bool tried;             /* its one try is made */
	bool off;               /* the switch was off when last looked at */
	bool late;              /* ... and at some time since this adapter came */
	int pid;                /* the service beside which it has been free ... */
	uint64_t since;         /* ... since then */
	uint64_t last;          /* the last try, for any adapter */
	uint8_t tries;          /* in a row, for any adapter */
};

/* an adapter comes; what is known about the ones before stays */
static inline void btwatch_new(struct btwatch *w) { w->over = w->tried = w->off = w->late = false; w->pid = 0; }

/* Asked about once a second until it is over. `open`: somebody has the adapter open; `other`: the service has another one open;
 * `asleep`: between "will sleep" and BTWATCH_WOKE_MS after the wake, or on the way down; `pid`: of the service, 0 = it doesn't run; `age`: how long it has run.
 * BTWATCH_ASK: it is time to end the service, if btwatch_may() says so too */
static inline enum btwatch_next btwatch_look(struct btwatch *w, uint64_t now, bool open, bool other, bool asleep, int pid, uint64_t age)
{
	if (w->over)
		return BTWATCH_WAIT;
	if (open) {
		w->over = true;
		w->tries = 0;
		return BTWATCH_USED;
	}
	if (w->tried) {
		if (now - w->last < BTWATCH_AFTER_MS)
			return BTWATCH_WAIT;
		w->over = true;
		return BTWATCH_UNUSED;
	}
	if (other || asleep || !pid || pid != w->pid) {
		w->pid = other || asleep ? 0 : pid;
		w->since = now;
		return BTWATCH_WAIT;
	}
	if (now - w->since < (w->late ? BTWATCH_OFF_MS : BTWATCH_FREE_MS) || age < BTWATCH_AGE_MS)
		return BTWATCH_WAIT;
	if (w->tries >= BTWATCH_TRIES && now - w->last < BTWATCH_REST_MS)
		return BTWATCH_WAIT;
	return BTWATCH_ASK;
}

/* `on`: Bluetooth is known not to be switched off. true: end the service now, this is the adapter's one try.
 * Off is the user's choice and the service rightly leaves the adapter alone (ended in that state it starts and ends itself
 * a dozen times). Moved to on, it opens the adapter within some seconds: only if it hasn't by the look after */
static inline bool btwatch_may(struct btwatch *w, uint64_t now, bool on)
{
	const bool was = w->off;
	w->off = !on;
	if (!on || was) {
		w->late = true;
		w->since = now;
		return false;
	}
	w->tried = true;
	w->tries += w->tries < BTWATCH_TRIES;
	w->last = now;
	return true;
}
