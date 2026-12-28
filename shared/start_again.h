/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * start_again.h: a card whose first start failed, so that no driver is there at all, is matched again after longer and longer
 * pauses, and not for ever. (A card that fails while its driver is loaded: AnathemaWiFi/include/anx_restart.h.)
 * Copyright (c) 2026 the Anathema project.
 */
#ifndef ANX_START_AGAIN_H
#define ANX_START_AGAIN_H
#include <stdint.h>

/*
 * the pause in ms before try number N (from 0); -1: no more. Some 14 minutes in all. Never a minute or more: macOS unloads a kext
 * that has had no driver running for 60 s, and the thread that waits here ends with it: then nobody tries again.
 */
static inline int anxStartPause(unsigned n)
{
	static const int ms[] = { 500, 2000, 4000, 8000, 15000, 30000 };
	return n < sizeof ms / sizeof ms[0] ? ms[n] : n < 26 ? 40000 : -1;
}

#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSNumber.h>
#include "fw_file.h"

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
	nub->setProperty(kAnxStartTries, n + 1, 32);
	if (!anxFwLater(nub, (uint32_t)ms))             /* its thread ends with the driver: an unload by hand goes through in the pause */
		return false;
	IOLog("%s: the card did not start: once more in %d ms\n", driver, ms);
	return true;
}

static inline void anxStarted(IOService *nub) { nub->removeProperty(kAnxStartTries); }
#endif
#endif
