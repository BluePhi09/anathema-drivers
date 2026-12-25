// SPDX-License-Identifier: MIT
// See hgt_eu.h. One compute job: two groups that own a half slice's shared local memory each, and 138 more, all of one hardware
// thread. None ends before the last one runs, so each has a hardware thread to itself (shaders/clear.asm), and each leaves a mark
// that says which one it had. That a driver has to clear the registers at all is known from Linux's i915 (gt/gen7_renderclear.c,
// MIT, Copyright (c) 2019 Intel Corporation), whose job waits a fixed time instead. The order of the commands follows Mesa's
// hasvk (src/intel/vulkan_hasvk, MIT, Copyright (c) 2015 Intel Corporation).
#include "hgt_eu.h"
#include "hgt_regs.h"
#include "hgt_kernels.h"

namespace {
enum : uint32_t {                       // offsets in the buffer
	KERNEL1 = 0x1000, KERNEL2 = 0x1800, DESC = 0x2000, CURBE = 0x2100, SLM_GROUPS = 2, REST = EU_THREADS - SLM_GROUPS,
	HALVES = 0xc00,                     // in the marks
};
static_assert(sizeof kClear <= KERNEL2 - KERNEL1 && sizeof kClearSlm <= DESC - KERNEL2, "programs");
struct Cs {
	uint32_t *p;
	void put(uint32_t v) { *p++ = v; }
	void pipe(uint32_t f) { put(PIPE_CONTROL); put(f); put(0); put(0); }
	void flush() { pipe(PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH | PC_CS_STALL); }
	void invalidate() { pipe(PC_SCOREBOARD | PC_CS_STALL); pipe(PC_STATE_INV | PC_CONST_INV | PC_INSN_INV); }
	void walk(uint32_t desc, uint32_t groups) { put(GPGPU_WALKER | 9); put(desc); put(1 << 30); put(0); put(groups); put(0); put(1); put(0); put(1); put(0xffff); put(0xffffffff); }
};
} // namespace

uint32_t hgtClearJob(uint32_t *batch, uint32_t *b, uint32_t va, uint32_t mark, uint32_t looks, uint32_t rest, uint32_t random)
{
	const uint32_t TABLE = (random % 64) * 32, SURF = 0x800 + (random >> 6) % 64 * 32;
	auto at = [b](uint32_t off) { return b + off / 4; };
	for (uint32_t i = 0; i < sizeof kClear / 4; i++) at(KERNEL1)[i] = kClear[i];
	for (uint32_t i = 0; i < sizeof kClearSlm / 4; i++) at(KERNEL2)[i] = kClearSlm[i];
	uint32_t *d = at(DESC);                                 // each: one register of constants, one thread
	d[0] = KERNEL2; d[3] = TABLE | 1; d[4] = 1 << 16; d[5] = 16 << 16 | 1;     // with 64 KB of local memory
	d[8] = KERNEL1; d[11] = TABLE | 1; d[12] = 1 << 16; d[13] = 1;
	*at(TABLE) = SURF;
	uint32_t *s = at(SURF);                                 // a buffer of 4096 raw bytes
	s[0] = 4u << 29 | 0x1ff << 18; s[1] = va + EU_MARKS; s[2] = (4095 >> 7) << 16 | (4095 & 0x7f);
	s[7] = 4 << 25 | 5 << 22 | 6 << 19 | 7 << 16;
	uint32_t *c = at(CURBE);
	c[0] = 0; c[1] = mark; c[2] = looks; c[3] = REST - 1; c[4] = rest;

	Cs o{batch};
	o.flush(); o.invalidate();
	o.put(PIPELINE_SELECT | 2); o.put(0);
	o.put(STATE_BASE_ADDRESS | 8);
	for (int i = 0; i < 5; i++) o.put(va | 1);
	o.put(0); o.put(1); o.put(0); o.put(1);                 // no bounds
	o.invalidate();
	o.put(MEDIA_VFE_STATE | 6); o.put(0); o.put((EU_THREADS - 1) << 16 | 1 << 7 | 1 << 6 | 1 << 2); o.put(0); o.put(2); o.put(0); o.put(0); o.put(0);
	o.put(MEDIA_CURBE_LOAD | 2); o.put(0); o.put(64); o.put(CURBE);
	o.put(MEDIA_INTERFACE_DESCRIPTOR_LOAD | 2); o.put(0); o.put(64); o.put(DESC);
	o.walk(0, SLM_GROUPS);
	o.walk(1, REST);
	o.put(MEDIA_STATE_FLUSH); o.put(0);
	o.flush();
	o.put(STATE_BASE_ADDRESS | 8);                          // these stay in the next client's register image: always the same there
	for (int i = 0; i < 5; i++) o.put(1);
	o.put(0); o.put(1); o.put(0); o.put(1);
	o.invalidate();
	o.put(MI(OP_BATCH_END, 0)); o.put(0);
	return (uint32_t)(o.p - batch) * 4;
}

uint32_t hgtClearSeen(const volatile uint32_t *b, uint32_t mark)
{
	const volatile uint32_t *m = b + EU_MARKS / 4;
	uint32_t n = 0;
	for (uint32_t i = 0; i < 256; i++) n += m[i] == mark;
	for (uint32_t i = 0; i < 2; i++) n += (m[HALVES / 4 + i] == mark) << 16;
	return n;
}
