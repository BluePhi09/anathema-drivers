// What the 3D side (virtgpu3d.cpp) makes of the device's answers, and of no answer. Plain code, checked on the build machine by
// v3d_checks_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Asks for the capsets the device says it has (n: its config register, all ones when it is gone) and keeps at most max of them.
// ask(i, k) puts capset i in place k: 1 yes, 0 refused, below 0 no answer. Each question that gets none takes 2 s, and whoever
// starts or wakes the display waits: the first of them is the last. Returns how many were kept.
enum { CAPSETS_ASKED = 32 };
template <class F> static inline uint32_t askCapsets(uint32_t n, uint32_t max, F ask)
{
	uint32_t kept = 0;
	for (uint32_t i = 0; i < n && i < CAPSETS_ASKED && kept < max; i++) {
		const int r = ask(i, kept);
		if (r < 0) break;
		if (r) kept++;
	}
	return kept;
}
