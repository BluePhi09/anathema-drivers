// SPDX-License-Identifier: MIT
// A chip that stopped answering (gone, frozen, not back after sleep) or reports the same fatal error again and again: when to try
// to set it up again. The driver calls from its one-second timer; the pauses grow 1, 2, 4 ... 60 s and start over after ten
// good seconds, so a card that comes back is found and one that stays away costs nothing and fills no log.
#ifndef ANATHEMA_CHIP_RETRY_H
#define ANATHEMA_CHIP_RETRY_H
struct AnaRetry { unsigned wait, left, good; };
#define ANA_RETRY_MAX 60u
#define ANA_RETRY_GOOD 10u

// the chip failed, or its setup did: returns 1 if this is the first time (write the one log line)
static inline int anaRetryFailed(struct AnaRetry *r) {
	int first = !r->wait;
	r->wait = first ? 1 : r->wait * 2 > ANA_RETRY_MAX ? ANA_RETRY_MAX : r->wait * 2;
	r->left = r->wait; r->good = 0;
	return first;
}
// once a second while the chip is stopped: 1 = try now
static inline int anaRetryDue(struct AnaRetry *r) { if (r->left) r->left--; return !r->left; }
// once a second while it runs
static inline void anaRetryGood(struct AnaRetry *r) { if (r->wait && ++r->good >= ANA_RETRY_GOOD) r->wait = r->left = r->good = 0; }
#endif
