/*
 * start_gate.h: keeps the news that the machine sleeps, restarts or is switched off apart from a card that is being started or
 * stopped. That takes up to a second and runs on the front end's thread; the news comes on macOS's own, which holds no lock of
 * ours. So it waits until the front end is through before it stops the card and gives up what the other one uses. macOS isn't held
 * up for ever: past the limit the card's memory is left alone, and a start, once through, undoes itself.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>
#include "../../include/wifi_backend.h"

class StartGate {
	enum : uint32_t { kIdle, kBusy, kLate };
	volatile uint32_t state = kIdle;

	/* ASLEEP is looked at behind the gate, and onSleepWake() looks at the gate after it set ASLEEP: one of the two sees the other */
	bool enter(volatile bool &asleep)
	{
		while (!__sync_bool_compare_and_swap(&state, kIdle, kBusy)) {
			if (asleep)
				return false;
			IOSleep(10);
		}
		if (!asleep)
			return true;
		state = kIdle;
		return false;
	}
public:
	bool busy() const { return state != kIdle; }
	bool late() const { return state == kLate; }            /* nobody waits any more: no bus mastering for this start */

	/* powerOn(). UNDO: the card off again, nobody waited. SLEPT: the front end wants the card back after waking */
	template <class Start, class Undo> int run(volatile bool &asleep, bool &slept, Start start, Undo undo)
	{
		if (!enter(asleep)) {           /* the front end tries again after an error: not now */
			slept = true;
			return anxwifi::kWiFiErrIO;
		}
		int r = start();
		if (r && asleep)
			slept = true;
		if (__sync_bool_compare_and_swap(&state, kBusy, kIdle))
			return r;
		undo();
		__sync_synchronize();
		state = kIdle;
		return r ? r : (int)anxwifi::kWiFiErrIO;
	}

	/* powerOff(). As the machine goes down onSleepWake() does it. UNDO: what it left to us, as nobody waited */
	template <class Stop, class Undo> void off(volatile bool &asleep, Stop stop, Undo undo)
	{
		if (!enter(asleep))
			return;
		stop();
		if (__sync_bool_compare_and_swap(&state, kBusy, kIdle))
			return;
		undo();
		__sync_synchronize();
		state = kIdle;
	}

	/* onSleepWake(), after it set ASLEEP. False: the other one goes on, nothing it uses may be freed */
	bool wait(unsigned ms = 5000)
	{
		for (; busy() && ms >= 10; ms -= 10)
			IOSleep(10);
		__sync_bool_compare_and_swap(&state, kBusy, kLate);
		return !busy();
	}

	/* the driver goes, and its memory with it: here there is no limit */
	void drain()
	{
		while (busy())
			IOSleep(10);
	}
};
