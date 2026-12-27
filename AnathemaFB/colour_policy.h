// SPDX-License-Identifier: MIT
// When the picture goes through the colour table and when straight to the screen. Both changes cost one short stop of the
// drawing (the picture is copied), so a table has to stand for a moment first: a fade at login must not cause two of them.
#pragma once
#include <stdint.h>

struct FBColourPolicy {
	static const uint32_t kStandUS = 300000, kFailures = 3;
	enum Do { kNothing, kOn, kOff, kLook };
	bool on;                // the table is in use
	uint32_t failed;        // tries in a row that the memory could not be exchanged
	// wanted: the last table changes something; ageUS: how long ago it came. on is set by the caller once it worked.
	Do next(bool wanted, uint64_t ageUS) const
	{
		if (on) return wanted || ageUS < kStandUS ? kLook : kOff;
		return wanted && ageUS >= kStandUS && failed < kFailures ? kOn : kNothing;
	}
	// how long until the next look while the table is not in use; 0: no timer at all until another table comes
	uint32_t waitUS(bool wanted, uint64_t ageUS) const
	{
		if (on || !wanted || failed >= kFailures) return 0;
		return ageUS >= kStandUS ? 1000 : (uint32_t)(kStandUS - ageUS) + 1000;
	}
};
