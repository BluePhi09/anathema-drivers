// SPDX-License-Identifier: MIT
// How long the virtio-gpu refresh sleeps between two looks at the framebuffer. macOS draws into it with the processor
// and says nothing, so a timer looks for changes. A picture that changes gets 60 looks a second, counted from the start of
// one look to the next; one that has been still for half a second gets 30, as before.
#pragma once
#include <stdint.h>

struct FBRefreshPace {
	static const uint32_t kFastUS = 16667, kStillUS = 33000, kStillAfter = 30;
	uint32_t still;         // looks in a row without a change
	uint32_t fastUS;        // one picture of the mode that runs, 0: 60 Hz
	void rate(uint32_t milliHz) { fastUS = milliHz >= 24000 && milliHz <= 240000 ? 1000000000u / milliHz : milliHz > 240000 ? 4167 : kFastUS; }
	// changed: this look sent something; workUS: how long it took. A look never takes more than half of the time.
	uint32_t sleepUS(bool changed, uint64_t workUS)
	{
		still = changed ? 0 : still < kStillAfter ? still + 1 : still;
		const uint32_t period = still < kStillAfter ? (fastUS ? fastUS : kFastUS) : fastUS > kStillUS ? fastUS : kStillUS;
		if (workUS >= period) return workUS < 100000 ? (uint32_t)workUS : 100000;
		const uint32_t rest = period - (uint32_t)workUS;
		return rest > workUS ? rest : (uint32_t)workUS;
	}
};
