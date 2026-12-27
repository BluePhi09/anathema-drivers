/*
 * How often WPA3 failed lately on a network that offers WPA2 with the same password as well: after that the join takes WPA2.
 * One network is remembered, the last one, for ten minutes. A password that was refused counts less: most often it was wrong, and
 * then WPA2 would not help. Nothing of the password is kept here.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>
#include <string.h>

namespace anxwifi {

/* macOS waits 15 s for a join. WPA3 is tried a second time only this early, and after so long WPA2 is left to the next request */
static const uint32_t kSaeTwiceMs = 3500, kSaeLastMs = 9000;

struct SaeFails {
	uint8_t name[32] = {}, len = 0;
	unsigned points = 0;
	uint64_t at = 0;
	static const unsigned kEnough = 6;      /* two failures (3), three refused passwords (2), one refusal after WPA3 itself went well (6) */
	static const uint64_t kForget = 600000;

	bool same(const uint8_t *n, uint8_t l) const { return l && l == len && l <= sizeof name && !memcmp(n, name, l); }
	bool tired(const uint8_t *n, uint8_t l, uint64_t now) const { return same(n, l) && points >= kEnough && now - at < kForget; }
	void failed(const uint8_t *n, uint8_t l, uint64_t now, unsigned p)
	{
		if (!l || l > sizeof name)
			return;
		if (!same(n, l) || now - at >= kForget) {
			memcpy(name, n, l);
			len = l;
			points = 0;
		}
		at = now;
		if (points < kEnough)
			points += p;
	}
	void good() { len = 0; points = 0; }
};

} /* namespace anxwifi */
