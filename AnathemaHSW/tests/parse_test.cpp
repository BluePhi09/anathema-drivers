// Tests and fuzzing of the batch parser. Host tests: c++ -std=gnu++17 -g -fsanitize=address,undefined parse_test.cpp ../hgt_parse.cpp && ./a.out [SECONDS]
// With clang -fsanitize=fuzzer,address,undefined -DFUZZER the same checks run under libFuzzer. SPDX-License-Identifier: MIT
#define HGT_TESTS
#include "../hgt_parse.h"
#include "../hgt_regs.h"
#include "copyjob.h"
#include "rectjob.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

enum { VA = 0x10000, PAGES = 8, SPACE = 9 * HP_CHUNK, GG = 0x20000000 };
struct Client {
	bool compute = true;                                             // PAGES of memory at VA; seed: changes its memory after each page the parser takes
	std::vector<uint32_t> mem = std::vector<uint32_t>(PAGES * 1024);
	std::vector<std::unique_ptr<uint32_t[]>> chunk{9};
	std::unique_ptr<uint32_t[]> prog{new uint32_t[HP_PROG_MAX]}, page{new uint32_t[1024]};
	uint32_t seed = 0, fetches = 0;
	bool wrap = false, poor = false;                        // wrap: every address shows the same PAGES. poor: no memory for the second chunk
	HgtParse p{};
	uint32_t rnd() { seed = seed * 1103515245 + 12345; return seed >> 8 ^ seed << 16; }
	Client()
	{
		p.ctx = this; p.prog = prog.get(); p.page = page.get(); p.first = 0; p.limit = SPACE; p.base = GG;
		p.fetch = [](void *c, uint32_t va, uint32_t *to) {
			Client *k = (Client *)c; k->fetches++;
			if (va & 0xfff || va >> 31) { puts("fetch of a bad address"); abort(); }
			uint32_t i = (va - VA) / 4096;
			if (k->wrap) i %= PAGES; else if (i >= PAGES) return false;
			memcpy(to, &k->mem[i * 1024], 4096);
			if (k->seed) for (int n = 0; n < 64; n++) { uint32_t r = k->rnd(); k->mem[i * 1024 + r % 1024] = r & 0x400 ? MI(OP_LRI, 1) : k->rnd(); }
			return true;
		};
		p.chunk = [](void *c, uint32_t n) -> uint32_t * { Client *k = (Client *)c; if (n >= k->chunk.size() || (k->poor && n)) return nullptr; if (!k->chunk[n]) k->chunk[n].reset(new uint32_t[HP_CHUNK]); return k->chunk[n].get(); };
	}
	uint32_t out(uint32_t i) { return chunk.at(i / HP_CHUNK)[i % HP_CHUNK]; }
	int run(uint32_t va = VA, uint32_t bytes = PAGES * 4096) { p.compute = compute; hgtParseBegin(&p); int e = hgtParseBatch(&p, va, bytes); return e ? e : hgtParseEnd(&p); }
	int run(std::initializer_list<uint32_t> l) { std::fill(mem.begin(), mem.end(), 0xffffffff); uint32_t i = 0; for (uint32_t v : l) mem[i++] = v; mem[i] = MI(OP_BATCH_END, 0); return run(); }
};

