/* IOKit calls stop() with the gate of the provider's work loop held, and here that is our own work queue: a plain IOSleep() in stop()
 * keeps out the very work it waits for. This opens the gate for the time of the sleep.
 * SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOInterruptEventSource.h>

static inline void anxSleepOpen(IOWorkLoop *wl, uint32_t ms)
{
	IOCommandGate *gate = wl && wl->inGate() ? IOCommandGate::commandGate(wl) : nullptr;
	if (!gate || wl->addEventSource(gate) != kIOReturnSuccess) {
		OSSafeReleaseNULL(gate);
		IOSleep(ms);
		return;
	}
	AbsoluteTime until;
	clock_interval_to_deadline(ms, kMillisecondScale, &until);
	gate->commandSleep(gate, until, THREAD_UNINT);  /* no one wakes it: the deadline does */
	wl->removeEventSource(gate);
	gate->release();
}

/* One turn of the loop: whatever was queued for it before this call has run when it returns true. The marker is the last
 * source of the chain, and the loop goes through the chain in order. */
static void anxTurned(OSObject *gate, IOInterruptEventSource *, int)
{
	((IOCommandGate *)gate)->commandWakeup(gate);
}

static IOReturn anxAwaitTurn(OSObject *, void *g, void *marker, void *, void *)
{
	AbsoluteTime until;
	clock_interval_to_deadline(5000, kMillisecondScale, &until);
	((IOInterruptEventSource *)marker)->interruptOccurred(nullptr, nullptr, 0);
	return ((IOCommandGate *)g)->commandSleep(g, until, THREAD_UNINT) == THREAD_AWAKENED ? kIOReturnSuccess : kIOReturnTimeout;
}

static inline bool anxLoopTurn(IOWorkLoop *wl)
{
	IOCommandGate *gate = IOCommandGate::commandGate(wl);
	IOInterruptEventSource *marker = gate ? IOInterruptEventSource::interruptEventSource(gate, anxTurned) : nullptr;
	bool g = marker && wl->addEventSource(gate) == kIOReturnSuccess;
	bool m = g && wl->addEventSource(marker) == kIOReturnSuccess;
	bool ok = false;
	if (m) {
		marker->enable();
		ok = gate->runAction(anxAwaitTurn, gate, marker) == kIOReturnSuccess;
		wl->removeEventSource(marker);
	}
	if (g)
		wl->removeEventSource(gate);
	OSSafeReleaseNULL(marker);
	OSSafeReleaseNULL(gate);
	return ok;
}
