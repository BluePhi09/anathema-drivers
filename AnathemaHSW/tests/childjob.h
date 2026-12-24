// Threads that start others, for the test `child` of hgt_vfio.cpp: a job whose compute, media, pixel or vertex thread asks the thread spawner for a
// child, which counts in memory. SPDX-License-Identifier: MIT
#pragma once
#include "rectjob.h"
enum ChildFrom { CF_ALONE, CF_EARLY, CF_COMPUTE, CF_MEDIA, CF_PIXEL, CF_VERTEX };
enum { CJ_COUNT = 0x400040, CJ_DONE = 0x400050, CJ_IMAGE = 0x800000 };        // the client has a page at 0x400000 and four at CJ_IMAGE
// page: 4 KB of zeroed memory that the client has at 0x20000. CF_ALONE: no parent, the counting program itself is the job; CF_EARLY: the same, and it first
// says that it is done. spawn: false: the same job without the request. steps: how far the child counts, some 30 us each. links: instead of that a relay of so
// many children, each of which rests for `steps` turns (30 ns each), asks for the next and ends. rest: so many turns
// the parent goes on after its request. place: where in the URB the child's first register goes, in 64 bytes; 0: where the parent's header says, which for a
// compute, pixel or vertex thread names nothing of its own
static inline uint32_t *childJob(uint32_t *p, uint32_t *page, ChildFrom from, bool spawn, uint32_t steps, uint32_t links = 0, uint32_t rest = 1, uint32_t place = 0)
{
	enum { VA = 0x20000, CHILD = 0x100, RELAY = 0xa00, DESC = 0x600, CURBE = 0x640, PARENT = 0x800 };
	auto put = [&](uint32_t v) { *p++ = v; };
	auto pipe = [&](uint32_t f) { put(PIPE_CONTROL); put(f); put(0); put(0); };
	auto program = [&](uint32_t at, const uint32_t *k, uint32_t bytes) { for (uint32_t i = 0; i < bytes / 4; i++) page[at / 4 + i] = k[i]; };
	const bool media = from == CF_MEDIA;
	auto parent = [&](uint32_t at) { page[at / 4 + 55] = rest; if (place) { page[at / 4 + 7] = 0; page[at / 4 + 11] = place; } };
	program(CHILD, kChild, sizeof kChild); page[CHILD / 4 + 11] = steps;
	if (links) { program(RELAY, kRelay, sizeof kRelay); page[RELAY / 4 + 23] = steps ? steps : 1; page[RELAY / 4 + 35] = links; }
	if (from == CF_ALONE) { program(PARENT, kChild, sizeof kChild); page[PARENT / 4 + 11] = steps; page[(PARENT + sizeof kChild) / 4 - 1] = 0x82000010; }
	else if (from == CF_EARLY) { program(PARENT, kEarly, sizeof kEarly); page[PARENT / 4 + 8 + 11] = steps; }
	else if (spawn && (from == CF_COMPUTE || media)) { program(PARENT, kSpawn, sizeof kSpawn); parent(PARENT); if (media) page[(PARENT + sizeof kSpawn) / 4 - 1] = 0x82000000; }
	else { program(PARENT, kEnd, sizeof kEnd); if (media) page[(PARENT + sizeof kEnd) / 4 - 1] = 0x82000000; }
	for (uint32_t i = 0; i < 2; i++) { uint32_t *d = page + DESC / 4 + i * 8; d[0] = i ? links ? (uint32_t)RELAY : (uint32_t)CHILD : (uint32_t)PARENT; d[4] = 1 << 16; d[5] = 1; }

	pipe(PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH | PC_CS_STALL); pipe(PC_SCOREBOARD | PC_CS_STALL); pipe(PC_STATE_INV | PC_INSN_INV | PC_CONST_INV);
	put(PIPELINE_SELECT | (media ? 1 : 2)); put(0);
	put(STATE_BASE_ADDRESS | 8); for (int i = 0; i < 5; i++) put(VA | 1); put(0); put(1); put(0); put(1);
	pipe(PC_SCOREBOARD | PC_CS_STALL); pipe(PC_STATE_INV);
	put(MEDIA_VFE_STATE | 6); put(0); put(63 << 16 | 32 << 8 | (media ? 0 : 1 << 7 | 1 << 6 | 1 << 2)); put(0); put(2 << 16 | 2); put(0); put(0); put(0);
	put(MEDIA_CURBE_LOAD | 2); put(0); put(64); put(CURBE);
	put(MEDIA_INTERFACE_DESCRIPTOR_LOAD | 2); put(0); put(64); put(DESC);
	if (media) { put(MEDIA_OBJECT | 7); put(0); put(1u << 31); for (int i = 0; i < 6; i++) put(0); }          // "children present"
	else { put(GPGPU_WALKER | 9); put(0); put(1 << 30); put(0); put(1); put(0); put(1); put(0); put(1); put(0xffff); put(0xffffffff); }
	if (from != CF_PIXEL && from != CF_VERTEX) return p;    // no flush, no stall: a program that wants its threads to outlive the job wouldn't send any
	put(MEDIA_STATE_FLUSH); put(0);
	pipe(PC_DC_FLUSH | PC_CS_STALL);

	uint32_t *draw = p;
	p = rectJob(p, page, VA, RectJob{CJ_IMAGE, 64, 64, 256, 0, 0, 4, 4, 1, 1, 1, 1});
	enum { AT = 0xc00 };
	if (from == CF_PIXEL && spawn) { program(AT, kSpawnFill, sizeof kSpawnFill); parent(AT); for (uint32_t *q = draw; q < p; q++) if (*q == (0x7820u << 16 | 6)) { q[1] = AT; break; } }
	if (from == CF_VERTEX) {
		if (spawn) { program(AT, kSpawnVertex, sizeof kSpawnVertex); parent(AT); } else program(AT, kVertex, sizeof kVertex);
		for (uint32_t *q = draw; q < p; q++) if (*q == (0x7810u << 16 | 4)) { q[1] = AT; q[4] = 1 << 20 | 1 << 11; q[5] = 63u << 23 | 1 << 10 | 1; break; }
	}
	return p;
}