#define BAD(...) do { printf("WRONG OUTPUT: "); printf(__VA_ARGS__); puts(""); fflush(stdout); abort(); } while (0)
static bool okReg(uint32_t r, bool load)
{
	auto in = [r](uint32_t a, uint32_t b) { return r >= a && r <= b && r % 4 == 0; };
	return in(0x2400, 0x241c) || r == 0x2420 || in(0x2430, 0x2440) || in(0x2500, 0x2508) || in(0x2600, 0x267c) || in(0x5280, 0x528c) || (!load && (in(0x2290, 0x2294) || in(0x2300, 0x235c) || in(0x5200, 0x521c) || in(0x5240, 0x525c)));
}
// Looks at what would run, by rules of its own (lengths as the command says them). Whatever the input was, this must hold
static void verify(Client &c)
{
	const HgtParse &p = c.p;
	uint32_t next = p.first, marks = 0;
	if (p.at > p.limit || p.progLen > HP_PROG_MAX) BAD("sizes");
	for (uint32_t i = 0; i < p.progLen;) {
		uint32_t h = c.prog[i], n = (h & 0xff) + 2, op = h >> 23;
		if (h == HP_MARK || h == HP_MARK_WALK) { if (!i || i + 1 == p.progLen || c.prog[i + 1] == HP_MARK || c.prog[i + 1] == HP_MARK_WALK) BAD("a mark without a piece at each side"); marks++; i++; continue; }
		if (op == OP_BATCH_START) {
			if (h != (MI(OP_BATCH_START, 0) | MI_BATCH_NON_SECURE)) BAD("start %x", h);
			uint32_t at = (c.prog[i + 1] - p.base) / 4;
			if (at != next || at & 1) BAD("piece at %x, not %x", at, next);
			for (;;) {
				if (at >= p.at) BAD("a piece without an end");
				uint32_t d = c.out(at), k = d >> 23, len = (d & 0xff) + 2;
				if (d == MI(OP_BATCH_END, 0)) { next = at + 1 + (~at & 1); break; }
				if (d >> 29 == 0) {
					if (d & 1 << 22) BAD("GGTT: %x", d);
					if (k == OP_NOOP || k == 0xc) len = 1;
					else if (k == OP_SRM) { if (!okReg(c.out(at + 1), false)) BAD("SRM %x", c.out(at + 1)); }
					else if (k != 0x1a && k != OP_STORE_DW) BAD("MI %x", d);
					if ((k == OP_SRM || k == OP_STORE_DW) && c.out(at + 2) >> 31) BAD("address");
				} else if (d >> 29 == 3) {
					uint32_t o = d >> 16;
					if (o == 0x6904 || o == 0x680b) len = 1;
					else if (o == 0x7917) len = (d & 0x1ff) + 2;
					else if (o == PIPE_CONTROL >> 16 && c.out(at + 1) & (1 << 24 | 1 << 23 | 1 << 21 | 1 << 8 | 1 << 18 | 1 << 19)) BAD("PIPE_CONTROL %x", c.out(at + 1));
					else if (o == PIPE_CONTROL >> 16 && (c.out(at + 2) & 4 || c.out(at + 2) >> 31)) BAD("PIPE_CONTROL address");
					else if (o == 0x7000 && c.out(at + 2) & 0x18) BAD("VFE");
					else if (o < 0x6101 || o > 0x7b00 || (o >= 0x7834 && o < 0x7900) || o == 0x7919) BAD("command %x", d);
				} else BAD("command %x", d);
				at += len;
			}
			i += 2;
		} else {
			if (i + n > p.progLen) BAD("ring part cut off");
			if (op == OP_LRI && n % 2 == 1 && h == MI(OP_LRI, n - 2)) { for (uint32_t k = 1; k < n; k += 2) if (!okReg(c.prog[i + k], true)) BAD("LRI %x", c.prog[i + k]); }
			else if (h == MI(OP_LRM, 1)) { if (!okReg(c.prog[i + 1], true) || c.prog[i + 2] >> 31) BAD("LRM"); }
			else if (h == MI(0x2a, 1)) { if (!okReg(c.prog[i + 1], false) || !okReg(c.prog[i + 2], true)) BAD("LRR"); }
			else BAD("on the ring: %x", h);
			i += n;
		}
	}
	if (marks != p.marks || marks > HP_MARKS_MAX) BAD("%u marks, not %u", marks, p.marks);
	if (next != p.at) BAD("%u dwords that no piece owns", p.at - next);
}
static int check(Client &c, uint32_t va = VA, uint32_t bytes = PAGES * 4096) { int e = c.run(va, bytes); if (!e) verify(c); else if (!c.p.why) BAD("no reason"); return e; }

