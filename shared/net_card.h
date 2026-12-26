// SPDX-License-Identifier: MIT
// A network card that is gone (every register reads all ones: pulled out, without power, not awake yet) or that never
// finishes what it was asked. The chips' own code waits for bits in hundreds of places, each with its own patience; added up
// that was up to eight seconds of busy waiting with the work loop held. So every wait goes through anaWait(): it ends at once
// when the card is gone or the call has used up its time, and a long wait sleeps now and then so that other work runs.
//
// anaBegin() at the start of a call that may wait; hw->card for the ported code (usec_delay and msec_delay use it).
// While the interface is up and the card does not run, the driver's one-second timer asks anaAgain(); anaFailed() makes the
// pauses longer (1 s to 64 s) and says when to write to the log: once, not at every try. Also plain C, for the ported code.
#pragma once
#include <stdint.h>
#include <IOKit/IOLib.h>
#include <mach/mach_time.h>

struct AnaCard {
	volatile uint32_t *alive;    // a register that is never all ones: the status register of all of Intel's chips
	uint32_t left, spun, busy;   // microseconds: this call may still wait, spun since the last look, spun in this call
	uint64_t last;               // when the last wait ended: what the registers cost since then counts too
	uint32_t pause, next, fine;  // seconds: between tries, until the next one, since the last trouble
	bool gone;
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

/* it did not start, or stopped answering; true: say so in the log */
static inline bool anaFailed(struct AnaCard *c)
{
	bool say = !c->pause;
	c->pause = !c->pause ? 1 : c->pause < 64 ? c->pause * 2 : 64;
	c->next = c->pause;
	c->fine = 0;
	return say;
}

/* it ran and then stood still or wrote nonsense: a card that starts again each time must not stay off longer and longer for it,
 * so the pause stops growing at 4 s. true: restart it at once and say so in the log */
static inline bool anaTrouble(struct AnaCard *c)
{
	bool say = !c->pause;
	c->pause = !c->pause ? 1 : c->pause < 4 ? c->pause * 2 : 4;
	c->next = c->pause;
	c->fine = 0;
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
}

#ifdef __cplusplus
}
#endif
