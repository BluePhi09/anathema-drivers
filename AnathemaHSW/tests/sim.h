// A Haswell render engine in a few hundred lines, for hgt's host tests: registers, GGTT, ring, contexts, page tables with
// a directory that is read when it is loaded and a TLB that forgets nothing by itself. It is strict where the real chip
// is only unreliable: what must not happen counts as a violation. SPDX-License-Identifier: MIT
#pragma once
#include "../hgt.h"
#include "../hgt_regs.h"
#include "../hgt_eu.h"
#include "../hgt_kernels.h"
#include "copyjob.h"
#include <map>
#include <set>
#include <vector>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

enum { BORDER = 65536 };

struct Sim {
	std::map<uint32_t, uint32_t> reg;
	std::vector<uint32_t> gtt = std::vector<uint32_t>(HGT_GGTT_END, 0xdead0000);
	std::map<uint64_t, uint8_t *> mem;              // bus page -> host memory
	std::map<uint32_t, uint32_t> gtlb;              // GGTT entries the chip has read
	std::map<uint32_t, uint32_t> tlb;               // va page -> entry
	uint32_t pde[512] = {}, ctx = 0, gpr[16] = {};
	uint64_t nextBus = 0x100000000ull, t = 0, busyUntil = 0;
	bool busyMoves = false;                         // the job starts new threads meanwhile
	int violations = 0, privileged = 0, allocs = 0;
	uint32_t odd = 0;                               // so many of the next reads of the directory around a job say bit 0, too; with oddStays the register does
	bool oddStays = false;
	bool mute = false;                              // the chip's word on its directory at a change of client is lost
	bool inBatch = false, dead = false, verbose = false, resetWorks = true, wakes = true, resetting = false;
	// reads of the ring's registers that say something else than the register does: one in wildIn, until wildUntil; the chip itself is well
	uint32_t wildIn = 0, wildKind = 0; uint64_t wildFrom = 0, wildUntil = ~0ull, wilds = 0, wildSeed = 1;       // kind 0: any number, 1: 0, 2: all ones, 3: the answer before
	uint32_t wildLast = 0; bool wildAll = false, duped = false;             // wildAll: every register, not only the ring's, and what is written is lost. duped: it may believe the engine awake until it wakes it itself
	uint32_t wild(uint32_t r, uint32_t v)
	{
		if (!wildIn || (!wildAll && (r < 0x2000 || r > 0x2fff)) || t < wildFrom || t > wildUntil) return v;
		wildSeed = wildSeed * 6364136223846793005ull + 1442695040888963407ull;
		const uint32_t before = wildLast; wildLast = v;
		if ((wildSeed >> 33) % wildIn) return v;
		wilds++;
		return wildKind == 0 ? (uint32_t)(wildSeed >> 20) : wildKind == 1 ? 0 : wildKind == 2 ? ~0u : before;
	}
	uint32_t bb = 0;
	bool bbGG = false;                              // the batch comes from the GGTT
	// the execution units: what the last job left in the registers of each thread and in both halves of local memory, and whose it is
	uint32_t surfBase = 0, dynBase = 0, insBase = 0, desc = 0, curbe = 0, cleared = 0, left = 1, kernelDir = (BORDER + 65536) * 4 << 10;
	bool vfe = false, media = false;                // MEDIA_VFE_STATE is there; the media pipeline's state goes into the next image, but for descriptors and constants, which the real chip loses at least once a program has drawn: a flush with "generic media state clear" ends that, until something of it is said anew (manual, MI_SET_CONTEXT)
	bool spawner = false;                           // a thread was asked for and hasn't started: only a reset ends that
	int clears = 0, lazy = 0;                       // lazy: so many jobs miss a hardware thread
	bool byGroup = false;                           // a program that turns: its number is the time that EU_THREADS groups take together, not that of any dispatch
	uint64_t euFree = 0, tailUntil = 0;             // byGroup: the units are given out until then (the next dispatch joins in); the last group ends: what stalls waits for it
	uint64_t walks = 0, groups = 0;                 // dispatches and groups of clients