// The groups of a dispatch in the order in which the chip starts them (manual, GPGPU_WALKER): X and Y begin again at 0
static void groups(const uint32_t *d, std::vector<uint64_t> &to)
{
	uint32_t x = d[3], y = d[5], z = d[7];
	for (;;) { to.push_back((uint64_t)z << 42 | (uint64_t)y << 21 | x); if (++x < d[4]) continue; x = 0; if (++y < d[6]) continue; y = 0; if (++z >= d[8]) return; }
}
// Dispatches in the copy, and all their groups
static uint32_t walks(Client &c, std::vector<uint64_t> &to, uint32_t *least)
{
	uint32_t n = 0; *least = ~0u;
	for (uint32_t i = c.p.first; i < c.p.at;) {
		const uint32_t d = c.out(i);
		if (d >> 16 == GPGPU_WALKER >> 16) { uint32_t w[11]; for (uint32_t k = 0; k < 11; k++) w[k] = c.out(i + k); const size_t was = to.size(); groups(w, to); n++; *least = std::min(*least, (uint32_t)(to.size() - was)); }
		i += d >> 29 == 3 ? (d & 0xff) + 2 : d >> 23 == OP_STORE_DW ? 4 : 1;
	}
	return n;
}

static uint32_t token(uint32_t r)                           // something that looks like a command
{
	static const uint32_t t[] = {MI(OP_LRI, 1), MI(OP_LRI, 3), MI(OP_LRM, 1), MI(0x2a, 1), MI(OP_SRM, 1), MI(OP_STORE_DW, 2), MI(OP_STORE_DW, 3), MI(0x1a, 3), MI(0xc, 0x82), MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT | 1 << 22,
		MI(OP_BATCH_END, 0), 0, 0, PIPE_CONTROL, PIPE_CONTROL + 1, STATE_BASE_ADDRESS | 8, GPGPU_WALKER | 9, 0x7b000005, 0x7b000405, MEDIA_VFE_STATE | 6, PIPELINE_SELECT, 0x78080003, 0x78090001, 0x79170001, 0x7917004f, 0x78200006, 0x2608, 0x2430, 0x2358, 0x5280, VA + 0x100, VA + 0x2000, VA + 0x7ff8, 0x1000, 1 << 14 | 1 << 20};
	return t[r % (sizeof t / 4)];
}

