// A filled rectangle by the 3D pipeline, for the tests: three vertices, no vertex shader, one pixel shader, a linear B8G8R8A8 image.
// The commands' layouts are from Mesa's genxml/gen75.xml (MIT, Copyright (C) 2016 Intel Corporation). SPDX-License-Identifier: MIT
#pragma once
#include "copyjob.h"
struct RectJob { uint32_t image, width, height, pitch, x0, y0, x1, y1; float red, green, blue, alpha; bool keep = false, indirect = false; };       // keep: blended so that the image stays as it is; indirect: the numbers of the draw come from memory
enum { RECT_DW = 220 };
// page: 4 KB of zeroed memory that the client has at va, for the state. Returns the end of the commands written to p
static inline uint32_t *rectJob(uint32_t *p, uint32_t *page, uint32_t va, const RectJob &r)
{
	enum { KERNEL = 0, SURF = 0x200, TABLE = 0x240, VIEWPORT = 0x280, BLEND = 0x2c0, CC = 0x300, DEPTH = 0x340, VERTS = 0x380 };
	auto f = [](float x) { union { float f; uint32_t u; } u = {x}; return u.u; };
	auto put = [&](uint32_t v) { *p++ = v; };
	auto cmd = [&](uint32_t op, uint32_t dwords, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) {     // the rest is zero
		const uint32_t v[5] = {a, b, c, d, e};
		put(op << 16 | (dwords - 2)); for (uint32_t i = 0; i + 1 < dwords; i++) put(i < 5 ? v[i] : 0);
	};
	auto pipe = [&](uint32_t g) { put(PIPE_CONTROL); put(g); put(0); put(0); };
	for (uint32_t i = 0; i < sizeof kFill / 4; i++) page[KERNEL / 4 + i] = kFill[i];
	const float colour[4] = {r.red, r.green, r.blue, r.alpha};
	for (int i = 0; i < 4; i++) page[KERNEL / 4 + i * 4 + 3] = f(colour[i]);
	uint32_t *s = page + SURF / 4;
	s[0] = 1u << 29 | 0xc0 << 18; s[1] = r.image; s[2] = (r.height - 1) << 16 | (r.width - 1); s[3] = r.pitch - 1; s[7] = 4 << 25 | 5 << 22 | 6 << 19 | 7 << 16;
	page[TABLE / 4] = SURF;
	page[VIEWPORT / 4 + 1] = f(1);
	page[BLEND / 4] = r.keep ? 1u << 31 | 0x11 << 20 | 1 << 15 | 0x11 << 5 | 1 : 0;
	const uint32_t xy[3][2] = {{r.x1, r.y1}, {r.x0, r.y1}, {r.x0, r.y0}};
	for (int i = 0; i < 3; i++) { page[VERTS / 4 + i * 2] = f((float)xy[i][0]); page[VERTS / 4 + i * 2 + 1] = f((float)xy[i][1]); }

	pipe(PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH | PC_CS_STALL); pipe(PC_SCOREBOARD | PC_CS_STALL); pipe(PC_STATE_INV | PC_CONST_INV | PC_TEX_INV | PC_INSN_INV | PC_VF_INV);
	put(PIPELINE_SELECT); put(0);
	put(STATE_BASE_ADDRESS | 8); for (int i = 0; i < 5; i++) put(va | 1);
	put(0); put(1); put(0); put(1);
	cmd(0x790d, 4); cmd(0x7818, 2, 1);                      // one sample
	for (uint32_t op = 0x7912; op <= 0x7916; op++) cmd(op, 2);     // no push constants
	cmd(0x7830, 2, 4 << 25 | 64); for (uint32_t op = 0x7831; op <= 0x7833; op++) cmd(op, 2, 5 << 25);   // vertices from 32 KB on
	cmd(0x7815, 7); cmd(0x7816, 7); cmd(0x7817, 7); cmd(0x7819, 7); cmd(0x781a, 7);
	cmd(0x7810, 6); cmd(0x781b, 7); cmd(0x781c, 4); cmd(0x781d, 6); cmd(0x7811, 7); cmd(0x781e, 3); cmd(0x7812, 4);     // no other shaders, no clipping
	cmd(0x7813, 7, 0, 1 << 29);                             // positions are pixels, nothing culled
	cmd(0x781f, 14, 1 << 11 | 1 << 4);
	cmd(0x7814, 3, 1 << 29);
	cmd(0x7820, 8, KERNEL, 1 << 18, 0, 203u << 23 | 1 << 12 | 1 << 1, 2 << 16);
	cmd(0x7823, 2, VIEWPORT); cmd(0x7824, 2, BLEND | 1); cmd(0x7825, 2, DEPTH | 1); cmd(0x780e, 2, CC | 1); cmd(0x782a, 2, TABLE);
	cmd(0x7805, 7, 7u << 29 | 1 << 18); cmd(0x7807, 3); cmd(0x7806, 3); cmd(0x7804, 3, 0, 1);         // no depth
	cmd(0x7900, 4, 0, (r.height - 1) << 16 | (r.width - 1));
	cmd(0x7808, 5, 1 << 14 | 8, va + VERTS, va + VERTS + 23, 0);
	cmd(0x7809, 5, 1 << 25 | 0x85 << 16, 0x22220000, 1 << 25 | 0x85 << 16, 0x11230000);               // a header of zeros, then x, y, 0, 1 (R32G32_FLOAT)
	if (r.indirect) {
		const uint32_t n[5] = {0, 3, 1, 0, 0};              // first vertex, vertices, instances, first instance, base vertex
		for (uint32_t i = 0; i < 5; i++) { page[0x3c0 / 4 + i] = n[i]; put(MI(OP_LRM, 1)); put(0x2430 + i * 4); put(va + 0x3c0 + i * 4); }
		put(0x7b00 << 16 | 1 << 10 | 5); put(15); for (int i = 0; i < 5; i++) put(0);
	} else cmd(0x7b00, 7, 15, 3, 0, 1);
	pipe(PC_RT_FLUSH | PC_CS_STALL);
	return p;
}
// Counts the pixels that are not as they should be: colour inside, 0 outside
static inline uint32_t rectWrong(const volatile uint32_t *px, const RectJob &r, uint32_t colour)
{
	uint32_t bad = 0;
	for (uint32_t y = 0; y < r.height; y++) for (uint32_t x = 0; x < r.pitch / 4; x++) bad += px[y * (r.pitch / 4) + x] != (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1 ? colour : 0u);
	return bad;
}
