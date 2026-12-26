/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * start_again.h: when a card that failed is tried again: at once, then after longer and longer pauses, and not for ever. Used while the
 * driver is loaded and its card stopped (AnxRestartPlan), and for a card whose first start failed, so that no driver is there at
 * all (anxStartAgain: the card is matched again after the pause).
 * Copyright (c) 2026 the Anathema project.
 */
#ifndef ANX_START_AGAIN_H
#define ANX_START_AGAIN_H
#include <stdint.h>

/* the pause in ms before try number N (from 0); -1: no more. Some 14 minutes in all */
static inline int anxStartPause(unsigned n)
{
	static const int ms[] = { 500, 2000, 4000, 8000, 15000, 30000, 60000, 120000, 300000, 300000 };
	return n < sizeof ms / sizeof ms[0] ? ms[n] : -1;
}

/* a card that starts but fails again soon after counts on: else one that dies every second is started every second for ever */
class AnxRestartPlan {
	enum : uint64_t { kSteadyMs = 60000 };
	unsigned tries = 0;
	uint64_t upAt = 0;
	bool isUp = false;
public:
	void fresh() { tries = 0; isUp = false; }               /* the user switched Wi-Fi on, or the machine only slept */
	void up(uint64_t nowMs) { upAt = nowMs; isUp = true; }
	int next(uint64_t nowMs)
	{
		if (isUp && nowMs - upAt >= kSteadyMs)
			tries = 0;
		isUp = false;
		int ms = anxStartPause(tries);
		if (ms >= 0)
			tries++;
		return ms;
	}
};

#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSNumber.h>

static const char kAnxStartTries[] = "AnathemaStartTries";

struct AnxStartAgain {
	IOService *nub;
	int ms;
	OSKextLoadTag kext;
};

static void anxStartAgainMain(void *arg, wait_result_t)
{
	AnxStartAgain w = *(AnxStartAgain *)arg;
	IOFree(arg, sizeof w);
	for (int left = w.ms; left > 0 && !w.nub->isInactive(); left -= 500)
		IOSleep(500);
	if (!w.nub->isInactive())
		w.nub->registerService();
	w.nub->release();
	OSKextReleaseKextWithLoadTag(w.kext);           /* held, or an unload by hand would take this code away under us */
	thread_terminate(current_thread());
}

/* at the end of a start() that failed for the card's sake: `nub` is matched again after a pause; false: that was the last try */
static inline bool anxStartAgain(IOService *nub, const char *driver)
{
	OSObject *o = nub->copyProperty(kAnxStartTries);
	OSNumber *was = OSDynamicCast(OSNumber, o);
	unsigned n = was ? was->unsigned32BitValue() : 0;
	OSSafeReleaseNULL(o);
	int ms = anxStartPause(n);
	if (ms < 0) {
		IOLog("%s: the card did not start in %u tries: giving up until the next restart\n", driver, n + 1);
		return false;
	}
	AnxStartAgain *w = (AnxStartAgain *)IOMalloc(sizeof *w);
	if (!w)
		return false;
	w->nub = nub;
	w->ms = ms;
	w->kext = OSKextGetCurrentLoadTag();
	nub->setProperty(kAnxStartTries, n + 1, 32);
	nub->retain();
	OSKextRetainKextWithLoadTag(w->kext);
	thread_t t;
	if (kernel_thread_start(anxStartAgainMain, w, &t) != KERN_SUCCESS) {
		OSKextReleaseKextWithLoadTag(w->kext);
		nub->release();
		IOFree(w, sizeof *w);
		return false;
	}
	thread_deallocate(t);
	IOLog("%s: the card did not start: once more in %d ms\n", driver, ms);
	return true;
}

static inline void anxStarted(IOService *nub) { nub->removeProperty(kAnxStartTries); }
#endif
#endif