#ifdef FUZZER
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
	if (n < 8) return 0;
	static Client c;
	uint32_t f; memcpy(&f, d, 4); d += 4; n -= 4;
	std::fill(c.mem.begin(), c.mem.end(), f & 4 ? 0 : MI(OP_BATCH_END, 0)); memcpy(c.mem.data(), d, n < PAGES * 4096 ? n : PAGES * 4096);
	c.wrap = f & 1; c.poor = f & 8; c.seed = f & 2 ? f | 1 : 0; c.p.limit = f & 16 ? 256 : SPACE;
	check(c, VA + (f >> 8 & 0x7ffc), f >> 16 & 0xffff);
	return 0;
}
#else
static int fails;
#define YES(...) do { int e = c.run({__VA_ARGS__}); if (e) { printf("FAIL line %d refused: %s (%x)\n", __LINE__, c.p.why, c.p.badCmd); fails++; } else verify(c); } while (0)
#define NO(...) do { if (!c.run({__VA_ARGS__})) { printf("FAIL line %d went through\n", __LINE__); fails++; } } while (0)
int main(int argc, char **argv)
{
	Client c;
	const uint32_t A = 0x400000, BS = MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, CALL = BS | 1 << 22;
	// what hasvk sends
	YES(0); YES(MI(OP_STORE_DW, 2), 0, A, 1); YES(MI(OP_SRM, 1), 0x2358, A); YES(MI(OP_LRM, 1), 0x243c, A); YES(MI(0x2a, 1), 0x2678, 0x2400); YES(MI(OP_LRI, 3), 0x2408, 0, 0x240c, 0);
	YES(MI(0xc, 0x82)); YES(MI(0x1a, 3), 0x081u << 20 | 0x20 << 10, 0x481u << 20 | 0x21 << 10, 0x100u << 20, 0x180u << 20 | 2 << 10 | 0x31);
	YES(PIPE_CONTROL | 1, 3 << 14 | PC_CS_STALL, A, 0, 0); YES(0x7b000405, 4, 0, 0, 0, 0, 0); YES(GPGPU_WALKER | 0x509, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0); YES(GPGPU_WALKER | 9, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0); NO(GPGPU_WALKER | 9, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0);
	// an indirect draw: five loads, one piece before, one after
	c.run({MI(OP_STORE_DW, 2), 0, A, 1, MI(OP_LRM, 1), 0x2430, A, MI(OP_LRM, 1), 0x2434, A + 4, MI(OP_LRI, 1), 0x243c, 0, 0x7b000405, 4, 0, 0, 0, 0, 0});
	if (c.p.progLen != 2 + 3 + 3 + 3 + 2 || c.prog[2] != MI(OP_LRM, 1) || c.prog[12] != GG + 6 * 4) { puts("FAIL indirect draw"); fails++; }
	// the refused list of DESIGN.md 8
	const uint32_t G = MI_GLOBAL_GTT;
	NO(MI(OP_STORE_DW, 2) | G, 0, A, 1); NO(MI(OP_SRM, 1) | G, 0x2358, A); NO(MI(OP_LRM, 1) | G, 0x2430, A); NO(MI(OP_SET_CONTEXT, 0), 0); NO(MI(0x23, 1), 0, 0); NO(MI(0x14, 1), 0, 0); NO(MI(OP_ARB_ON_OFF, 0)); NO(MI(3, 0));
	NO(MI(0x16, 1), 0, 0); NO(MI(0x21, 1), 0, 0); NO(MI(OP_USER_INTERRUPT, 0)); NO(MI(7, 0)); NO(MI(0x28, 1), A, 0); NO(MI(0x26, 1), 0, 0); NO(MI(4, 0)); NO(MI(0, 1 << 22 | 5));
	for (uint32_t bit : {23, 21, 8, 24, 18, 19, 26, 31}) NO(PIPE_CONTROL, 1u << 14 | 1u << bit | PC_CS_STALL, A, 1);
	NO(PIPE_CONTROL, PC_QW_WRITE | PC_CS_STALL, A | 4, 1); NO(PIPE_CONTROL, PC_QW_WRITE | PC_CS_STALL, 0x80000000, 1); NO(PIPE_CONTROL, PC_CS_STALL, A, 1);
	NO(MEDIA_VFE_STATE | 6, 0, 0, 0, 0, 0, 0, 0); NO(PIPELINE_SELECT | 1); c.compute = false; NO(GPGPU_WALKER | 9, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0); YES(MEDIA_VFE_STATE | 6, 0, 1 << 2, 0, 0, 0, 0, 0, GPGPU_WALKER | 9, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0); c.compute = true;      // no media pipeline, no dispatch before the compute one is set up
	NO(MEDIA_VFE_STATE | 6, 0, 1 << 3, 0, 0, 0, 0, 0); NO(MEDIA_VFE_STATE | 6, 0, 1 << 4, 0, 0, 0, 0, 0); NO(MEDIA_VFE_STATE | 5, 0, 0, 0, 0, 0, 0);
	for (uint32_t r : {(uint32_t)GTIMR, (uint32_t)PP_DIR_BASE, 0x44040u, 0x60000u, 0x70008u, (uint32_t)L3SQCREG1, (uint32_t)L3CNTLREG2, (uint32_t)SCRATCH1, (uint32_t)ROW_CHICKEN3, 0x2214u, 0x2601u, 0x2680u, 0x9000u, (uint32_t)RPNSWREQ}) { NO(MI(OP_SRM, 1), r, A); NO(MI(OP_LRI, 1), r, 0); NO(MI(OP_LRM, 1), r, A); NO(MI(0x2a, 1), r, 0x2600); NO(MI(0x2a, 1), 0x2600, r); NO(MI(OP_LRI, 3), 0x2600, 0, r, 0); }
	// how the level 3 cache is split and whether atomics run there is the kernel's alone (atomics without a part for data can take the whole PC down): of all registers there are, no kind of load reaches others than those on the list
	for (uint32_t r = 0; r < 0x200000; r += 4) for (int how = 0; how < 4; how++) {
		const uint32_t cmd[4][6] = {{MI(OP_LRI, 1), r, 0, MI(OP_BATCH_END, 0)}, {MI(OP_LRI, 3), 0x2600, 0, r, 0, MI(OP_BATCH_END, 0)}, {MI(OP_LRM, 1), r, A, MI(OP_BATCH_END, 0)}, {MI(0x2a, 1), 0x2600, r, MI(OP_BATCH_END, 0)}};
		memcpy(c.mem.data(), cmd[how], sizeof cmd[how]); const bool through = !c.run(VA, 24), l3 = (r >= 0xb000 && r < 0xb200) || r == ROW_CHICKEN3 || r == SQ_CHICKEN_MBC;
		if (through != okReg(r, true) || (through && l3)) { printf("FAIL load %d of register %x %s\n", how, r, through ? "went through" : "refused"); fails++; }
	}
	NO(MI(OP_LRI, 1), 0x2358, 0); NO(MI(OP_LRI, 1) | 1 << 8, 0x2600, 0); NO(MI(OP_LRI, 2), 0x2600, 0, 0); NO(MI(OP_LRM, 1), 0x2430, A | 1); NO(MI(OP_LRM, 1), 0x2430, 0x80000000); NO(MI(OP_LRM, 2), 0x2430, A, 0);
	NO(MI(0x1a, 0), 0x181u << 20); NO(MI(0x1a, 0), 0x180u << 20 | 0x20 << 10 | 0x31);
	NO(0x7b000004, 4, 0, 0, 0, 0); NO(0x7b000006, 4, 0, 0, 0, 0, 0, 0, 0); NO(0x78340000, 0); NO(0x79190001, 0, 0); NO(MEDIA_OBJECT | 4, 0, 0, 0, 0, 0); NO(2u << 29); NO(7u << 29); NO(0x54000000 | 1, 0, 0);
	// chains and calls
	c.run({BS, VA + 0x1000}); c.mem[1024] = MI(OP_STORE_DW, 2); c.mem[1025] = 0; c.mem[1026] = A; c.mem[1027] = 7; c.mem[1028] = MI(OP_BATCH_END, 0);
	if (check(c) || c.p.at != 6 || c.out(3) != 7) { puts("FAIL chain"); fails++; }
	c.mem[0] = CALL; c.mem[2] = PIPELINE_SELECT; c.mem[3] = MI(OP_BATCH_END, 0);       // the caller goes on after a call
	if (check(c) || c.out(4) != PIPELINE_SELECT) { puts("FAIL call"); fails++; }
	NO(BS, VA); if (c.p.starts != HP_STARTS_MAX + 1) { puts("FAIL loop"); fails++; }
	NO(CALL, VA); NO(CALL, 0x90000000); NO(BS, 0x7000000); NO(MI(OP_BATCH_START, 0) | MI_BATCH_NON_SECURE, VA); NO(BS | 1 << 15, VA + 0x1000);
	for (uint32_t deep = 1; deep <= HP_DEPTH + 1; deep++) {
		for (uint32_t i = 0; i < deep; i++) { c.mem[i * 16] = CALL; c.mem[i * 16 + 1] = VA + i * 64 + 64; c.mem[i * 16 + 2] = MI(OP_BATCH_END, 0); }
		c.mem[deep * 16] = MI(OP_BATCH_END, 0);
		if (!check(c) != (deep <= HP_DEPTH)) { printf("FAIL %u calls deep\n", deep); fails++; }
	}
	// cut off: by its length, by the memory's end, in the middle of a command
	c.run({MI(OP_STORE_DW, 2), 0, A, 1}); for (uint32_t b = 0; b < 20; b += 4) if (!c.run(VA, b)) { printf("FAIL cut at %u\n", b); fails++; } if (c.run(VA, 20)) { puts("FAIL whole"); fails++; }
	std::fill(c.mem.begin(), c.mem.end(), 0); if (c.run(VA, 1 << 20) != HP_NOMAP || c.run(VA) == 0) { puts("FAIL end of memory"); fails++; }
	c.wrap = true; if (c.run(VA, 0x40000000) != HP_LONG) { puts("FAIL endless"); fails++; }
	std::fill(c.mem.begin(), c.mem.end(), 0); for (uint32_t i = 0; i + 3 <= c.mem.size(); i += 3) { c.mem[i] = MI(OP_LRI, 1); c.mem[i + 1] = 0x2600; } c.mem[c.mem.size() - 1] = c.mem[c.mem.size() - 2] = 0;
	if (c.run(VA, 0x40000000) != HP_LONG) { puts("FAIL endless loads"); fails++; } c.wrap = false;
	// marks: behind each dispatch and what belongs to it, behind the 16th draw, behind each with `every` or `fine`; none at the end
	{
		const uint32_t W[] = {GPGPU_WALKER | 9, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, MEDIA_STATE_FLUSH, 0, PIPE_CONTROL, PC_CS_STALL, 0, 0}, D[] = {0x7b000005, 4, 0, 3, 0, 1, 0};
		auto many = [&](const uint32_t *d, uint32_t n, uint32_t times, uint32_t rest) { std::fill(c.mem.begin(), c.mem.end(), 0); uint32_t at = 0; while (times--) for (uint32_t i = 0; i < n; i++) c.mem[at++] = d[i]; if (rest) { c.mem[at] = MI(OP_STORE_DW, 2); c.mem[at + 2] = A; at += 4; } c.mem[at] = MI(OP_BATCH_END, 0); if (check(c)) { puts("FAIL marks: refused"); fails++; } return c.p.marks; };
		auto is = [&](const char *what, uint32_t got, uint32_t want) { if (got != want) { printf("FAIL marks: %s: %u, not %u\n", what, got, want); fails++; } };
		is("5 dispatches", many(W, 17, 5, 0), 4); is("5 dispatches and more", many(W, 17, 5, 1), 5); c.p.coarse = true; is("40 dispatches, known as tiny", many(W, 17, 40, 0), 2); c.p.fine = true; is("the same, fine", many(W, 17, 40, 0), 39); c.p.coarse = c.p.fine = false; is("40 draws", many(D, 7, 40, 0), 2); is("16 draws", many(D, 7, 16, 0), 0);
		c.p.every = true; is("40 draws, every", many(D, 7, 40, 0), 39); c.p.every = false; c.p.fine = true; is("40 draws, fine", many(D, 7, 40, 0), 39); c.p.fine = false;
		if (many(W, 17, 3, 0) != 2 || c.prog[2] != HP_MARK_WALK || c.prog[5] != HP_MARK_WALK) { puts("FAIL marks: behind dispatches"); fails++; } c.p.fine = true; many(D, 7, 40, 0); c.p.fine = false;
		if (c.prog[2] != HP_MARK || c.prog[4] != GG + (40 * 7 / 40 + 1) * 4) { puts("FAIL marks: where"); fails++; }
		// so many that nothing fits any more: they get fewer, spread to the job's end, and big ones aren't split; the job isn't refused. The batch is called again and again
		for (uint32_t big = 0; big < 2; big++) {
		std::fill(c.mem.begin(), c.mem.end(), 0); uint32_t at = 1024; for (int i = 0; i < 200; i++) for (int k = 0; k < 13; k++) c.mem[at++] = k == 4 && big ? 65536 : W[k]; c.mem[at] = MI(OP_BATCH_END, 0);
		for (uint32_t i = 0; i < 480; i++) { c.mem[i * 2] = CALL; c.mem[i * 2 + 1] = VA + 4096; } c.mem[960] = MI(OP_BATCH_END, 0);
		if (check(c)) { printf("FAIL 96000 dispatches: %s\n", c.p.why); fails++; } if (c.p.marks < HP_MARKS_THIN || c.p.marks > 10500 || c.p.progLen > HP_PROG_MAX / 2) { printf("FAIL %u marks\n", c.p.marks); fails++; }
		}
	}
	// the constants of dispatches are loaded again behind each mark, before the next dispatch or part of one; not if the program does it itself, nothing was cut, or the address means another place now
	{
		#define W1 GPGPU_WALKER | 9, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0
		#define CB MEDIA_CURBE_LOAD | 2, 0, 64, 0x280
		#define D1 0x7b000005, 4, 0, 3, 0, 1, 0
		#define SBA(a) STATE_BASE_ADDRESS | 8, 1, 1, (a) | 1, 1, 1, 0, 1, 0, 1
		auto loads = [&](const char *what, std::initializer_list<uint32_t> l, bool every, uint32_t want) { c.p.every = every; const int e = c.run(l); c.p.every = false; uint32_t n = 0; if (!e) verify(c); for (uint32_t i = 0; i + 3 < c.p.at; i++) n += c.out(i) == (MEDIA_CURBE_LOAD | 2) && c.out(i + 2) == 64 && c.out(i + 3) == 0x280; if (e || n != want) { printf("FAIL constants: %s: %u loads, not %u (%d)\n", what, n, want, e); fails++; } };
		loads("every dispatch behind a mark", {SBA(0x20000), CB, W1, D1, W1, W1}, true, 3); loads("no draw", {SBA(0x20000), CB, W1, W1, W1}, true, 3); loads("itself", {SBA(0x20000), CB, W1, D1, CB, W1}, true, 2);
		loads("not cut", {SBA(0x20000), CB, D1, W1}, false, 1); loads("other base", {SBA(0x20000), CB, W1, D1, SBA(0x40000), W1}, true, 1); loads("there and back", {SBA(0x20000), CB, W1, SBA(0x40000), D1, SBA(0x20000), W1}, true, 2);
		loads("new pipeline state", {SBA(0x20000), CB, W1, D1, MEDIA_VFE_STATE | 6, 0, 1 << 2, 0, 0, 0, 0, 0, W1}, true, 1); loads("split", {SBA(0x20000), CB, GPGPU_WALKER | 9, 0, 0, 0, 65536, 0, 1, 0, 1, 0, 0}, false, 64);
	}
	// a dispatch of many groups in parts: the same groups in the same order, whatever its shape and starting numbers
	{
		uint32_t y = 7, split = 0, whole = 0; auto r = [&](uint32_t n) { y = y * 1103515245 + 12345; return (y >> 8) % n; };
		auto one = [&](const uint32_t *w, bool fine, uint32_t *n, bool every = false) { std::fill(c.mem.begin(), c.mem.end(), 0); std::copy(w, w + 11, c.mem.begin()); c.mem[11] = MEDIA_STATE_FLUSH; c.mem[13] = MI(OP_BATCH_END, 0); c.p.fine = fine; c.p.every = every; std::vector<uint64_t> a, b; uint32_t least; groups(w, a);
			if (check(c)) { puts("FAIL split: refused"); fails++; return; } *n = walks(c, b, &least); c.p.fine = c.p.every = false; if (a != b) { printf("FAIL split: %u groups in %u parts, not %zu, of %u-%u %u-%u %u-%u\n", (uint32_t)b.size(), *n, a.size(), w[3], w[4], w[5], w[6], w[7], w[8]); fails++; }
			if (*n > 1 && (c.p.marks != *n - 1 || c.p.splits != 1)) { puts("FAIL split: marks"); fails++; } };
		for (int i = 0; i < 4000 && fails < 20; i++) {
			uint32_t w[11] = {GPGPU_WALKER | 9, 0, 1u << 30 | r(8) | r(4) << 8 | r(2) << 16, 0, 0, 0, 0, 0, 0, 0xffff, ~0u}, n; const uint32_t most[] = {1, 3, 20, 70, 300};
			for (int k = 0; k < 3; k++) { w[3 + 2 * k] = r(3) ? 0 : r(9); w[4 + 2 * k] = w[3 + 2 * k] + 1 + r(most[r(k ? 4 : 5)]); }
			one(w, r(2), &n, i % 4 == 0); (n > 1 ? split : whole)++;
		}
		auto shape = [&](uint32_t x, uint32_t yy, uint32_t z, bool fine, uint32_t from, uint32_t to, uint32_t threads = 1) { const uint32_t w[] = {GPGPU_WALKER | 9, 0, 1u << 30 | (threads - 1), 0, x, 0, yy, 0, z, 0xffff, ~0u}; uint32_t n; one(w, fine, &n); if (n < from || n > to) { printf("FAIL split: %u x %u x %u in %u parts\n", x, yy, z, n); fails++; } };
		shape(240, 135, 1, false, 31, 31); shape(100, 100, 1, false, 16, 16); shape(240, 135, 1, true, 64, 64); shape(65536, 1, 1, false, 64, 64); shape(65536, 2, 1, false, 64, 64); shape(64, 64, 64, true, 64, 64); shape(100, 40, 1, false, 1, 1); shape(200, 5, 1, true, 3, 5); shape(100, 1, 1, true, 1, 1); shape(1, 1, 5000, false, 16, 17); shape(70, 1, 1, true, 16, 16, 64); shape(3, 70000, 1, true, 64, 64);
		if (split < 500 || whole < 500) { printf("FAIL split: %u split, %u whole\n", split, whole); fails++; }
		printf("  %u dispatches of random shapes split, %u left whole: the same groups in the same order\n", split, whole);
	}
	// the test jobs of this folder
	std::vector<uint32_t> t(1024); std::fill(c.mem.begin(), c.mem.end(), 0); uint32_t *e = copyPages(rectJob(c.mem.data(), t.data(), 0x20000, RectJob{A, 64, 64, 256, 0, 0, 64, 64, 1, 1, 1, 1}), 0x20000, 0, 4); *e = MI(OP_BATCH_END, 0);
	if (check(c)) { printf("FAIL draw and copy: %s %x\n", c.p.why, c.p.badCmd); fails++; }
	std::vector<uint32_t> good(c.mem.begin(), c.mem.begin() + (e - c.mem.data()) + 1);
	// random: tokens, damaged good batches, memory that changes while it is read
	uint32_t x = 1; auto rnd = [&]() { x ^= x << 13; x ^= x >> 17; return x ^= x << 5; };
	auto t0 = std::chrono::steady_clock::now(); double T = argc > 1 ? atof(argv[1]) : 3; uint64_t runs = 0, through = 0, moved = 0;
	while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < T) for (int k = 0; k < 200; k++) {
		uint32_t n = 1 + rnd() % 64, kind = rnd() % 4;
		std::fill(c.mem.begin(), c.mem.begin() + 1200, MI(OP_BATCH_END, 0));
		if (kind < 2) for (uint32_t i = 0; i < n; i++) c.mem[i] = rnd() % 5 ? token(rnd()) : rnd() % 3 ? 0 : rnd();
		else { std::copy(good.begin(), good.end(), c.mem.begin()); if (kind == 3) for (uint32_t i = rnd() % 4; i--;) c.mem[rnd() % good.size()] ^= 1u << rnd() % 32; else for (uint32_t i = 0; i < 3; i++) { uint32_t at = rnd() % good.size(); c.mem[at] = token(rnd()); } }
		c.p.every = rnd() % 4 == 0; c.p.fine = rnd() % 4 == 0; c.seed = rnd() % 3 ? 0 : rnd(); c.wrap = rnd() % 8 == 0; moved += c.seed != 0;
		runs++; through += !check(c, VA, rnd() % 4 ? PAGES * 4096 : rnd() % 4096); c.seed = 0; c.wrap = false;
	}
	c.p.every = c.p.fine = false;
	std::fill(c.mem.begin(), c.mem.end(), 0); for (uint32_t i = 0; i + 4 <= c.mem.size(); i += 4) { c.mem[i] = MI(OP_STORE_DW, 2); c.mem[i + 2] = A; } c.mem[c.mem.size() - 4] = MI(OP_BATCH_END, 0);
	t0 = std::chrono::steady_clock::now(); uint64_t bytes = 0; for (int i = 0; i < 2000; i++) { fails += c.run() != 0; bytes += c.p.at * 4; }
	printf("  %.2f GB/s with short commands\n", bytes / std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count());
	printf("parser: %s; %lu random batches, %lu went through, %lu with memory that changed meanwhile\n", fails ? "FAILED" : "all passed", runs, through, moved);
	return fails != 0;
}
#endif
