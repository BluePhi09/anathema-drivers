// Two dispatches, or two draws, of which the second repeats only some of the state or none: for the test `midjob` of hgt_vfio.cpp, which lets another
// program run in between. SPDX-License-Identifier: MIT
#pragma once
#include "rectjob.h"
enum { MJ_GROUPS = 256, MJ_ALL = 0, MJ_BASE = 14, MJ_VFE = 32, MJ_CURBE = 40, MJ_DESC = 44, MJ_WALKER = 48, MJ_END = 65, MJ_COLOUR = 0x3e0 };     // where in copyGroups' commands each part begins
// The commands of a dispatch from `from` on. page: at va; every group writes `constant` + its number to `to`
static inline uint32_t *midDispatch(uint32_t *p, uint32_t *page, uint32_t va, uint32_t to, uint32_t constant, uint32_t from)
{
	uint32_t all[COPY_DW];
	copyPair(page, 0, to, to, true);
	for (uint32_t i = 0; i < sizeof kSum / 4; i++) page[SUM_KERNEL / 4 + i] = i < sizeof kCurbe / 4 ? kCurbe[i] : 0;
	page[COPY_CURBE / 4] = constant;
	copyGroups(all, va, 0, MJ_GROUPS);
	for (uint32_t i = from; i < MJ_END; i++) *p++ = all[i];
	return p;
}
// A rectangle whose colour comes from push constants. what: 0 all of its commands, 1 only the constants and the draw, 2 only the draw
static inline uint32_t *midDraw(uint32_t *p, uint32_t *page, uint32_t va, const RectJob &r, int what)
{
	uint32_t all[RECT_DW], *e = rectJob(all, page, va, r), *constants = nullptr, *draw = nullptr;
	const float colour[4] = {r.red, r.green, r.blue, r.alpha};
	for (uint32_t i = 0; i < sizeof kFill / 4; i++) page[i] = kPush[i];
	for (int i = 0; i < 4; i++) { union { float f; uint32_t u; } u = {colour[i]}; page[MJ_COLOUR / 4 + i] = u.u; }
	for (uint32_t *q = all; q < e; q++) {
		if (*q == 0x7916u << 16) q[1] = 16;                 // 16 KB of the URB from its start
		if (*q == (0x7817u << 16 | 5)) { constants = q; q[1] = 1; q[3] = MJ_COLOUR; q += 6; }
		if (*q == (0x7820u << 16 | 6)) { q[4] |= 1 << 11; q += 7; }
		if (*q == (0x7b00u << 16 | 5)) { draw = q; break; }
	}
	if (what == 0) for (uint32_t *q = all; q < e; q++) *p++ = *q;
	if (what == 1) for (int i = 0; i < 7; i++) *p++ = constants[i];
	if (what) for (uint32_t *q = draw; q < e; q++) *p++ = *q;
	return p;
}
