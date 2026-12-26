// SPDX-License-Identifier: MIT
// When does a port of an EHCI controller belong to its companion? Apple's EHCI driver never says so: it resets a slow
// device sixteen times and gives up. Pure logic, one HandPort for each port, fed with what the port's register says.
// The way back needs nothing: the controller takes the port itself when the device is pulled out (EHCI 1.0, 4.2.2).
#pragma once
#include <stdint.h>

enum : uint32_t {
	kPsConnect = 1u << 0, kPsEnabled = 1u << 2, kPsReset = 1u << 8, kPsLine = 3u << 10, kPsLineK = 1u << 10,
	kPsPower = 1u << 12, kPsOwner = 1u << 13, kPsSuspend = 1u << 7,
	kPsChanges = 1u << 1 | 1u << 3 | 1u << 5,       // written as 1 these are cleared, and Apple's driver would miss them
};

struct HandPort {
	bool wasEnabled, inReset, resetEnded, slow;
	uint64_t since;
	uint32_t given;

	// The value to write, or 0: leave it alone. *soon: ask again in some milliseconds, not in a tenth of a second.
	uint32_t look(uint32_t v, uint64_t now, bool *soon)
	{
		if (v == 0xffffffff) { *this = HandPort { false, false, false, false, 0, given }; return 0; }  // asleep or gone
		if (!(v & kPsConnect) || (v & kPsOwner) || !(v & kPsPower)) {
			wasEnabled = inReset = resetEnded = slow = false;
			return 0;
		}
		if (v & kPsEnabled) wasEnabled = true;          // a fast device: ours never, whatever happens to it later
		if (wasEnabled) return 0;
		*soon = true;
		if (v & kPsReset) { inReset = true; resetEnded = slow = false; return 0; }
		if (inReset) { inReset = false; resetEnded = true; since = now; return 0; }
		if (resetEnded) {
			// the controller enables the port within 2 ms after the reset if the device is fast
			if (now - since < 5) return 0;
		} else {
			if ((v & kPsLine) != kPsLineK || (v & kPsSuspend)) { slow = false; return 0; }
			if (!slow) { slow = true; since = now; return 0; }
			if (now - since < 100) return 0;        // the plug bounces
		}
		wasEnabled = inReset = resetEnded = slow = false;
		given++;
		return (v & ~kPsChanges) | kPsOwner;
	}
};
