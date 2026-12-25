// Copies a client's batch into the kernel's memory and checks every command of the copy. Only the copy ever runs, so what the client
// does to its own afterwards doesn't matter. What isn't on the lists is refused, and with it the whole job.
// The chip keeps a client's batch from writing registers and the GGTT, but lets it read any register; and it ignores loads of the
// registers that indirect draws need. So the copy is cut at each load: the kernel's ring does that one between two pieces.
// It is also cut behind each dispatch and each few draws, and there the ring's part says HP_MARK: between two pieces with a mark in between other programs
// may have the engine. One dispatch of very many groups becomes several of fewer; each group runs once and has the same number as before.
// It doesn't see what shaders do. Known: a shader that asks for a child thread can hang the engine (compute, pixel, vertex; about half of the
// tries), with batches that look like any other; such a job is stopped by the clock. In the runs that didn't hang
// the job waited for the child, as far as they could show it (README).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

enum {
	HP_COPY_MAX = (8 << 18) + 65536,    // dwords of copy a job may have: 8 MB and what the cuts add
	HP_PROG_MAX = 131072 + 49152,       // dwords for the ring in one job: loads and pieces, and 3 for each mark
	HP_MARK = 1, HP_MARK_WALK = 2,      // in the ring's part, not for the ring: here the job may stop for others; the second one behind a dispatch. No command looks like them
	HP_MARKS_MAX = 16384, HP_MARKS_THIN = 4096,     // marks in a job; after so many only every 16th dispatch gets one and none is split, so that a job of the greatest size keeps below the first
	HP_DRAWS = 16,                      // draws to a mark
	HP_SPLIT_FROM = 4096, HP_SPLIT = 16, HP_SPLIT_MORE = 64, HP_SPLIT_THREADS = 280,       // a dispatch of so many groups is split; into so many, or one for each 1,024 groups up to HP_SPLIT_MORE; with `fine` into HP_SPLIT_MORE whatever its number of groups; but each part starts at least so many threads: twice what the chip runs at once
	HP_LOADS_MAX = 40960, HP_STARTS_MAX = 1024, HP_DEPTH = 4,
	HP_CHUNK = 1 << 18,                 // dwords (1 MB): the copy's memory comes in such pieces
};
enum { HP_OK = 0, HP_REFUSED, HP_NOMAP, HP_LONG, HP_NOMEM };

struct HgtParse {
	// filled in by the caller
	void *ctx;
	bool (*fetch)(void *ctx, uint32_t va, uint32_t *page);          // copies the client's 4 KB at va. False: nothing mapped there
	uint32_t *(*chunk)(void *ctx, uint32_t n);                      // memory for dwords [n * HP_CHUNK, (n + 1) * HP_CHUNK) of the copy's space
	uint32_t first, limit;              // dwords in that space: the job's part, first even
	uint32_t base;                      // GGTT address of that space
	uint32_t *prog;                     // HP_PROG_MAX dwords: what the ring does
	uint32_t *page;                     // 1024 dwords for one page of the client's
	bool every;                         // for tests: a mark behind each single draw as well, and every dispatch in four parts
	bool coarse;                        // its pieces are known to be tiny: a mark behind every 16th dispatch only, as each costs some 0.2 us
	bool fine;                          // a single piece of this client's took long lately: marks behind each draw, and more parts of a dispatch
	bool compute;                       // in: a job of this connection before has set up the compute pipeline. out: also this one
	// state and result
	uint32_t at, progLen;               // where the copy goes on; the ring's part
	uint32_t loads, starts, start;      // start: of the piece that is being written
	uint32_t marks, draws, walks, splits;       // draws, walks: since the last mark
	bool walked;                        // the last draw or dispatch was a dispatch
	bool due;                           // a mark comes before the next command that doesn't belong to the last draw or dispatch
	struct Said { uint32_t cmd[4], base, marks; bool have; } said[2];       // the last MEDIA_INTERFACE_DESCRIPTOR_LOAD and MEDIA_CURBE_LOAD, what the dynamic state's base was then, the marks before it
	uint32_t dynamicBase;               // now
	uint32_t pageVa, *out, outChunk;
	uint32_t badVa, badCmd;             // where and what, when refused
	const char *why;
};
void hgtParseBegin(HgtParse *p);
int hgtParseBatch(HgtParse *p, uint32_t va, uint32_t bytes);        // one more batch of the job
int hgtParseEnd(HgtParse *p);
