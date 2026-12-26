// SPDX-License-Identifier: MIT
// Transmit watchdog of our network drivers. Called once a second on the work loop, right AFTER the driver looked at its
// transmit ring: frames the chip has sent but nobody has collected yet (a busy host, a lost interrupt) are no stall.
//   queued  frames the chip still has to send?
//   done    changes whenever one left (the ring's consumer index)
//   held    the chip has a reason to wait: no link, or the other side told it to pause
// true: nothing left for ANA_TX_TIMEOUT seconds. The driver sets the chip up again (the ring's frames are lost) and wakes
// the output queue. It counts from the last frame SENT: a timer that starts anew with every frame queued never ends.
#pragma once
#include <stdint.h>

#define ANA_TX_TIMEOUT 5

struct AnaTxWatch {
	uint32_t done, seconds, resets, inVain;     // inVain: resets in a row that brought nothing
	uint32_t start;                             // where done begins after a reset; being there is no progress. 0, unless the driver takes it from the chip: then it writes that here

	bool stalled(bool queued, uint32_t nowDone, bool held)
	{
		if (!queued || held || nowDone != done) {
			if (nowDone != done && nowDone != start) inVain = 0;
			done = nowDone; seconds = 0; return false;
		}
		if (++seconds < (uint32_t)ANA_TX_TIMEOUT << inVain) return false;   // 5, 10, 20 ... 320 s
		if (inVain < 6) inVain++;
		seconds = 0;
		resets++;
		return true;
	}
};