	std::map<void *, uint64_t *> live;              // what a driver that gave the chip up keeps for good
	Sim() { reg[LCPLL_CTL] = 0x44000037; }
	~Sim() { for (auto &m : live) { ::free(m.first); delete[] m.second; } }
	void bad(const char *w) { violations++; printf("  violation: %s\n", w); }
	uint32_t *phys(uint32_t e, uint32_t off)
	{
		uint64_t a = (e & 0xfffff000u) | (uint64_t)(e & 0x7f0) << 28;
		auto i = mem.find(a);
		if (!(e & 1) || i == mem.end()) { bad("access to memory the driver doesn't own"); static uint32_t junk[1024]; return junk; }
		return (uint32_t *)(i->second + (off & 0xffc));
	}
	uint32_t *gg(uint32_t a) { return phys(gtlb.emplace(a >> 12, gtt[a >> 12]).first->second, a); }
	uint32_t *pp(uint32_t a)
	{
		uint32_t p = a >> 12;
		if (a >> 31) { bad("address over 2 GB"); p = 0; }
		if (!tlb.count(p)) { uint32_t d = pde[p >> 10]; tlb[p] = *phys((d & 0xfffff000u) | (d & 0x7f0) | 1, (p & 1023) * 4); }
		return phys(tlb[p], a);
	}
	void loadDir(uint32_t v)
	{
		reg[PP_DIR_BASE] = v;
		for (int i = 0; i < 512; i++) pde[i] = gtt[(v >> 10) / 4 + i];
	}
	bool idle() { return dead || t < tailUntil ? false : (!(reg[RING_CTL] & 1) || (!inBatch && reg[RING_HEAD] == reg[RING_TAIL])); }
	void image(uint32_t page, bool save)
	{
		uint32_t *d = gg(page << 12);
		uint32_t *state[] = {&surfBase, &dynBase, &insBase, &desc, &curbe}; const uint32_t none = 0xbad00000;
		if (save) { memcpy(d + 8, gpr, sizeof gpr); for (int i = 0; i < 5; i++) d[24 + i] = i < 3 ? *state[i] : none; d[29] = media && vfe; d[2] = reg[PP_DIR_BASE]; d[0] = 0x600d; return; }
		if (d[0] != 0x600d) { bad("restored a register image nobody saved"); return; }
		memcpy(gpr, d + 8, sizeof gpr); for (int i = 0; i < 5; i++) *state[i] = d[24 + i]; vfe = media = d[29];
		if (d[2] != reg[PP_DIR_BASE]) loadDir(d[2]);       // the image carries the directory along
	}
	void step()
	{
		if (dead || !(reg[RING_CTL] & 1) || reg[RING_MI_MODE] & STOP_RING) return;
		if (!inBatch && reg[RING_HEAD] == reg[RING_TAIL]) return;
		if (t < busyUntil) { reg[CS_INVOCATION_COUNT] += busyMoves; return; }
		uint32_t ringLen = (reg[RING_CTL] & 0x1ff000) + 4096;
		bool user = inBatch;
		auto next = [&]() -> uint32_t {
			if (user) { uint32_t v = bbGG ? *gg(bb) : *pp(bb); bb += 4; return v; }
			uint32_t v = *gg(reg[RING_START] + reg[RING_HEAD]);
			reg[RING_HEAD] = (reg[RING_HEAD] + 4) % ringLen;
			return v;
		};
		if (t < tailUntil) {                            // a command that waits for all threads
			auto look = [&](uint32_t dw) { return user ? bbGG ? *gg(bb + dw * 4) : *pp(bb + dw * 4) : *gg(reg[RING_START] + (reg[RING_HEAD] + dw * 4) % ringLen); };
			if (look(0) == PIPE_CONTROL && look(1) & PC_CS_STALL) return;
			if (look(0) >> 23 == OP_SET_CONTEXT) bad("a change of client while its threads still run");
		}
		uint32_t c = next(), op = c >> 23, r, a, v;
		reg[RING_IPEHR] = c;
		if (c == PIPE_CONTROL) {
			uint32_t f = next(); a = next(); v = next(); uint32_t v2 = 0; (void)v2;
			if (f & PC_TLB_INV) tlb.clear();
			if (f & PC_MEDIA_CLEAR) media = false;
			if (f & PC_QW_WRITE) { if (user && (f & (PC_GLOBAL_GTT | 1 << 21 | 1 << 23) || a & 4)) privileged++; else *(f & PC_GLOBAL_GTT ? gg(a) : pp(a)) = v; }
			return;
		}
		if (c >> 29 == 3) {
			uint32_t d[16] = {c}, n = c >> 16 == PIPELINE_SELECT >> 16 ? 0 : (c & 0xff) + 1;
			for (uint32_t i = 1; i <= n; i++) { uint32_t x = next(); if (i < 16) d[i] = x; }
			if (!user) bad("a shader command in the ring");
			auto at = [&](uint32_t va) { return *pp(va); };
			switch (c & 0xffff0000) {
			case STATE_BASE_ADDRESS: surfBase = d[2] & ~0xfffu; dynBase = d[3] & ~0xfffu; insBase = d[5] & ~0xfffu; break;
			case PIPELINE_SELECT: case MEDIA_STATE_FLUSH: break;
			case MEDIA_VFE_STATE: if ((d[2] >> 16) != EU_THREADS - 1) bad("not all threads"); vfe = media = true; break;
			case MEDIA_CURBE_LOAD: curbe = dynBase + d[3]; media = true; break;
			case MEDIA_INTERFACE_DESCRIPTOR_LOAD: desc = dynBase + d[3]; media = true; break;
			case GPGPU_WALKER: {
				if (!vfe) { if (verbose) puts("  a dispatch without MEDIA_VFE_STATE"); dead = true; break; }       // as the real chip did
				uint32_t dd = desc + 32 * d[1], code = insBase + at(dd), surfs = surfBase + (at(dd + 12) & 0xffe0), out = at(surfBase + at(surfs) + 4);
				auto is = [&](const uint32_t *k, uint32_t bytes) { for (uint32_t i = 0; i < bytes / 4; i++) if (at(code + i * 4) != k[i]) return false; return true; };
				// X and Y begin again at 0 and not at their starting numbers (manual, GPGPU_WALKER dwords 3 and 5)
				const uint64_t all = (uint64_t)(d[8] - d[7] - 1) * d[6] * d[4] + (uint64_t)(d[6] - d[5] - 1) * d[4] + d[4] - d[3];
				if (reg[PP_DIR_BASE] != kernelDir) { walks++; groups += all; }
				if (is(kCopy, sizeof kCopy)) {                  // copyjob.h's
					uint32_t to = at(surfBase + at(surfs + 4) + 4);
					for (uint32_t g = d[3]; g < d[4]; g++) for (uint32_t w = 0; w < 16; w++) { uint32_t o = g / 4 * 4096 + g % 4 * 64 + w * 4; *pp(to + o) = *pp(out + o); }
				} else if (is(kClearSlm, sizeof kClearSlm)) {   // hgt_eu.cpp's: first the two with local memory, then the rest
					if ((at(dd + 20) >> 16 & 31) != 16 || d[4] != 2 || at(curbe)) bad("not all local memory");
					for (uint32_t i = 0; i < 2; i++) *pp(out + i * 4) = *pp(out + 0xc00 + i * 4) = at(curbe + 4);
					cleared = 1;
				} else if (is(kClear, sizeof kClear)) {
					if (!cleared || d[4] != EU_THREADS - 2 || at(curbe + 12) != d[4] - 1) bad("not every thread");
					for (uint32_t i = lazy ? 3 : 2; i < EU_THREADS; i++) *pp(out + i * 4) = at(curbe + 4);
					cleared = lazy ? 0 : 2;
					if (lazy) lazy--;
				} else if (is(kSpin, sizeof kSpin)) {           // a turn is a microsecond
					uint32_t n = at(curbe); if (byGroup && n) { euFree = (euFree > t ? euFree : t) + n * 1000ull * all / EU_THREADS; busyUntil = euFree; tailUntil = euFree + n * 1000ull; } else busyUntil = n ? t + n * 1000ull : ~0ull; busyMoves = d[4] > EU_THREADS;
				} else bad("no program");
				break; }
			default: bad("unknown shader command");
			}
			return;
		}
		switch (op) {
		case OP_NOOP: if (user && !c && (bb & 0xfff)) for (uint32_t *x = bbGG ? gg(bb) : pp(bb); (bb & 0xfff) && !*x; x++) bb += 4; break;      // the rest of the page at once
		case OP_ARB_ON_OFF: break;
		case 0x23: next(); next(); if (user) privileged++; else bad("GGTT update"); break;
		case 0x28: next(); next(); if (user) privileged++; break;
		case 0x2a: r = next(); a = next(); if (user) privileged++; else { auto g = [&](uint32_t x) -> uint32_t & { return x >= 0x2600 && x < 0x2640 ? gpr[(x - 0x2600) / 4] : reg[x]; }; g(a) = g(r); } break;
		case 0x1a: for (uint32_t n = (c & 0x3f) + 1; n--;) next(); break;
		case 0xc: break;
		case 0x21: next(); next(); if (user) privileged++; else bad("store by index"); break;
		case 7: if (user) privileged++; break;
		case OP_USER_INTERRUPT: reg[GTIIR] |= 1; break;
		case OP_BATCH_END: if (!user) bad("batch end in the ring"); inBatch = false;
			if (reg[PP_DIR_BASE] == kernelDir && cleared == 2) { left = 0; clears++; }
			cleared = 0; break;
		case OP_BATCH_START: bb = next(); bbGG = !(c & MI_BATCH_PPGTT); if (!user && !(c & MI_BATCH_NON_SECURE)) bad("privileged batch");
			if (spawner && left && left != (reg[PP_DIR_BASE] & ~1u) && !user) bad("a thread that another asked for starts in this one's time");
			if (!user && reg[PP_DIR_BASE] != kernelDir) {
				if (left && left != (reg[PP_DIR_BASE] & ~1u)) bad("a client finds what another left in the execution units");
				left = reg[PP_DIR_BASE] & ~1u;
			}
			if ((!(reg[SCRATCH1] & SCRATCH1_L3_ATOMICS_DISABLE) || !(reg[ROW_CHICKEN3] & ROW3_L3_ATOMICS_DISABLE)) && !(reg[L3CNTLREG2] >> 21 & 0x3f)) bad("atomics in a level 3 cache without a part for data");
			inBatch = true; break;
		case OP_LRI: for (uint32_t n = ((c & 0xff) + 1) / 2; n--;) { r = next(); v = next(); if (user) privileged++; else if (r >= 0x2600 && r < 0x2640) gpr[(r - 0x2600) / 4] = v; else reg[r] = v; } break;
		case OP_STORE_DW: next(); a = next(); v = next(); if (c & MI_GLOBAL_GTT) { if (user) { privileged++; break; } *gg(a) = v; } else *pp(a) = v; break;
		case OP_SRM: case OP_LRM:
			r = next(); a = next();
			if (user && (c & MI_GLOBAL_GTT || op == OP_LRM)) { privileged++; break; }    // a client can read registers: seen on the real chip
			{ if (mute && r == PP_DIR_BASE && (a & 0xfff) == HGT_HWS_DIR * 4) break; uint32_t *m = c & MI_GLOBAL_GTT ? gg(a) : pp(a), *g = r >= 0x2600 && r < 0x2640 ? &gpr[(r - 0x2600) / 4] : &reg[r]; if (op == OP_SRM) *m = *g; else *g = *m;
			  if (odd && r == PP_DIR_BASE && (a & 0xfff) >= HGT_HWS_JOBS * 4) { odd--; *m |= 1; if (oddStays) *g |= 1; } }
			break;
		case OP_SET_CONTEXT:
			a = next();
			if (user) { privileged++; break; }
			if (ctx) image(ctx, true);
			ctx = a >> 12;
			if (!(a & MI_RESTORE_INHIBIT)) image(ctx, false); else { surfBase = dynBase = insBase = desc = curbe = 0xbad00000; vfe = media = false; }       // nobody may count on what was there
			break;
		default: printf("  unknown command %08x\n", c); dead = true;
		}
	}
	uint32_t rd(uint32_t r)
	{
		if (r >= GSM) return gtt[(r - GSM) / 4];
		if (!duped && r < GT_DOMAIN_END && r != GDRST && (!(reg[FORCEWAKE_ACK] & 1) || resetting)) bad("register of a sleeping engine read");
		step();
		if (r == RING_MI_MODE) return (reg[r] & 0xffff & ~MODE_IDLE) | (idle() || (reg[r] & STOP_RING && !dead) ? MODE_IDLE : 0);
		if (r == RING_INSTDONE) return ~1u & ~(spawner ? (uint32_t)INSTDONE_SPAWNER : 0);
		if (r == RING_ACTHD) return inBatch ? bb : reg[RING_HEAD];
		return reg[r];
	}
	void wr(uint32_t r, uint32_t v)
	{
		if (r >= GSM) { if ((r - GSM) / 4 < BORDER + HGT_GUARD) bad("wrote a GGTT entry of the display"); else if (!v && reg[RING_CTL] & 1 && (r - GSM) / 4 == reg[RING_START] >> 12) bad("the addresses of a running engine taken away"); else gtt[(r - GSM) / 4] = v; return; }
		if (r == FORCEWAKE_MT && !wakes) return;
		if (!duped && r != FORCEWAKE_MT && r < GT_DOMAIN_END && (!(reg[FORCEWAKE_ACK] & 1) || resetting)) bad("register of a sleeping engine written");
		if (r == FORCEWAKE_MT) { duped = false; reg[FORCEWAKE_ACK] = (reg[FORCEWAKE_ACK] & ~(v >> 16)) | (v & v >> 16); return; }
		if (r >= 0x40000 && r < 0x80000 && (r < 0x44010 || r > 0x4401c)) bad("wrote a display register");
		if (r == GDRST) {
			if (v & ~GRDOM_RENDER) bad("reset of more than the render engine");
			if (!resetWorks) { reg[r] = v; resetting = true; return; }
			reg[RING_CTL] = reg[RING_HEAD] = reg[RING_TAIL] = reg[RING_MI_MODE] = 0; reg[SCRATCH1] = reg[ROW_CHICKEN3] = reg[L3SQCREG1] = reg[L3CNTLREG2] = reg[L3CNTLREG3] = 0; ctx = 0; inBatch = dead = spawner = false; busyUntil = euFree = tailUntil = 0; tlb.clear(); memset(gpr, 0, sizeof gpr); return;
		}
		if (r == GFX_FLSH_CNTL) gtlb.clear();
		bool masked = r == RING_MI_MODE || r == RING_INSTPM || r == GFX_MODE || r == ARB_MODE || r == GT_MODE || r == CACHE_MODE_0 || r == ROW_CHICKEN3 || r == HALF_SLICE_CHICKEN3;
		if (masked) v = (reg[r] & ~(v >> 16)) | (v & v >> 16);
		if (r == RING_INSTPM && v & SYNC_FLUSH) { if (!idle() && !(reg[RING_MI_MODE] & STOP_RING)) bad("sync flush on a busy ring"); tlb.clear(); v &= ~(SYNC_FLUSH | TLB_INVALIDATE); }
		if (r == PP_DIR_BASE) { if (reg[RING_CTL] & 1) bad("directory loaded with the ring on"); if (ctx && ctx != (BORDER + 1024)) bad("directory loaded while a client's registers are live"); loadDir(v); return; }
		if (r == RING_START && reg[RING_CTL] & 1) bad("ring moved while on");
		reg[r] = v;
	}
	static void log(void *c, const char *f, ...) { if (!((Sim *)c)->verbose) return; va_list a; va_start(a, f); printf("  hgt: "); vprintf(f, a); puts(""); va_end(a); }
	HgtOps ops()
	{
		HgtOps o;
		o.ctx = this;
		o.rd = [](void *c, uint32_t r) { Sim *s = (Sim *)c; const bool deaf = s->wildIn && s->wildAll && s->t >= s->wildFrom && s->t <= s->wildUntil; s->duped |= deaf; return s->wild(r, deaf ? 0 : s->rd(r)); };
		o.wr = [](void *c, uint32_t r, uint32_t v) { Sim *s = (Sim *)c; if (!s->wildIn || !s->wildAll || s->t < s->wildFrom || s->t > s->wildUntil) s->wr(r, v); };
		o.now = [](void *c) { Sim *s = (Sim *)c; s->step(); return s->t += 200; };     // the chip works on, looked at or not
		o.delay = [](void *c, uint32_t us) { Sim *s = (Sim *)c; s->t += us * 1000ull; for (int i = 0; i < 32; i++) s->step(); };
		o.alloc = [](void *c, uint32_t n, HgtMem *m) {
			Sim *s = (Sim *)c;
			m->cpu = aligned_alloc(4096, n * 4096ul); memset(m->cpu, 0, n * 4096ul);
			m->bus = new uint64_t[n]; m->pages = n; m->handle = nullptr;
			for (uint32_t i = 0; i < n; i++) { s->mem[m->bus[i] = s->nextBus] = (uint8_t *)m->cpu + i * 4096ul; s->nextBus += 0x3000; }
			s->allocs++; s->live[m->cpu] = m->bus;
			return true;
		};
		o.free = [](void *c, HgtMem *m) { Sim *s = (Sim *)c; for (uint32_t i = 0; i < m->pages; i++) s->mem.erase(m->bus[i]); s->live.erase(m->cpu); ::free(m->cpu); delete[] m->bus; s->allocs--; };
		o.read = [](void *c, uint64_t bus, void *to) { auto i = ((Sim *)c)->mem.find(bus); if (i == ((Sim *)c)->mem.end()) return false; memcpy(to, i->second, 4096); return true; };
		o.random = [](void *) { static uint64_t x = 88172645463325252ull; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return x; };
		o.log = log;
		return o;
	}
};
