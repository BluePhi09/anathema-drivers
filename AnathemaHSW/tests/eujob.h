// A job for the tests that leaves a pattern in every register of the execution units and all shared local memory, or looks for it.
// Not the driver's own (hgt_eu.cpp): another way to reach the same places, with a fixed wait. Only commands that a program may send
// (hgt_parse.cpp). The states and flushes are rewritten from Linux's i915 as OpenBSD carries it (openbsd/src f7752989, sys/dev/pci/drm/i915/gt/gen7_renderclear.c,
// MIT, Copyright (c) 2019 Intel Corporation; the licence text is in hgt.cpp); the order of the commands in the second follows Mesa's
// hasvk (src/intel/vulkan_hasvk, MIT, Copyright (c) 2015 Intel Corporation). SPDX-License-Identifier: MIT
#pragma once
#include "../hgt_eu.h"
#include "../hgt_regs.h"
#include "../hgt_kernels.h"
enum { EUJ_PAGES = 68, EU_SURFACE = 0x4000, EU_SURFACE_WIDTH = 1024, EU_SURFACE_HEIGHT = 256 };
struct HgtEU {
	const uint32_t *grf, *slm;          // the two programs; no grf: only the second runs
	uint32_t grfBytes, slmBytes;        // at most 1 KB each
	uint32_t grfWord, slmWord;          // what they fill with, or look for
	uint32_t mark;                      // the second one leaves it in the page at EU_MARKS, once for each half slice
	uint32_t groups = 4, local = 16;    // of the second; local: shared local memory a group has, in 4 KB
};
enum : uint32_t {                       // offsets in the buffer
	KERNEL1 = 0x2000, KERNEL2 = 0x2400, DESC = 0x2800, TABLE1 = 0x2880, TABLE2 = 0x28a0, SURF1 = 0x28c0, SURF2 = 0x28e0, CURBE = 0x2980,
	STATE = 0x2000,                     // surface state base: binding tables are named with 16 bits from here
	STAY = 0x1e00,                      // turns a thread waits so that the next finds another place (i915: GT3_INLINE_DATA_DELAYS)
};
struct EuCs {
	uint32_t *p;
	void put(uint32_t v) { *p++ = v; }
	void pipe(uint32_t f) { put(PIPE_CONTROL); put(f); put(0); put(0); }
	void flush() { pipe(PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH | PC_CS_STALL); }
	void invalidate() { pipe(PC_SCOREBOARD | PC_CS_STALL); pipe(PC_STATE_INV); }
	void select(uint32_t which) { flush(); invalidate(); put(PIPELINE_SELECT | which); put(0); invalidate(); flush(); }
	void vfe(uint32_t mode, uint32_t curbe) { put(MEDIA_VFE_STATE | 6); put(0); put((EU_THREADS - 1) << 16 | mode); put(0); put(curbe); put(0); put(0); put(0); }
	void descriptors() { put(MEDIA_INTERFACE_DESCRIPTOR_LOAD | 2); put(0); put(64); put(DESC); }
};

static uint32_t euJob(uint32_t *b, uint32_t va, const HgtEU *p)
{
	auto at = [b](uint32_t off) { return b + off / 4; };
	for (uint32_t i = 0; p->grf && i < p->grfBytes / 4; i++) at(KERNEL1)[i] = p->grf[i];
	for (uint32_t i = 0; i < p->slmBytes / 4; i++) at(KERNEL2)[i] = p->slm[i];
	uint32_t *d = at(DESC);
	d[0] = KERNEL1; d[1] = 1 << 7 | 1 << 13; d[3] = (TABLE1 - STATE) | 1; d[4] = 1 << 16; d[5] = 1;
	d += 8;
	d[0] = KERNEL2; d[3] = (TABLE2 - STATE) | 1; d[4] = 1 << 16; d[5] = p->local << 16 | 1;     // one register of constants, 64 KB, one thread
	*at(TABLE1) = SURF1 - STATE;
	*at(TABLE2) = SURF2 - STATE;
	uint32_t *s = at(SURF1);                                // 2D, B8G8R8A8, render cache read and write
	s[0] = 1u << 29 | 0xc0 << 18 | 1 << 8; s[1] = va + EU_SURFACE; s[2] = (EU_SURFACE_HEIGHT - 1) << 16 | (EU_SURFACE_WIDTH / 4 - 1); s[3] = EU_SURFACE_WIDTH - 1;
	s[7] = 4 << 25 | 5 << 22 | 6 << 19 | 7 << 16;
	s = at(SURF2);                                          // a buffer of 4096 raw bytes
	s[0] = 4u << 29 | 0x1ff << 18; s[1] = va + EU_MARKS; s[2] = (4095 >> 7) << 16 | (4095 & 0x7f);
	s[7] = 4 << 25 | 5 << 22 | 6 << 19 | 7 << 16;
	uint32_t *c = at(CURBE);
	c[0] = p->slmWord; c[1] = p->mark; c[2] = STAY;
	c[16] = 0; c[17] = p->grfWord; c[18] = STAY;             // the first program's

	EuCs o{b};
	// shared local memory, as a compute job
	o.select(2);
	o.put(STATE_BASE_ADDRESS | 8);
	o.put(va | 1); o.put((va + STATE) | 1); o.put(va | 1); o.put(va | 1); o.put(va | 1);
	o.put(0); o.put(1); o.put(0); o.put(1);                 // no bounds
	o.invalidate();
	o.vfe(1 << 7 | 1 << 6 | 1 << 2, 2);
	o.put(MEDIA_CURBE_LOAD | 2); o.put(0); o.put(64); o.put(CURBE);
	o.descriptors();
	o.put(GPGPU_WALKER | 9); o.put(1); o.put(1 << 30); o.put(0); o.put(p->groups); o.put(0); o.put(1); o.put(0); o.put(1); o.put(0xffff); o.put(0xffffffff);
	o.put(MEDIA_STATE_FLUSH); o.put(0);
	if (!p->grf) { o.flush(); o.put(MI(OP_BATCH_END, 0)); o.put(0); return (uint32_t)(o.p - b) * 4; }
	// the registers of every hardware thread; the blocks they write also push others' pixels out of the render cache
	o.flush(); o.invalidate();
	o.vfe(1 << 7 | 1 << 6 | 1 << 2, 2);
	o.put(MEDIA_CURBE_LOAD | 2); o.put(0); o.put(64); o.put(CURBE + 64);
	o.descriptors();
	o.put(GPGPU_WALKER | 9); o.put(0); o.put(1 << 30); o.put(0); o.put(EU_THREADS); o.put(0); o.put(1); o.put(0); o.put(1); o.put(0xffff); o.put(0xffffffff);
	o.put(MEDIA_STATE_FLUSH); o.put(0);
	o.flush();
	o.put(MI(OP_BATCH_END, 0)); o.put(0);
	return (uint32_t)(o.p - b) * 4;
}
