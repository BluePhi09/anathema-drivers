// SPDX-License-Identifier: MIT
// A network card that is gone (every register reads all ones: pulled out, without power, not awake yet) or that never
// finishes what it was asked. The chips' own code waits for bits in hundreds of places, each with its own patience; added up
// that was up to eight seconds of busy waiting with the work loop held. So every wait goes through anaWait(): it ends at once
// when the card is gone or the call has used up its time, and a long wait sleeps now and then so that other work runs.
//
// anaBegin() at the start of a call that may wait; hw->card for the ported code (usec_delay and msec_delay use it).
// While the interface is up and the card does not run, the driver's one-second timer asks anaAgain(); anaFailed() makes the
// pauses longer (1 s to 16 s) and says when to write to the log: once, not at every try. Also plain C, for the ported code.
#pragma once
#include <stdint.h>
#include <IOKit/IOLib.h>
#include <mach/mach_time.h>

struct AnaCard {
	volatile uint32_t *alive;    // a register that is never all ones: the status register of all of Intel's chips
	uint32_t left, spun, busy;   // microseconds: this call may still wait, spun since the last look, spun in this call
	uint64_t last;               // when the last wait ended: what the registers cost since then counts too
	uint32_t pause, next, fine;  // seconds: between tries, until the next one, since the last trouble
	uint32_t strange, idle;      // interrupts this second that were not ours, and in a row that brought no work
	uint32_t rest, lull, quiet;  // seconds: our line is off for so long, the last time it was, since then without a storm
	bool gone, odd;              // odd: looks at a setting did not agree (anaSettled)
};

#ifdef __cplusplus
extern "C" {
#endif

static inline bool anaAnswers(const struct AnaCard *c) { return *c->alive != 0xffffffffu; }

static inline bool anaBegin(struct AnaCard *c, uint32_t milliseconds)
{
	c->left = milliseconds * 1000;
	c->spun = c->busy = 0;
	c->last = mach_absolute_time();
	c->gone = !anaAnswers(c);
	return !c->gone;
}

/* the card is there and the call did not run out of time */
static inline bool anaInTime(const struct AnaCard *c) { return !c->gone && c->left; }

/* A control register that is read, changed and written back: one odd read (a card on its way out, a bad slot) must not become
 * bits that start something, such as access to the card's EEPROM or flash. So the value has to come twice in a row, and
 * all ones is no value. false: write nothing. */
static inline bool anaSteady(const volatile uint32_t *reg, uint32_t *value)
{
	uint32_t last = 0xffffffffu, v;
	for (int i = 0; i < 20; i++, last = v)
		if ((v = *reg) != 0xffffffffu && v == last) { *value = v; return true; }
	return false;
}

/* A loop of register accesses with short waits lasts much longer than the waits it asks for: bge's 1.7 s for the firmware were
 * 90,000 rounds of 10 us with three configuration accesses each, about 8 s of macOS's wake-up in a VM. The time between two
 * waits counts, at most 20 ms of it: more is a processor that had other things to do. The pauses count as
 * asked for; time slept too long doesn't. */
static inline uint32_t anaSpent(struct AnaCard *c)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time() - c->last, &ns);
	return ns < 20000000 ? (uint32_t)(ns / 1000) : 20000;
}

/* only in thread context: it may sleep */
static inline void anaWait(struct AnaCard *c, uint32_t us)
{
	if (!anaInTime(c)) return;
	uint32_t used = us + anaSpent(c);
	c->left -= used < c->left ? used : c->left;
	if (us >= 1000) { IOSleep((us + 999) / 1000); c->last = mach_absolute_time(); return; }
	IODelay(us);
	if ((c->spun += used) >= 1000) {
		c->spun = 0;
		c->gone = !anaAnswers(c);
		if (!c->gone && ++c->busy > 20) { IOSleep(1); c->left -= c->left < 1000 ? c->left : 1000; }
	}
	c->last = mach_absolute_time();
}

/* The next turn of a loop that waits: the last one (`turns`) when the call's time is used up. The waits don't wait any more then,
 * and what is left of thousands of turns would be register reads without a pause. */
