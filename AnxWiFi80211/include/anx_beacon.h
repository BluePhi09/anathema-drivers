/*
 * The last beacon of the network we are in, and the answer to request 346 (BEACON_INFO, 02 §4.11) made of it. macOS
 * looks at the name in it: empty means that the network is hidden. So only a beacon counts, never a probe response:
 * that one carries the name of a hidden network as well.
 * Plain C++ without the kernel, so that test/test_beacon.cpp runs it on the host. Work loop only: no lock.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_BEACON_H
#define ANX_BEACON_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct AnxBeacon {
	/* the answer: +0 u32 length, +4 the frame, +0x804 u8 "has 802.11ax elements" */
	enum : uint32_t { kMin = 0x25, kMax = 0x800, kIes = 0x24, kFrameAt = 4, kHeAt = 0x804, kAnswer = 0x808 };

	uint16_t len;           /* 0: none heard yet */
	uint8_t frame[kMax];

	/* a frame of the access point we are with; one that macOS' answer can't hold is not kept */
	void heard(const uint8_t *f, size_t l, const uint8_t *bssid)
	{
		if (l < kMin || l > kMax || f[0] != 0x80 || memcmp(f + 16, bssid, 6))
			return;
		memcpy(frame, f, l);
		len = (uint16_t)l;
	}

	/* OUT (kAnswer bytes) is written only when there is a beacon of this access point, not of the one before it */
	bool answer(uint8_t *out, const uint8_t *bssid) const
	{
		if (!len || memcmp(frame + 16, bssid, 6))
			return false;
		uint32_t l = len;
		memset(out, 0, kAnswer);
		memcpy(out, &l, sizeof l);
		memcpy(out + kFrameAt, frame, l);
		for (uint32_t i = kIes; i + 2 <= l && i + 2 + frame[i + 1] <= l; i += 2 + frame[i + 1])
			if (frame[i] == 255 && frame[i + 1] && (frame[i + 2] == 35 || frame[i + 2] == 36))
				out[kHeAt] = 1;         /* HE capabilities, HE operation */
		return true;
	}
};
#endif
