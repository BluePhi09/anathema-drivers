// Does a drive carry the mark of a firmware RAID? Plain C++, for the kext and its host test. Only reads.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "raid_marks.h"

struct RaidMark { uint32_t fromEnd, at; const char *hex; uint32_t bits, sum; const char *whose; };   // bits, sum: SUMMED's, else 0
static const RaidMark kRaidMarks[] = {
#define MARK(e, a, h, w) {e, a, h, 0, 0, w},
#define SUMMED(e, a, h, b, n, w) {e, a, h, b, n, w},
	RAID_MARKS
#undef MARK
#undef SUMMED
};
enum { MARK_MAX = 48, SUM_MAX = 320 };          // bytes of the longest one, and of the longest sum

static inline int hexDigit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static inline bool markSum(const uint8_t *b, uint32_t bits, uint32_t n)
{
	uint32_t s = 0;
	if (bits == 8) { for (uint32_t i = 0; i + 1 < n; i++) s += b[i]; return (uint8_t)s == b[n - 1]; }
	for (uint32_t i = 0; i + 1 < n; i += 2) s += b[i] | b[i + 1] << 8;
	return !(uint16_t)s;
}

// Is the drive's serial number in the boot argument's list "A,B,C"? Drives pad theirs with spaces; a space inside is written "_".
static inline bool serialListed(const char *list, const char *serial)
{
	auto low = [](char c) { return c == '_' ? ' ' : c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; };
	while (*serial == ' ') serial++;
	uint32_t n = 0;
	for (uint32_t i = 0; serial[i]; i++) if (serial[i] != ' ') n = i + 1;
	while (n && *list) {
		uint32_t i = 0;
		while (i < n && list[i] && list[i] != ',' && low(list[i]) == low(serial[i])) i++;
		if (i == n && (!list[i] || list[i] == ',')) return true;
		while (*list && *list != ',') list++;
		if (*list) list++;
	}
	return false;
}

// read(ctx, at, to, n) copies n bytes of the drive and says whether it could. *failed: something couldn't be read. Returns whose
// mark it is, nullptr: none found
static inline const char *raidMark(uint64_t size, bool (*read)(void *, uint64_t, uint8_t *, uint32_t), void *ctx, bool *failed)
{
	*failed = false;
	for (const RaidMark &m : kRaidMarks) {
		uint32_t n = 0;
		while (m.hex[2 * n]) n++;
		const uint64_t sectors = size / 512;
		if (n > MARK_MAX || m.sum > SUM_MAX || m.fromEnd > sectors) continue;
		const uint64_t sector = m.fromEnd ? (sectors - m.fromEnd) * 512 : 0, at = sector + m.at;
		if (at > size || n > size - at) continue;
		uint8_t b[SUM_MAX];
		if (!read(ctx, at, b, n)) { *failed = true; continue; }
		uint32_t i = 0;
		for (; i < n; i++) if (m.hex[2 * i] != '?' && b[i] != (hexDigit(m.hex[2 * i]) << 4 | hexDigit(m.hex[2 * i + 1]))) break;
		if (i < n) continue;
		if (m.sum && !read(ctx, sector, b, m.sum)) { *failed = true; continue; }
		if (!m.sum || markSum(b, m.bits, m.sum)) return m.whose;
	}
	return nullptr;
}