static inline uint32_t anaTurn(const struct AnaCard *c, uint32_t i, uint32_t turns) { return anaInTime(c) ? i + 1 : turns; }

/* For a register that holds what it was told, before it is changed and written back: a single wrong answer would stay in it
 * long after the card answers right again. So three equal answers in a row. Not for registers that a look changes. */
static inline uint32_t anaSettled(struct AnaCard *c, volatile uint32_t *reg)
{
	uint32_t was = *reg;
	for (int i = 0, same = 1; i < 12 && same < 3; i++) {
		uint32_t now = *reg;
		if (now == was) { same++; continue; }
		c->odd = true;
		same = 1;
		was = now;
	}
	return was;
}

/* it did not start, or stopped answering; true: say so in the log */
static inline bool anaFailed(struct AnaCard *c)
{
	bool say = !c->pause;
	c->pause = !c->pause ? 1 : c->pause < 16 ? c->pause * 2 : 16;
	c->next = c->pause;
	c->fine = c->strange = c->idle = c->rest = 0;
	return say;
}

/* it ran and then stood still or wrote nonsense: a card that starts again each time must not stay off longer and longer for it,
 * so the pause stops growing at 4 s. true: restart it at once and say so in the log */
static inline bool anaTrouble(struct AnaCard *c)
{
	bool say = !c->pause;
	c->pause = !c->pause ? 1 : c->pause < 4 ? c->pause * 2 : 4;
	c->next = c->pause;
	c->fine = c->strange = c->idle = c->rest = 0;
	return say;
}

/* once a second while it does not run: try again now? */
static inline bool anaAgain(struct AnaCard *c)
{
	if (c->next) c->next--;
	return !c->next && anaAnswers(c);
}

/* once a second while it runs: a minute without trouble, and the next trouble is news again */
static inline void anaFine(struct AnaCard *c)
{
	if (c->pause && ++c->fine >= 60) c->pause = 0;
	if (c->lull && !c->rest && ++c->quiet >= 60) c->lull = 0;
	c->strange = c->idle = 0;
}

/* A card that reads nonsense can hold its interrupt line for ever: nothing takes the cause away, and the interrupts keep a
 * processor or three busy and the timer from running. On a line (a message is sent once, it cannot get stuck):
 * the filter returns anaNotOurs() for an interrupt that is none of ours, so that after 2000 in a second the work loop looks;
 * the work loop asks anaLook() at the start, and anaIdle() at the end with whether there was anything to do. If the card is
 * wrong its interrupt goes off until it runs again. If the card is fine and only the line is held, anaRest(): the interrupt is
 * off for 1 to 16 s, the timer looks at the rings every ANA_POLL_MS meanwhile, and anaRested() once a second says when the
 * line gets its next chance. */
#define ANA_POLL_MS 2
static inline bool anaNotOurs(struct AnaCard *c) { return ++c->strange >= 2000; }
static inline bool anaLook(struct AnaCard *c) { bool look = c->strange >= 2000; c->strange = 0; return look; }
static inline bool anaIdle(struct AnaCard *c, bool worked) { c->idle = worked ? 0 : c->idle + 1; return c->idle >= 1000; }
static inline void anaRest(struct AnaCard *c) { c->lull = !c->lull ? 1 : c->lull < 16 ? c->lull * 2 : 16; c->rest = c->lull; c->quiet = 0; }
static inline bool anaRested(struct AnaCard *c) { return c->rest && !--c->rest; }

/* A receive report that never arrived, or an old one written once more, puts the driver and the card at different places of
 * the ring: the driver waits at `next` while the card fills what comes behind it, or has nothing left to fill. No interrupt
 * and no look at `next` ends that. Once a second, after the ring was emptied: `ahead` says whether the card has gone past
 * `next`; true when it still has a second later: start the card again. */
struct AnaHole { uint32_t at, seen; };
static inline bool anaHole(struct AnaHole *h, uint32_t next, bool ahead)
{
	if (!ahead || h->at != next) h->seen = 0;
	h->at = next;
	if (!ahead || ++h->seen < 2) return false;
	h->seen = 0;
	return true;
}

#ifdef __cplusplus
}
#endif
