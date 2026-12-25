// Does a drive carry the mark of a firmware RAID? Plain C++, for the kext and its host test. Only reads.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "raid_marks.h"

struct RaidMark { uint32_t fromEnd, at; const char *hex, *whose; };
static const RaidMark kRaidMarks[] = {
#define MARK(e, a, h, w) {e, a, h, w},
	RAID_MARKS
#undef MARK
};
enum { MARK_MAX = 48 };                         // bytes of the longest one

static inline int hexDigit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

// read(ctx, at, to, n) copies n bytes of the drive and says whether it could. *failed: something couldn't be read. Returns whose
// mark it is, nullptr: none found
static inline const char *raidMark(uint64_t size, bool (*read)(void *, uint64_t, uint8_t *, uint32_t), void *ctx, bool *failed)
{
	*failed = false;
	for (const RaidMark &m : kRaidMarks) {
		uint32_t n = 0;
		while (m.hex[2 * n]) n++;
		const uint64_t sectors = size / 512;
		if (n > MARK_MAX || m.fromEnd > sectors) continue;
		const uint64_t at = (m.fromEnd ? (sectors - m.fromEnd) * 512 : 0) + m.at;
		if (at > size || n > size - at) continue;
		uint8_t b[MARK_MAX];
		if (!read(ctx, at, b, n)) { *failed = true; continue; }
		uint32_t i = 0;
		for (; i < n; i++) if (m.hex[2 * i] != '?' && b[i] != (hexDigit(m.hex[2 * i]) << 4 | hexDigit(m.hex[2 * i + 1]))) break;
		if (i == n) return m.whose;
	}
	return nullptr;
}
