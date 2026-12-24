/*
 * One scan request of macOS as one or more scans of the card. macOS may name up to ten networks at once (its
 * auto-join does: the known networks, plus an empty name for "everybody"); a backend looks for one name at a time.
 *   - no name: one scan for everybody. One name alone: one scan for it.
 *   - a list: one scan for everybody, then one for each name that has not answered yet. A network that is in the air
 *     and shows its name costs nothing extra; a hidden one answers only when its name is called.
 * Plain C++ without the kernel, so that test/test_scan_plan.cpp runs it on the host. Work loop only: no lock.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_SCAN_PLAN_H
#define ANX_SCAN_PLAN_H
#include <stdint.h>
#include <string.h>

struct AnxScanPlan {
	enum : uint32_t { kMaxNames = 10, kNameLen = 32, kEntry = 0x38 };
	/* macOS gives a scan up after 20 s (02 §4.3): no further one starts if it could end later than this */
	static const uint32_t kLimitMs = 12000;

	uint8_t name[kMaxNames][kNameLen];
	uint8_t len[kMaxNames];
	bool heard[kMaxNames];
	uint32_t n, next;
	uint64_t startMs, passMs, longestMs;

	/* the request's single name (32 bytes) and its list (count entries: +4 u32 length, +8 name); the first scan is
	 * for the returned name, or for everybody (length 0) */
	uint8_t begin(const uint8_t *single, uint32_t singleLen, const uint8_t *list, uint32_t count, bool passive,
	    uint64_t nowMs, const uint8_t **first)
	{
		memset(this, 0, sizeof *this);
		startMs = passMs = nowMs;
		*first = nullptr;
		if (!count && singleLen && singleLen <= kNameLen)
			add(single, singleLen);
		for (uint32_t i = 0; i < count && i < kMaxNames; i++) {
			uint32_t l;
			memcpy(&l, list + i * kEntry + 4, sizeof l);
			if (l && l <= kNameLen)
				add(list + i * kEntry + 8, l);
		}
		if (passive) {          /* nobody is called in a passive scan */
			n = 0;
			return 0;
		}
		if (count <= 1 && n == 1) {
			next = 1;
			*first = name[0];
			return len[0];
		}
		return 0;
	}

	void result(const uint8_t *ssid, uint32_t l)
	{
		for (uint32_t i = 0; i < n; i++)
			if (len[i] == l && !memcmp(name[i], ssid, l))
				heard[i] = true;
	}

	/* a scan of the card has ended: the length and name of the next one, or 0 when the request is answered */
	uint8_t following(uint64_t nowMs, const uint8_t **ssid)
	{
		if (nowMs - passMs > longestMs)
			longestMs = nowMs - passMs;
		passMs = nowMs;
		while (next < n && heard[next])
			next++;
		if (next >= n || nowMs - startMs + longestMs > kLimitMs)
			return 0;
		*ssid = name[next];
		return len[next++];
	}

private:
	void add(const uint8_t *s, uint32_t l)
	{
		for (uint32_t i = 0; i < n; i++)
			if (len[i] == l && !memcmp(name[i], s, l))
				return;
		memcpy(name[n], s, l);
		len[n++] = (uint8_t)l;
	}
};
#endif
