// SPDX-License-Identifier: MIT
// hgt: the 3D engine of Intel's Haswell graphics. See hgt.h.
//
// Rewritten for Anathema from Linux's i915 driver as OpenBSD carries it (openbsd/src f7752989, sys/dev/pci/drm/i915/gt):
// ring start and stop, directory load and context switch (intel_ring_submission.c), page tables (gen6_ppgtt.c, intel_gtt.h),
// flushes and breadcrumbs (gen6_engine_cs.c), stopping an engine (intel_engine_cs.c), reset (intel_reset.c), workarounds
// (intel_workarounds.c, intel_clock_gating.c), forcewake (intel_uncore.c), clock (intel_rps.c). The order of a client change is Anathema's.
// Those files are under MIT:
//
// Copyright (c) 2003-2023 Intel Corporation
// Copyright 2003 Tungsten Graphics, Inc., Cedar Park, Texas (i915_reg.h)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
// documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice (including the next paragraph) shall be included in all copies
// or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
// WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS
// OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#include "hgt.h"
#include "hgt_regs.h"
#include "hgt_eu.h"
#include "hgt_kernels.h"
#include "hgt_parse.h"

#define LOG(h, ...) (h)->ops.log((h)->ops.ctx, __VA_ARGS__)

namespace {

enum : uint32_t {                       // our GGTT range, in pages above the border
	P_RING = HGT_GUARD + 16, P_HWS = P_RING + HGT_RING_PAGES + 16, P_SCRATCH = P_HWS + 1, P_EUBATCH = P_SCRATCH + 8,
	P_CTX = 1024,                       // 32 pages a client
	P_PD = 65536,                       // 512 entries a client: directory entries, not mappings
	P_COPY = 131072,
	RING_BYTES = HGT_RING_PAGES * 4096, JOB_DW = 64 + 2 * HGT_JOB_BATCHES, PART_DW = 8192,
};

// A register of an engine that sleeps or is being reset must not be touched: at best it reads as 0, at worst the read never
// ends and takes the PC along. GDRST and FORCEWAKE_MT, which lead out of that state, go around this check.
bool asleep(Hgt *h, uint32_t r)
{
	if (r >= GT_DOMAIN_END || h->awake) return false;
	if (!h->st.asleep++) LOG(h, "register %x left alone: the engine sleeps", r);
	return true;
}
uint32_t rd(Hgt *h, uint32_t r) { return asleep(h, r) ? 0 : h->ops.rd(h->ops.ctx, r); }
void wr(Hgt *h, uint32_t r, uint32_t v) { if (!asleep(h, r)) h->ops.wr(h->ops.ctx, r, v); }
// What a register says that doesn't change by itself: the same twice in a row. A single odd answer (18 of them in 6 s once ended the engine of a chip that was well) must neither be
// written back nor decide about anybody's work
uint32_t steady(Hgt *h, uint32_t r)
{
	uint32_t v = rd(h, r);
	for (int i = 0; i < 100; i++) { const uint32_t w = rd(h, r); if (w == v) break; v = w; }
	return v;
}
void rmw(Hgt *h, uint32_t r, uint32_t clr, uint32_t set) { wr(h, r, (steady(h, r) & ~clr) | set); }
void ggtt(Hgt *h, uint32_t page, uint32_t e) { wr(h, GSM + page * 4, e); }
// The last entry is always the same: if it isn't there, the chip is silent and hasn't got what was just written either
void ggttFlush(Hgt *h) { if (rd(h, GSM + (HGT_GGTT_END - 1) * 4) != hswPTE(h->scratch.bus[0])) h->unbound = true; wr(h, GFX_FLSH_CNTL, 1); rd(h, GFX_FLSH_CNTL); }  // the chip forgets the entries it has read
uint32_t ppDir(const HgtSpace *s) { return s->pdPage * 4 << 10; }
void barrier() { __asm__ volatile("mfence" ::: "memory"); }

bool until(Hgt *h, uint32_t r, uint32_t mask, uint32_t want, uint32_t us)      // it has to say so twice in a row, see steady()
{
	uint64_t end = h->ops.now(h->ops.ctx) + us * 1000ull;
	for (bool once = false;;) {
		bool late = h->ops.now(h->ops.ctx) > end;           // read once more after the time is up
		if ((rd(h, r) & mask) == want) { if (once) return true; once = true; continue; }
		if (late) return false;
		once = false;
		h->ops.delay(h->ops.ctx, 1);
	}
}

bool alloc(Hgt *h, uint32_t pages, HgtMem *m) { return m->cpu || h->ops.alloc(h->ops.ctx, pages, m); }
void drop(Hgt *h, HgtMem *m) { if (m->cpu && !h->stuck) h->ops.free(h->ops.ctx, m); *m = HgtMem{}; }
void copy(void *d, const void *s, size_t n) { uint64_t *a = (uint64_t *)d; const uint64_t *b = (const uint64_t *)s; for (n /= 8; n--;) *a++ = *b++; }
void bind(Hgt *h, uint32_t page, const HgtMem *m) { for (uint32_t i = 0; i < m->pages; i++) ggtt(h, page + i, hswPTE(m->bus[i])); }

bool forcewake(Hgt *h, bool on)
{
	h->awake = false;
	if (!on) { h->ops.wr(h->ops.ctx, FORCEWAKE_MT, mDis(1)); return true; }
	if (rd(h, FORCEWAKE_ACK) == ~0u) return false;          // nobody there (power state D3, memory decoding off)
	if (!h->up && !until(h, FORCEWAKE_ACK, 1, 0, 50000)) LOG(h, "forcewake: ack stuck on");
	h->ops.wr(h->ops.ctx, FORCEWAKE_MT, mEn(1));
	h->awake = until(h, FORCEWAKE_ACK, 1, 1, 50000) && until(h, THREAD_STATUS, 7, 0, 5000);
	return h->awake;
}

// A reset still runs, or nobody answers: only GDRST may be asked until it is over
bool resetting(Hgt *h) { return (h->ops.rd(h->ops.ctx, GDRST) | h->ops.rd(h->ops.ctx, GDRST)) & GRDOM_RENDER; }

// Resets the render engine. Until forcewake is acknowledged again only GDRST is read. False: it doesn't answer
bool resetEngine(Hgt *h)
{
	bool ok = h->awake;
	h->awake = false;
	for (int i = 0; ok && i < 2; i++) {                     // the second waits for the first to have settled (i915)
		h->ops.wr(h->ops.ctx, GDRST, GRDOM_RENDER);
		uint64_t end = h->ops.now(h->ops.ctx) + 5000000;
		while ((ok = !(h->ops.rd(h->ops.ctx, GDRST) & GRDOM_RENDER)) == false && h->ops.now(h->ops.ctx) < end) h->ops.delay(h->ops.ctx, 1);
	}
	h->ops.delay(h->ops.ctx, 50);
	return ok;
}

// Lost by a reset of the render domain, so written after each one
void workarounds(Hgt *h)
{
	rmw(h, GAC_ECO_BITS, 0, ECOBITS_PPGTT_CACHE64B);
	rmw(h, GAM_ECOCHK, 0, ECOCHK_PPGTT_WB | ECOCHK_ARB_PRIO_SOL);
	wr(h, ARB_MODE, mDis(ARB_MODE_SWIZZLE));                // i915 may have left it on; programs that compute tiled addresses count on off
	rmw(h, SQ_CHICKEN_MBC, 0, SQ_CHICKEN_MBC_SQINTMOB);     // WaCatErrorRejectionIssue
	wr(h, PREDICATE_RESULT_2, 0);                           // GT2: no lower slice
	wr(h, SCRATCH1, SCRATCH1_L3_ATOMICS_DISABLE);           // off until the level 3 cache has a part for data: without one they can take the whole PC down
	wr(h, ROW_CHICKEN3, mEn(ROW3_L3_ATOMICS_DISABLE));
	wr(h, L3SQCREG1, L3SQCREG1_VALUE);
	wr(h, L3CNTLREG2, L3CNTLREG2_VALUE);
	wr(h, L3CNTLREG3, L3CNTLREG3_VALUE);
	// As Mesa's hasvk does on Linux for a split with such a part, which ours has. Without it every atomic goes to memory: t1_15_atomics took 1.9 s instead of 0.1
	// The split and this are written here only, the same for everybody: the parser lets no client load any of these registers. Once refused, they stay off until the driver starts anew
	h->noSplit = h->noSplit || steady(h, L3CNTLREG2) != L3CNTLREG2_VALUE || steady(h, L3CNTLREG3) != L3CNTLREG3_VALUE;
	if (!h->noSplit) { wr(h, SCRATCH1, 0); wr(h, ROW_CHICKEN3, mDis(ROW3_L3_ATOMICS_DISABLE)); }
	else LOG(h, "the level 3 cache keeps another split (%x %x): atomics stay slow", rd(h, L3CNTLREG2), rd(h, L3CNTLREG3));
	rmw(h, FF_THREAD_MODE, FF_VS_REF_CNT_FFME, 0);          // WaVSRefCountFullforceMissDisable
	wr(h, HALF_SLICE_CHICKEN3, mEn(SAMPLE_C_PERFORMANCE));
	wr(h, CACHE_MODE_0, mDis(HIZ_RAW_STALL_OPT_DISABLE));
	wr(h, GFX_MODE, mEn(TLB_INVALIDATE_EXPLICIT | REPLAY_MODE));
	wr(h, GT_MODE, WIZ_HASHING_MASK << 16 | WIZ_HASHING_16x4);
	wr(h, RING_MI_MODE, mEn(ASYNC_FLIP_PERF_DISABLE));
	wr(h, RING_IMR, h->irq ? ~GT_RENDER_USER : ~0u);
}

// The other half of the swizzling, once at bring-up. This bit is ours, the rest of TILECTL is the display's (agreed 2026-12-23): it only
// shows linear surfaces (AnathemaFB refuses a tiled one of the firmware's). A framebuffer that a fence shows as linear would change under
// its owner, so with a fence in use the bit stays
void swizzleOff(Hgt *h)
{
	const uint32_t t = steady(h, TILECTL);
	if (!(t & TILECTL_SWZCTL)) return;
	for (uint32_t i = 0; i < FENCES; i++) if (rd(h, FENCE0 + i * 8) & FENCE_VALID) { LOG(h, "TILECTL (%x) swizzles tiled memory and fence %u is in use: left on", t, i); return; }
	h->swizzled = true;
	wr(h, TILECTL, t & ~TILECTL_SWZCTL);
	LOG(h, "TILECTL %x -> %x: tiled memory isn't swizzled", t, rd(h, TILECTL));
}

// Asks for a clock. Without RP_CONTROL the request is ignored: the engine then stays at the step the firmware left (measured: 200 MHz, with 1250 asked for)
void clock(Hgt *h, uint32_t step)
{
	wr(h, RP_DOWN_TIMEOUT, 50000);
	wr(h, RP_IDLE_HYSTERSIS, 10);
	wr(h, RP_UP_EI, 12500); wr(h, RP_UP_THRESHOLD, 11875);  // only for interrupts that stay off
	wr(h, RP_DOWN_EI, 25000); wr(h, RP_DOWN_THRESHOLD, 21250);
	wr(h, RP_CONTROL, RP_CONTROL_ON);
	wr(h, RPNSWREQ, step << 24);
	wr(h, RP_INTERRUPT_LIMITS, step << 24);
}

bool stopEngine(Hgt *h)
{
	wr(h, RING_MI_MODE, mEn(STOP_RING));
	bool idle = until(h, RING_MI_MODE, MODE_IDLE, MODE_IDLE, 2000);
	wr(h, RING_HEAD, steady(h, RING_TAIL));
	rd(h, RING_HEAD);
	wr(h, RING_CTL, 0);
	rd(h, RING_CTL);
	wr(h, RING_HEAD, 0);
	wr(h, RING_TAIL, 0);
	return until(h, RING_HEAD, HEAD_ADDR, 0, 200) && idle;
}

// The ring is disabled: loads s's directory and starts from an empty ring
bool startEngine(Hgt *h, HgtSpace *s)
{
	wr(h, RENDER_HWS_PGA, (h->border + P_HWS) << 12);
	wr(h, RING_HWSTAM, ~0u);
	rd(h, RENDER_HWS_PGA);
	wr(h, RING_INSTPM, mEn(TLB_INVALIDATE | SYNC_FLUSH));
	if (!until(h, RING_INSTPM, SYNC_FLUSH, 0, 2000)) { LOG(h, "TLB invalidation didn't finish"); return false; }     // entries of the client before: leads to a reset
	wr(h, RING_START, (h->border + P_RING) << 12);
	wr(h, PP_DIR_DCLV, ~0u);                                // all 512 entries
	wr(h, PP_DIR_BASE, ppDir(s));
	rd(h, PP_DIR_BASE);
	wr(h, GFX_MODE, mEn(PPGTT_ENABLE));
	for (int i = 0; i < 1000 && (wr(h, RING_HEAD, 0), rd(h, RING_HEAD)); i++) h->ops.delay(h->ops.ctx, 10);
	wr(h, RING_TAIL, 0);
	h->tail = h->ringDone = 0;
	if (!until(h, RING_HEAD, ~0u, 0, 200) || !until(h, RING_TAIL, ~0u, 0, 200)) return false;
	wr(h, RING_CTL, (RING_BYTES - 4096) | RING_VALID);
	if (!until(h, RING_CTL, RING_VALID, RING_VALID, 5000)) { h->silences++; return false; }       // no client can do that: it wasn't heard
	wr(h, RING_MI_MODE, mDis(STOP_RING));
	rd(h, RING_MI_MODE);
	return true;
}

// ---- writing into the ring

struct Out { uint32_t *p, scratch, hws; };
void put(Out &o, uint32_t v) { *o.p++ = v; }

Out begin(Hgt *h, uint32_t dwords)                          // room was checked: jobs are few and the ring starts anew at a change
{
	uint32_t *base = (uint32_t *)h->ring.cpu;
	if (h->tail + dwords * 4 + 8 > RING_BYTES) {
		while (h->tail < RING_BYTES) { base[h->tail / 4] = 0; h->tail += 4; }
		h->tail = 0;
	}
	return Out{base + h->tail / 4, (h->border + P_SCRATCH) << 12, (h->border + P_HWS) << 12};
}
void end(Hgt *h, Out &o)
{
	uint32_t *base = (uint32_t *)h->ring.cpu;
	if ((o.p - base) & 1) put(o, 0);                        // the tail counts in 8 bytes
	h->tail = (uint32_t)(o.p - base) * 4 % RING_BYTES;
	barrier();
	wr(h, RING_TAIL, h->tail);
}

void pipe(Out &o, uint32_t flags, uint32_t addr, uint32_t v) { put(o, PIPE_CONTROL); put(o, flags); put(o, addr); put(o, v); }
const uint32_t FLUSH = PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH | PC_FLUSH_ENABLE | PC_CS_STALL | PC_QW_WRITE | PC_GLOBAL_GTT;
void flush(Out &o) { pipe(o, FLUSH, o.scratch, 0); }
// keepMedia: a job goes on whose compute state was said before. PC_MEDIA_CLEAR keeps that state out of all register images until the program says it anew: it would be gone after the
// next change of client, and a dispatch without it hangs the engine (HD 4600, 2026-12-23; manual, PIPE_CONTROL bit 16)
void invalidate(Out &o, bool keepMedia = false)
{
	pipe(o, PC_CS_STALL | PC_SCOREBOARD, 0, 0);             // must come before one that invalidates the state cache
	pipe(o, PC_CS_STALL | PC_QW_WRITE | PC_GLOBAL_GTT | PC_TLB_INV | PC_INSN_INV | PC_TEX_INV | PC_VF_INV | PC_CONST_INV | PC_STATE_INV | (keepMedia ? 0 : PC_MEDIA_CLEAR),
	     o.scratch, 0);
}
void srm(Out &o, uint32_t r, uint32_t gg) { put(o, MI(OP_SRM, 1) | MI_GLOBAL_GTT); put(o, r); put(o, gg); }
void crumb(Out &o, uint32_t v)
{
	pipe(o, FLUSH, o.hws + HGT_HWS_CRUMB * 4, v);
	put(o, MI(OP_USER_INTERRUPT, 0));
	put(o, 0);
}
void setContext(Out &o, uint32_t page, uint32_t flags)
{
	static const uint32_t other[3] = {VCS, BCS, VECS};
	put(o, MI(OP_ARB_ON_OFF, 0));                           // WaProgramMiArbOnOffAroundMiSetContext
	put(o, MI(OP_LRI, 5));
	for (uint32_t e : other) { put(o, e + PSMI_CTL); put(o, mEn(SLEEP_MSG_DISABLE)); }
	put(o, 0);
	put(o, MI(OP_SET_CONTEXT, 0));
	put(o, page << 12 | MI_MM_SPACE_GTT | flags);
	put(o, 0);
	put(o, MI(OP_LRI, 5));
	for (uint32_t e : other) { put(o, e + PSMI_CTL); put(o, mDis(SLEEP_MSG_DISABLE)); }
	srm(o, VECS + PSMI_CTL, o.scratch);               // a delay before the next change
	put(o, 0);
	put(o, MI(OP_ARB_ON_OFF, 1));
}

uint32_t hws(Hgt *h, uint32_t dw) { return ((volatile uint32_t *)h->hws.cpu)[dw]; }
bool passed(Hgt *h, uint32_t c) { return (int32_t)(hws(h, HGT_HWS_CRUMB) - c) >= 0; }
bool waitCrumb(Hgt *h, uint32_t c, uint32_t us)
{
	uint64_t t = h->ops.now(h->ops.ctx) + us * 1000ull;
	while (!passed(h, c)) {
		if (h->ops.now(h->ops.ctx) > t) return passed(h, c);
		h->ops.delay(h->ops.ctx, 1);
	}
	return true;
}
// What the chip stores in a dword that was 0. Its breadcrumb goes another way and may be there first
uint32_t stored(Hgt *h, uint32_t dw)
{
	for (int i = 0; i < 1000 && !hws(h, dw); i++) h->ops.delay(h->ops.ctx, 1);
	return hws(h, dw);
}
bool ringEmpty(Hgt *h) { return until(h, RING_MI_MODE, MODE_IDLE, MODE_IDLE, 2000) && until(h, RING_HEAD, HEAD_ADDR, h->tail, 200); }

// Everything after a reset, up to an engine running in the kernel's own space
bool bringUp(Hgt *h)
{
	workarounds(h);
	bind(h, h->border + P_RING, &h->ring);
	bind(h, h->border + P_HWS, &h->hws);
	bind(h, h->border + P_SCRATCH, &h->scratch);
	bind(h, h->border + P_EUBATCH, &h->euBatch);
	ggttFlush(h);
	h->cur = nullptr;
	stopEngine(h);
	if (!startEngine(h, &h->space[0])) { LOG(h, "ring doesn't start: ctl %x head %x tail %x start %x", rd(h, RING_CTL), rd(h, RING_HEAD), rd(h, RING_TAIL), rd(h, RING_START)); return false; }
	Out o = begin(h, JOB_DW);
	invalidate(o);
	setContext(o, h->space[0].ctxGGTT, MI_RESTORE_INHIBIT);
	crumb(o, ++h->crumb);
	end(h, o);
	if (!waitCrumb(h, h->crumb, 100000)) return false;
	h->cur = &h->space[0];
	return true;
}

// Gives the engine up. One more reset, so that it no longer reaches any memory
bool lose(Hgt *h, bool down = false)                    // down: it has been reset and not started since
{
	h->lost = true;
	if (h->awake) { stopEngine(h); down = resetEngine(h); }
	if (!down) h->stuck = true;                             // it may still run: it keeps its memory and its addresses, see hgtStop
	h->cur = nullptr;
	return false;
}

// Everybody's work waits meanwhile and goes on afterwards, but for the client that had the engine. One that doesn't come back at once is asked again for HGT_BACK_MS: whoever gives it up
// here takes WindowServer's device away, and what was a hiccup costs the user the session. While the PC starts, goes to sleep or wakes nobody can wait so long: HGT_BACK_POWER_MS. rested: with the engine stopped again, in nobody's space
bool leave(Hgt *h, bool patient = true);
bool reset(Hgt *h, bool rested = false)
{
	static const uint32_t pauseMs[] = {1, 5, 20, 100, 400, 900, 1000};
	const uint32_t last = sizeof pauseMs / sizeof *pauseMs - 1;
	const uint64_t since = h->ops.now(h->ops.ctx), most = (h->power ? HGT_BACK_POWER_MS : HGT_BACK_MS) * 1000000ull;
	for (uint32_t i = 0;; i++) {
		bool answers = !i || !resetting(h), down = false;
		if (i) h->awake = false;                        // that it's awake may have been one of the odd answers
		if (!i || (answers && forcewake(h, true))) {
			h->st.resets++;
			h->resetNs = h->ops.now(h->ops.ctx);
			stopEngine(h);
			answers = down = resetEngine(h);
			if (answers) ((volatile uint32_t *)h->hws.cpu)[HGT_HWS_CRUMB] = h->crumb;
			if (answers && forcewake(h, true) && !(down = false) && bringUp(h) && (!rested || leave(h, false))) {
				if (i) LOG(h, "reset: the engine is back at try %u, after %llu ms", i + 1, (unsigned long long)((h->ops.now(h->ops.ctx) - since) / 1000000));
				if (rested) h->cur = nullptr;
				return true;
			}
		}
		const uint32_t pause = pauseMs[i < last ? i : last];
		if (h->ops.now(h->ops.ctx) - since + pause * 1000000ull > most) {
			if (!answers) { LOG(h, "reset: no answer for %llu ms", (unsigned long long)((h->ops.now(h->ops.ctx) - since) / 1000000)); h->lost = h->stuck = true; return false; }
			LOG(h, "reset: the engine doesn't come back");
			return lose(h, down);
		}
		h->ops.delay(h->ops.ctx, pause * 1000);
	}
}

// ---- a chip that doesn't answer for a while
// Every register then reads zeros or ones, and what is written is gone. The engine itself goes on with what it has, but the next job handed over never reaches it. That isn't the fault of
// whoever has the engine, on a desktop mostly WindowServer: stopped like a program whose job never ends, it took the session along (HD 4600, 8 s of silence during a drag, 2026-12-27)

bool silent(Hgt *h) { for (int i = 0; i < 2; i++) { const uint32_t c = rd(h, LCPLL_CTL); if (c != ~0u && c & LCPLL_LOCK) return false; } return true; }     // its main clock's register answers whatever the engine does

void rebind(Hgt *h);
void answers(Hgt *h, uint64_t since)                    // again
{
	LOG(h, "the chip answers again after %llu ms", (unsigned long long)((h->ops.now(h->ops.ctx) - since) / 1000000));
	forcewake(h, true);
}

bool tooLong(Hgt *h, uint64_t since)
{
	const uint64_t t = h->ops.now(h->ops.ctx) - since;
	if (t <= (h->power ? HGT_BACK_POWER_MS : HGT_BACK_MS) * 1000000ull) return false;
	LOG(h, "the chip hasn't answered for %llu ms: given up", (unsigned long long)(t / 1000000));
	return h->lost = h->stuck = true;
}

bool hear(Hgt *h)                                       // waits until it answers. False: given up
{
	if (h->lost) return false;
	if (!silent(h)) return true;
	const uint64_t since = h->ops.now(h->ops.ctx);
	h->silences++;
	LOG(h, "the chip doesn't answer");
	do { if (tooLong(h, since)) return false; h->ops.delay(h->ops.ctx, 1000); } while (silent(h));
	answers(h, since);
	return true;
}

void settle(Hgt *h) { if (h->unbound && hear(h)) { LOG(h, "entries of the address table got lost: written again"); rebind(h); } }        // entries that got lost are written again before anything uses them

// Is what was last put on the ring unknown to the chip? No client can write these two registers
bool unknown(Hgt *h) { return (steady(h, RING_TAIL) ^ h->tail) & HEAD_ADDR || steady(h, RING_MI_MODE) & STOP_RING; }
void sendAgain(Hgt *h) { h->silences++; wr(h, RING_MI_MODE, mDis(STOP_RING)); wr(h, RING_TAIL, h->tail); }

bool came(Hgt *h, uint32_t us, bool patient = true)     // the last crumb. patient: also over a silence
{
	for (int i = 0;; i++) {
		if (waitCrumb(h, h->crumb, us)) return true;
		if (!patient || i == 3) return false;
		const uint32_t n = h->silences;
		if (!hear(h) || (n == h->silences && !unknown(h))) return false;
		if (unknown(h)) sendAgain(h);
	}
}

HgtJob &at(Hgt *h, uint32_t i) { return h->job[h->order[i % HGT_JOBS]]; }
HgtPart &partAt(Hgt *h, uint32_t i) { return h->part[i % HGT_RING_JOBS]; }
uint32_t onRing(const Hgt *h) { return h->partPut - h->partDone; }
HgtJob *begun(Hgt *h)                                   // the job of which a part is on the ring and the rest isn't
{
	if (h->issued == h->done) return nullptr;
	HgtJob &j = at(h, h->issued - 1);
	return j.progDone < j.progLen ? &j : nullptr;
}

bool othersWait(Hgt *h)
{
	if (h->toSleep) return true;                            // the whole machine. A client that waits for its own job isn't somebody else
	for (uint32_t i = h->issued; i != h->put; i++) { HgtSpace *s = at(h, i).s; if (s && s != h->cur && !s->dead) return true; }
	const uint64_t t = h->ops.now(h->ops.ctx);              // turned away because others hold what it needs
	for (const HgtSpace &s : h->space) if (s.open && s.wantedAt && &s != h->cur && t - s.wantedAt < 20000000) return true;
	return false;
}

// Has this program had long jobs lately, more than one now and then? Nobody knows of a new one: it goes at once, unless its user's last new one had
bool isLong(const Hgt *h, const HgtProgram *p, uint64_t t)
{
	if (p->ran && p->jobs && p->since < t) t = p->since;    // what is known of it isn't forgotten while it waits for its turn
	return p->ran ? p->longUntil > t + 10 * HGT_LONG_FEW_NS : t < h->strictUntil && (h->strictUser == p->who.uid || h->strictUser == HGT_ANY_USER);
}

// The chip can't be taken from a running job. So that programs with long ones, however many, get no more than half of its time while others
// have short ones to do: after a long job the engine is kept for the short ones for as long as it took, but only while they have some
void ranFor(Hgt *h, HgtSpace *s, uint64_t t, uint64_t took)
{
	if (!s || !s->prog) return;
	HgtProgram *p = s->prog;
	const bool first = !p->ran;
	p->used += took;
	p->user->used += took;
	p->endedAt = p->since = p->user->endedAt = t;
	p->ran = true;
	s->jobNs = took > s->jobNs ? took : (s->jobNs * 3 + took) / 4;
	h->keepBusy += took;
	if (!isLong(h, p, t)) h->keepShort += took;
	if (took <= HGT_PICTURE_NS) return;
	p->longUntil = (p->longUntil > t ? p->longUntil : t) + 10 * took;
	if (p->longUntil > t + HGT_LONG_FOR_NS) p->longUntil = t + HGT_LONG_FOR_NS;
	p->longNs = took > p->longNs ? took : (p->longNs * 3 + took) / 4;
	h->keepFrom = t; h->keepBusy = h->keepShort = 0;
	h->shortUntil = (h->shortUntil > t ? h->shortUntil : t) + took;
	if (h->shortUntil > t + HGT_KEEP_NS) h->shortUntil = t + HGT_KEEP_NS;
	if (first) { h->strictUser = t < h->strictUntil && h->strictUser != p->who.uid ? HGT_ANY_USER : p->who.uid; h->strictUntil = h->shortUntil < t + HGT_HOLD_NS ? h->shortUntil : t + HGT_HOLD_NS; }
}
// Kept for programs with short jobs: while they use it. What it stands idle meanwhile is counted, so tiny jobs now and then don't keep it
struct Kept { bool any, desk; const HgtUser *one; uint64_t least; };       // desk: WindowServer is one of them; one: the user of all of them, nullptr: of several; least: what the one of them used who had the least
Kept keptForShort(Hgt *h, uint64_t t)
{
	Kept k = {};
	if (t >= h->shortUntil) return k;
	const int64_t idle = (int64_t)(t - h->keepFrom - h->keepBusy - (h->done != h->issued ? t - h->startNs : 0));
	if (idle > (int64_t)(HGT_IDLE_NS + HGT_IDLE_PER_USE * h->keepShort)) return k;
	for (const HgtProgram &p : h->program) if (p.refs && !isLong(h, &p, t) && (p.jobs || (p.ran && t - p.endedAt < HGT_NEXT_NS))) {
		k.one = !k.any || k.one == p.user ? p.user : nullptr;
		if (!k.any || p.user->used < k.least) k.least = p.user->used;
		k.desk = k.desk || p.who.uid == HGT_DESKTOP;
		k.any = true;
	}
	return k;
}
// Is this program held back for them? For long only if they are of another user who has had less; counted from its own last job, not from anybody's
bool held(const Hgt *h, const Kept &k, const HgtProgram *p, uint64_t t)
{
	if (!k.any || p->who.uid == HGT_DESKTOP || !isLong(h, p, t)) return false;
	if (!p->ran) return true;                               // strictUntil is the limit
	const uint64_t own = HGT_KEEP_PER_JOB * p->longNs;
	// Another user's: counted from the last long job, whoever's it was, or several programs with long jobs would take turns while each one's own time runs
	if (k.desk || (k.one != p->user && k.least < p->user->used)) return t < (p->endedAt > h->keepFrom ? p->endedAt : h->keepFrom) + own;
	return t < p->endedAt + (own < HGT_HOLD_NS ? own : HGT_HOLD_NS);
}
bool before(const HgtProgram *a, const HgtProgram *b) { return a->user != b->user ? a->user->used < b->user->used : a->used < b->used; }

// A client's slice: sliceUs, but less as soon as WindowServer waits, which may send a picture's jobs one after the other, each when the last is done: every one of them would wait for a whole slice
uint64_t sliceOf(Hgt *h)
{
	const uint64_t slice = h->sliceUs * 1000ull;
	if (slice <= HGT_DESK_SLICE_NS || (h->cur && h->cur->owner.uid == HGT_DESKTOP)) return slice;
	for (uint32_t i = h->issued; i != h->put; i++) if (const HgtSpace *s = at(h, i).s) if (s->owner.uid == HGT_DESKTOP && !s->hold && !s->dead) return HGT_DESK_SLICE_NS;
	return slice;
}

// The job of which the next part goes on the ring, nullptr: nothing now. One that waited is then the first of those that wait. A client keeps the engine for sliceUs, because a change costs more than
// most jobs; then it is the turn of the one that has had the least time, not of the one that asked first: that could have asked 64 times.
// What is on the ring can't be taken back, so while others wait only as much goes there as fits into the slice, and also else not
// much more than two jobs or two slices: somebody may come. The same for the parts of a job
HgtJob *choose(Hgt *h)
{
	const uint32_t n = onRing(h);
	const bool empty = !n;
	HgtJob *more = begun(h);                                // comes before all other jobs of its client
	if (more && more->bound) return n < HGT_RING_JOBS && !more->s->leaving ? more : nullptr;
	while (empty && h->issued != h->put && !at(h, h->issued).s) h->issued++, h->done++;       // dropped
	const uint64_t t = h->ops.now(h->ops.ctx), slice = sliceOf(h), spent = t - h->sliceNs;
	const Kept kept = keptForShort(h, t);
	uint32_t best = h->put, mine = h->put;
	bool others = false;
	for (uint32_t i = h->issued; i != h->put; i++) {
		HgtSpace *s = at(h, i).s;
		if (!s || (!s->dead && held(h, kept, s->prog, t))) continue;
		if (s == h->cur) { if (mine == h->put) mine = i; } else others = true;
		if (!s->hold && (best == h->put || before(s->prog, at(h, best).s->prog))) best = i;
	}
	if (h->cur && h->cur->hold) mine = h->put;
	if (n >= HGT_RING_JOBS) return nullptr;                 // some may be long, whatever those before were
	const bool full = !empty && ((others ? spent + (n + 1) * h->cur->jobNs > slice : n * h->cur->jobNs > 2 * slice + (t - h->startNs)) || h->cur->jobNs > HGT_LONG_NS || !h->cur->prog->ran);
	if (more) return full || h->everyCut || h->onePiece || more->s->hold || more->s->dead || more->s->leaving || held(h, kept, more->s->prog, t) ? nullptr : more;
	if (mine != h->put && (!others || spent <= slice)) best = mine;
	if (best == h->put || (!empty && (best != mine || full))) return nullptr;
	if (best != h->issued) h->st.kept++;
	uint8_t j = h->order[best % HGT_JOBS];
	for (uint32_t i = best; i != h->issued; i--) h->order[i % HGT_JOBS] = h->order[(i - 1) % HGT_JOBS];
	h->order[h->issued % HGT_JOBS] = j;
	{ HgtProgram *p = at(h, h->issued).s->prog; h->usedFloor = p->user->used; if (p->user->floor < p->used) p->user->floor = p->used; }       // never down: from there newcomers start, and one that waited long would let them all pass the others
	return &at(h, h->issued);
}

// Where the time of a change goes
void part(Hgt *h, int i) { uint64_t t = h->ops.now(h->ops.ctx); h->st.partNs[i] += t - h->partAt; h->partAt = t; }

// Leaves the current client: its registers go into its image while its own directory is loaded (a register image can hold
// the directory's address: saved later it would hold the next client's), then the engine stops with the ring disabled.
bool leave(Hgt *h, bool patient)
{
	Out o = begin(h, JOB_DW);
	flush(o);
	setContext(o, h->space[0].ctxGGTT, MI_RESTORE_INHIBIT);
	flush(o);
	invalidate(o);
	crumb(o, ++h->crumb);
	end(h, o);
	bool ended = came(h, 50000, patient) && (ringEmpty(h) || (patient && hear(h) && ringEmpty(h)));
	part(h, 0);
	if (!stopEngine(h)) {                                   // not even told to: nobody heard it
		const bool told = steady(h, RING_MI_MODE) & STOP_RING && !(steady(h, RING_CTL) & RING_VALID);
		if (!told) h->silences++;
		if (told || !patient || !hear(h) || !stopEngine(h)) ended = false;
	}
	// A shader may have asked for a thread that hasn't started: then no thread is there for the clearing to miss, and it would start in the next client's time. One bit tells: on the HD 4600
	// it said "busy" in all of 1.28 million readings between and during the links of a relay, half of them with no thread at all, and "at rest" in all of a resting engine (relaybits, 2026-12-23)
	if (!(rd(h, RING_INSTDONE) & INSTDONE_SPAWNER)) {
		h->st.spawnWaits++;
		if (!until(h, RING_INSTDONE, INSTDONE_SPAWNER, INSTDONE_SPAWNER, 2000)) { h->st.spawns++; LOG(h, "client %u: a thread it asked for hasn't started yet (instdone %x)", h->cur ? h->cur->idx : 0, rd(h, RING_INSTDONE)); ended = false; }
	}
	part(h, 1);
	return ended;
}

// Clears registers and shared local memory of the execution units and the URB, in the kernel's own space: no client can reach the
// job. Its commands lie in the GGTT, where no thread can write; what its threads read and write lies at another place each time, and so do
// the marks' value and table. Before: the ring is disabled and nobody's registers are live. After: the same.
// tries: 1 the first time. A hardware thread that isn't reached has something of the client on it that didn't end with its job (never seen
// on a real chip in 4 million clearings): the caller resets the engine, which ends it
bool clearEU(Hgt *h, uint32_t tries)
{
	uint64_t t = h->ops.now(h->ops.ctx);
	uint32_t seen = 0;
	for (uint32_t i = 0; i < tries && seen != EU_ALL; i++) {
		const uint64_t r = h->ops.random(h->ops.ctx);
		do h->mark = (uint32_t)h->ops.random(h->ops.ctx); while (!h->mark);
		if (h->euVa) hgtUnmap(h, &h->space[0], h->euVa, EU_PAGES);
		h->euVa = (uint32_t)(((r & 0x3ff) % 511 + 1) << 22 | ((r >> 10 & 0x3ff) % (1024 - EU_PAGES + 1)) << 12);       // within one page table, which moves along
		HgtSpace *k = &h->space[0];
		HgtMem &pt = k->pt[h->euPde];
		if ((h->euVa >> 22) != h->euPde) {
			ggtt(h, k->pdPage + h->euPde, hswPDE(k->scratchPT.bus[0]));
			k->pt[h->euVa >> 22] = pt; pt = HgtMem{};
			h->euPde = h->euVa >> 22;
			ggtt(h, k->pdPage + h->euPde, hswPDE(k->pt[h->euPde].bus[0]));
			ggttFlush(h);
			settle(h);
		}
		hgtMap(h, k, h->euVa, h->eu.bus, EU_PAGES);
		__builtin_memset(h->eu.cpu, 0, EU_PAGES * 4096);
		const uint32_t bytes = hgtClearJob((uint32_t *)h->euBatch.cpu, (uint32_t *)h->eu.cpu, h->euVa, h->mark, h->looks << i * 2, h->rest, (uint32_t)(r >> 20));
		if (bytes > 4096) return false;
		barrier();
		if (!startEngine(h, &h->space[0])) return false;
		part(h, 2);
		Out o = begin(h, JOB_DW);
		invalidate(o);
		put(o, MI(OP_LRI, 3));                              // the client may have changed these two
		put(o, CACHE_MODE_0); put(o, 0xffff0000);
		put(o, CACHE_MODE_1); put(o, 0xffff0000 | PIXEL_SUBSPAN_COLLECT_OPT_DISABLE);
		put(o, MI(OP_BATCH_START, 0) | MI_BATCH_NON_SECURE); put(o, (h->border + P_EUBATCH) << 12);
		flush(o);
		invalidate(o);
		crumb(o, ++h->crumb);
		end(h, o);
		bool ended = came(h, 100000) && ringEmpty(h);
		part(h, 3);
		if (!ended || !stopEngine(h)) {
			seen = hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark);
			LOG(h, "clearing the execution units: no end, %u threads and %u half slices seen (acthd %x ipehr %x instdone %x)", seen & 0xffff, seen >> 16, rd(h, RING_ACTHD), rd(h, RING_IPEHR), rd(h, RING_INSTDONE));
			return false;
		}
		part(h, 4);
		seen = hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark);
		if (seen != EU_ALL) h->st.reclears++;
	}
	if (seen != EU_ALL) { LOG(h, "clearing the execution units: reached %u of %u threads and %u of 2 half slices", seen & 0xffff, EU_THREADS, seen >> 16); return false; }
	h->residue = nullptr;
	h->st.clears++;
	h->st.clearNs += h->ops.now(h->ops.ctx) - t;
	return true;
}

// A change of client is paid by whoever it is made for: a tiny job costs the others far more than it runs, and whoever sends many from many connections would always have had the least
void charge(HgtProgram *p, uint64_t ns) { if (p) { p->used += ns; p->user->used += ns; } }

void blame(Hgt *h, HgtUser *u, uint64_t ns);
void wrongDir(Hgt *h, const HgtSpace *s)                    // every time: what there is to know about it
{
	const uint64_t t = h->ops.now(h->ops.ctx);
	auto ago = [t](uint64_t at) { return at ? (long long)((t - at) / 1000) : -1ll; };
	LOG(h, "  the register now %x, dclv %x, crumb %s; us since the last change %lld, reset %lld, wake %lld (-1: none); change %llu, wrong before %llu; client's first try %s", rd(h, PP_DIR_BASE), rd(h, PP_DIR_DCLV),
	    passed(h, h->crumb) ? "there" : "missing", ago(h->sliceNs), ago(h->resetNs), ago(h->wakeNs), (unsigned long long)h->st.switches, (unsigned long long)h->st.badDir, h->twice == s ? "no" : "yes");
}
bool enter(Hgt *h, HgtSpace *s)
{
	uint64_t t = h->ops.now(h->ops.ctx);
	HgtProgram *pays = s->idx || !h->cur ? s->prog : h->cur->prog;       // to the kernel's own space: for the one who had it, which wants to unmap something
	settle(h);                                              // else its image and tables would be looked for in memory that may be somebody else's by now
	if (h->lost) return false;
	h->partAt = t;
	h->waitNs = 0;                                          // others have waited for the one who had it until now
	const uint32_t n = h->silences;
	auto quiet = [h, n] { return n != h->silences || silent(h); };        // then nobody is to blame
	if (h->cur && !leave(h)) {
		if (h->lost) return false;
		LOG(h, "client %u: the engine didn't come to rest (head %x tail %x ipehr %x)", h->cur->idx, rd(h, RING_HEAD), h->tail, rd(h, RING_IPEHR));
		if (h->cur->idx && !quiet()) { h->cur->dead = true; h->cur->hangs++; blame(h, h->cur->prog ? h->cur->prog->user : nullptr, h->ops.now(h->ops.ctx) - t); }
		if (!reset(h, true)) return false;
	}
	h->cur = nullptr;
	if (s->idx && h->residue && h->residue != s && !h->keepResidue && !clearEU(h, 1)) {  // once more after a reset, then nobody gets the engine
		if (h->lost) return false;
		if (h->residue != HGT_NOBODY && !quiet()) { LOG(h, "client %u (program %u) left something running", h->residue->idx, h->residue->owner.pid); h->residue->dead = true; h->residue->hangs++; blame(h, h->residue->prog ? h->residue->prog->user : nullptr, h->ops.now(h->ops.ctx) - t); }
		if (!reset(h, true)) return false;
		for (uint32_t m = h->silences, i = 0; !clearEU(h, 4); m = h->silences) {
			if (h->lost) return false;
			if ((m == h->silences && !silent(h)) || i++ == 3) return lose(h);
			if (!reset(h, true)) return false;
		}
		h->cur = nullptr;
	}
	if (s->idx) h->residue = s;
	s->stale = false;
	for (int i = 0; !startEngine(h, s); i++) {
		LOG(h, "client %u: ring doesn't start", s->idx);
		if (i == 3) return lose(h);
		if (!reset(h, true)) return false;
	}
	part(h, 5);
	((volatile uint32_t *)h->hws.cpu)[HGT_HWS_DIR] = 0;     // the client may have had it before: an old value must not pass for the new one
	barrier();
	Out o = begin(h, JOB_DW);
	flush(o);
	invalidate(o);
	setContext(o, s->ctxGGTT, MI_SAVE_EXT | MI_RESTORE_EXT);
	invalidate(o, true);                                    // its registers are back: a new job of it clears that itself
	srm(o, PP_DIR_BASE, o.hws + HGT_HWS_DIR * 4);
	crumb(o, ++h->crumb);
	end(h, o);
	h->cur = s;
	// Nothing of the client runs before the chip has said that it uses the client's own directory
	if (!came(h, 50000) || stored(h, HGT_HWS_DIR) != ppDir(s)) {
		if (h->lost) return false;
		// The ring itself has read it, after the restore of the client's registers, on an engine that was stopped when the directory was written
		LOG(h, "client %u: directory %x instead of %x, head %x tail %x ipehr %x", s->idx, hws(h, HGT_HWS_DIR), ppDir(s), rd(h, RING_HEAD), h->tail, rd(h, RING_IPEHR));
		wrongDir(h, s);
		h->st.badDir++;
		const bool nobody = quiet();
		if (h->twice == s && !nobody) s->dead = true;       // its image is as it was, and it has done nothing wrong: once more, from a reset
		if (!nobody) h->twice = s;
		if (reset(h) && !s->idx && !nobody) lose(h);
		return false;
	}
	h->twice = nullptr;
	part(h, 6);
	h->st.switches++;
	h->sliceNs = h->ops.now(h->ops.ctx);
	t = h->sliceNs - t;
	h->st.switchNs += t;
	charge(pays, t);
	if (t > h->st.switchNsMax) h->st.switchNsMax = t;
	return true;
}

// The next part of a job goes on the ring: up to the last mark that its client's `pieces` and the ring allow, or to its end
void issue(Hgt *h, HgtJob &j)
{
	const bool tests = h->everyCut || h->onePiece;
	const uint32_t most = tests ? 1 : j.s->pieces;
	auto prog = [&](uint32_t i) { i += j.progAt; return ((uint32_t *)h->chunk[i / HP_CHUNK].cpu)[i % HP_CHUNK]; };
	auto length = [](uint32_t c) { return c >> 23 == OP_BATCH_START ? 2 : (c & 0xff) + 2; };
	uint32_t to = j.progDone, marks = 0, marked = 0, kind = 0;
	for (uint32_t n; to < j.progLen && marks < most; to += n) {       // whole commands
		if (prog(to) == HP_MARK || prog(to) == HP_MARK_WALK) { n = 1; marks++; kind = prog(to); marked = to + 1; continue; }
		n = length(prog(to));
		if (to + n - j.progDone > PART_DW) break;
	}
	const bool last = to == j.progLen;
	if (!last && marks) to = marked;
	j.bound = !last && !marks;
	// Between two parts of dispatches the ring doesn't wait: else the units stand empty until the last group of the one part has ended, 7 % of the time with groups of 3 ms (measured). It only says that
	// all groups have been started. Before the job stops for others, `shut` waits for them
	const bool goesOn = j.open;
	j.open = !last && kind == HP_MARK_WALK && marks && !tests;
	Out o = begin(h, JOB_DW + to - j.progDone);
	if (!goesOn) invalidate(o, j.progDone);
	HgtPart &p = partAt(h, h->partPut);
	p.j = &j; p.crumb = ++h->crumb; p.last = last; p.pieces = j.progLen ? marks + last : 0;
	p.dirs = HGT_HWS_JOBS + p.crumb % (2 * HGT_RING_JOBS) * 2;
	((volatile uint32_t *)h->hws.cpu)[p.dirs] = ((volatile uint32_t *)h->hws.cpu)[p.dirs + 1] = 0;
	srm(o, PP_DIR_BASE, o.hws + p.dirs * 4);
	while (j.progDone < to) {
		if (prog(j.progDone) == HP_MARK || prog(j.progDone) == HP_MARK_WALK) { j.progDone++; continue; }
		for (uint32_t n = length(prog(j.progDone)); n--; j.progDone++) put(o, prog(j.progDone));       // whole commands: an operand may look like a mark
	}
	for (uint32_t i = 0; h->unchecked && i < j.n; i++) { put(o, MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT | MI_BATCH_NON_SECURE); put(o, j.b[i].va); }
	if (!j.open) flush(o);                                  // all of its threads have ended before the register is read again. An open one is looked at once more in `shut`
	srm(o, PP_DIR_BASE, o.hws + (p.dirs + 1) * 4);
	if (!j.open) crumb(o, p.crumb);
	else { put(o, MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT); put(o, 0); put(o, o.hws + HGT_HWS_CRUMB * 4); put(o, p.crumb); put(o, MI(OP_USER_INTERRUPT, 0)); put(o, 0); }
	end(h, o);
	p.ringEnd = h->tail;
	h->partPut++;
	h->st.parts++;
	h->issueNs = h->ops.now(h->ops.ctx);
}

// The end of a job's part that didn't wait for its groups: waits, looks at the directory again, and then others may come
void shut(Hgt *h, HgtJob &j)
{
	Out o = begin(h, JOB_DW);
	HgtPart &p = partAt(h, h->partPut);
	p.j = &j; p.crumb = ++h->crumb; p.last = false; p.pieces = 0;
	p.dirs = HGT_HWS_JOBS + p.crumb % (2 * HGT_RING_JOBS) * 2;
	((volatile uint32_t *)h->hws.cpu)[p.dirs] = ((volatile uint32_t *)h->hws.cpu)[p.dirs + 1] = 0;
	srm(o, PP_DIR_BASE, o.hws + p.dirs * 4);
	flush(o);
	srm(o, PP_DIR_BASE, o.hws + (p.dirs + 1) * 4);
	crumb(o, p.crumb);
	end(h, o);
	p.ringEnd = h->tail;
	h->partPut++;
	h->issueNs = h->ops.now(h->ops.ctx);
	j.open = false;
}

// Is there room on the ring for it, with what is lost when it doesn't fit before the end?
bool room(Hgt *h, const HgtJob &j)
{
	uint32_t part = j.progLen - j.progDone, want = (JOB_DW + (part < PART_DW ? part : PART_DW)) * 4 + 16, left = RING_BYTES - h->tail;
	if (!onRing(h)) h->ringDone = h->tail;
	return (want > left ? want + left : want) < RING_BYTES - ((h->tail - h->ringDone) & (RING_BYTES - 1));
}

bool fetch(void *c, uint32_t va, uint32_t *to)              // through the kernel's own copy of the client's page tables
{
	struct Both { Hgt *h; HgtSpace *s; } *b = (Both *)c;
	const HgtMem &pt = b->s->pt[va >> 22];
	uint32_t e = pt.cpu ? ((volatile uint32_t *)pt.cpu)[va >> 12 & 1023] : 0;
	uint64_t bus = (e & 0xfffff000u) | (uint64_t)(e & 0x7f0) << 28;
	return e && bus != b->s->scratch.bus[0] && b->h->ops.read(b->h->ops.ctx, bus, to);
}
uint32_t *chunk(void *c, uint32_t n) { Hgt *h = *(Hgt **)c; return n < HGT_COPY_PAGES / 256 ? (uint32_t *)h->chunk[n].cpu : nullptr; }    // hgtCheckBegin took those it needs

void copyBack(Hgt *h, HgtProgram *p, uint32_t at, uint32_t pages) { for (uint32_t i = 0; i < pages; i++) h->copyUsed[at + i] = 0; p->copy -= pages; }
void finish(Hgt *h, HgtJob &j)
{
	if (!j.s) return;
	copyBack(h, j.s->prog, j.copyPage, j.copyPages);
	j.copyPages = 0;
	j.s->prog->jobs--;
	j.s->prog->user->jobs--;
	if (j.seq > j.s->completed) j.s->completed = j.seq;
	j.s = nullptr;
}

// The account of a user (hgt.h, HGT_LOST_*)
uint64_t lost(Hgt *h, HgtUser *u, uint64_t t)
{
	const uint64_t n = (t - u->lostAt) / HGT_LOST_WEARS;
	u->lost = n < u->lost ? u->lost - n : 0;
	u->lostAt = u->lost ? u->lostAt + n * HGT_LOST_WEARS : t;
	return u->lost;
}
void blame(Hgt *h, HgtUser *u, uint64_t ns)
{
	if (!u || u->uid == HGT_DESKTOP) return;
	const uint64_t was = lost(h, u, h->ops.now(h->ops.ctx));
	u->lost = was + ns < HGT_LOST_MOST ? was + ns : HGT_LOST_MOST;
	if (was <= HGT_LOST_FREE && u->lost > HGT_LOST_FREE) LOG(h, "user %u: others lost %llu ms to its programs' jobs: until some of it has worn off they are stopped sooner while others wait", u->uid, (unsigned long long)(u->lost / 1000000));
}
// The longest that a job of this program is expected to take
uint64_t expected(const Hgt *h, const HgtProgram *p, uint64_t t) { return p->ran && isLong(h, p, t) && 2 * p->longNs > HGT_USUAL_NS ? 2 * p->longNs : HGT_USUAL_NS; }
// How long the job that runs may take while others wait
uint64_t limit(Hgt *h, uint64_t t)
{
	const uint64_t most = h->jobMs * 1000000ull;
	if (!h->cur || !h->cur->prog) return most;
	if (lost(h, h->cur->prog->user, t) <= HGT_LOST_FREE) return most;
	const uint64_t e = expected(h, h->cur->prog, t);
	return e < most ? e : most;
}

// Nothing more of s runs, its results can't be trusted. Nobody else was on the ring
void putOut(Hgt *h, HgtSpace *s)
{
	s->dead = true;
	for (uint32_t i = h->done; i != h->put; i++) if (at(h, i).s == s) finish(h, at(h, i));
	h->done = h->issued;
	h->partDone = h->partPut;
	h->silentNs = 0; h->again = 0;
	reset(h);
}

void hang(Hgt *h, const char *why)
{
	HgtSpace *s = h->cur;
	const uint64_t t = h->ops.now(h->ops.ctx), waited = h->waitNs ? t - h->waitNs : 0;
	if (h->st.hangs++ < 200 || !(h->st.hangs & 63)) {
		LOG(h, "client %u (program %u of user %u) stopped after %llu ms, others waited %llu: %s", s->idx, s->owner.pid, s->owner.uid, (unsigned long long)((t - h->startNs) / 1000000), (unsigned long long)(waited / 1000000), why);
		LOG(h, "  acthd %x head %x tail %x ipehr %x bbaddr %x instdone %x fault %x", rd(h, RING_ACTHD), rd(h, RING_HEAD), rd(h, RING_TAIL), rd(h, RING_IPEHR), rd(h, RING_BBADDR), rd(h, RING_INSTDONE), rd(h, RING_FAULT));
	}
	ranFor(h, s, t, t - h->startNs);
	s->hangs++;
	if (s->prog) blame(h, s->prog->user, waited);
	if (waited && s->prog && s->owner.uid != HGT_DESKTOP) { // whoever starts it anew at once waits until those with short jobs have had half a second
		if (h->shortUntil < t + HGT_HOLD_NS) h->shortUntil = t + HGT_HOLD_NS;
		h->strictUser = s->owner.uid; h->strictUntil = t + HGT_HOLD_NS;
	}
	putOut(h, s);
}

// Did the chip use the client's directory before the job and after it? If not, what the job wrote may be in another client's memory. That can't be undone: the job has failed, its
// client is out, and so is the one whose directory it was, whose memory nobody can trust any more. False: that was so
bool ranAtHome(Hgt *h, const HgtPart &j)
{
	const uint32_t want = ppDir(h->cur), before = stored(h, j.dirs), after = stored(h, j.dirs + 1);
	if (before == want && after == want) return true;
	// Read while it changes: the right address, but bit 0 set, and the register right when asked a moment later. 970 times in 19 million readings around jobs, no wrong word or sum (2026-12-23, README).
	// The address names the space: such a job was at home
	if (!(((before ^ want) | (after ^ want)) & 0xffff0000) && until(h, PP_DIR_BASE, ~0u, want, 100)) {
		if (h->st.oddDir++ < 50) LOG(h, "client %u: directory read as %x before its job and %x after it, %x is right, and what the register says now", h->cur->idx, before, after, want);
		return true;
	}
	h->st.badDir++; h->st.wrongRuns++;
	LOG(h, "client %u RAN with directory %x, afterwards %x, not %x: its job has failed", h->cur->idx, before, after, want);
	wrongDir(h, h->cur);
	for (uint32_t i = h->partDone; i != h->partPut; i++) for (uint32_t k = 0; k < 2; k++) {       // also those behind it on the ring
		const uint32_t dir = hws(h, partAt(h, i).dirs + k) & ~(512 * 4096u - 1);
		for (HgtSpace &x : h->space) if (x.open && x.idx && &x != h->cur && ppDir(&x) == dir) { if (!x.dead) LOG(h, "  that is client %u's (program %u): it is out, too", x.idx, x.owner.pid); x.dead = true; }
	}
	putOut(h, h->cur);
	return false;
}

void dropSpace(Hgt *h, HgtSpace *s)
{
	if (s->prog && !--s->prog->refs) {                      // what it used counts for whoever comes after it, or one new program after the other would always have had the least
		s->prog->user->floor += s->prog->used - s->prog->given;
		s->prog->user->refs--;
		*s->prog = HgtProgram{};
	}
	for (uint32_t i = 0; i < 512; i++) drop(h, &s->pt[i]);
	drop(h, &s->scratchPT);
	drop(h, &s->scratch);
	drop(h, &s->ctx);
	__builtin_memset((void *)s, 0, sizeof *s);              // 16 KB: a temporary would be the whole of a kernel stack
}

void bindSpace(Hgt *h, HgtSpace *s)                         // its register image and directory
{
	bind(h, s->ctxGGTT, &s->ctx);
	for (uint32_t k = 0; k < 512; k++) ggtt(h, s->pdPage + k, hswPDE(s->pt[k].cpu ? s->pt[k].bus[0] : s->scratchPT.bus[0]));
}

void rebind(Hgt *h)                                         // all that changes while the driver runs
{
	for (uint32_t i = 0; i < HGT_COPY_PAGES / 256; i++) if (h->chunk[i].cpu) bind(h, h->border + P_COPY + i * 256, &h->chunk[i]);
	const uint32_t none = hswPTE(h->scratch.bus[0]);
	for (uint32_t i = 0; i < HGT_SPACES; i++) {
		HgtSpace &s = h->space[i];
		if (s.ctx.cpu && s.scratchPT.cpu) { bindSpace(h, &s); continue; }       // also one that is just being opened
		for (uint32_t k = 0; k < 512; k++) ggtt(h, h->border + P_PD + i * 512 + k, none);
		for (uint32_t k = 0; k < HGT_CTX_PAGES; k++) ggtt(h, h->border + P_CTX + i * 32 + k, none);
	}
	h->unbound = false;
	ggttFlush(h);
}

// The engine stopped and reset, without an address of ours and at its lowest clock
void off(Hgt *h)
{
	stopEngine(h);
	if (!resetEngine(h)) { h->stuck = h->lost = true; return; }     // it forgets every address it had
	if (!forcewake(h, true)) return;
	wr(h, RENDER_HWS_PGA, 0);
	if (uint32_t c = steady(h, RP_STATE_CAP) >> 16 & 0xff) wr(h, RPNSWREQ, c << 24);
	wr(h, RP_CONTROL, 0);
}

int newSpace(Hgt *h, uint32_t i)
{
	HgtSpace *s = &h->space[i];
	s->idx = i;
	s->pdPage = h->border + P_PD + i * 512;
	s->ctxGGTT = h->border + P_CTX + i * 32;
	if (!alloc(h, HGT_CTX_PAGES, &s->ctx) || !alloc(h, 1, &s->scratch) || !alloc(h, 1, &s->scratchPT)) { dropSpace(h, s); return HGT_ENOMEM; }
	if (i && h->golden.cpu) {                               // the image carries its owner's directory along: this client's instead
		copy(s->ctx.cpu, h->golden.cpu, HGT_CTX_PAGES * 4096);
		uint32_t *d = (uint32_t *)s->ctx.cpu;
		for (uint32_t k = 0; k < h->goldenDirs; k++) d[h->goldenDir[k]] = ppDir(s);
	}
	for (uint32_t k = 0; k < 1024; k++) ((uint32_t *)s->scratchPT.cpu)[k] = hswPTE(s->scratch.bus[0]);
	barrier();
	bindSpace(h, s);
	ggttFlush(h);
	s->open = true;
	s->jobNs = h->sliceUs * 250;                            // a guess until its first job is done
	s->pieces = 1;
	return HGT_OK;
}

} // namespace

bool hgtProbe(uint16_t d) { return d == 0x0412 || d == 0x0416 || d == 0x041a || d == 0x0a16 || d == 0x0d12; }  // GT2 only

int hgtStart(Hgt *h, const HgtOps *ops, uint64_t aperture)
{
	h->ops = *ops;
	h->border = (uint32_t)(aperture >> 12);
	if (aperture & 0x1fffff || h->border < 512 || h->border > HGT_GGTT_END - P_COPY - HGT_COPY_PAGES - 512) return HGT_EINVAL;
	h->power = true;
	h->jobMs = HGT_JOB_MS; h->jobAloneMs = HGT_JOB_ALONE_MS; h->leaveMs = HGT_LEAVE_MS;
	h->looks = 500;
	h->rest = 8;
	h->sliceUs = 2000;
	for (uint32_t i = 0; i < HGT_JOBS; i++) h->order[i] = (uint8_t)i;
	if (!alloc(h, HGT_RING_PAGES, &h->ring) || !alloc(h, 1, &h->hws) || !alloc(h, 1, &h->scratch) || !alloc(h, HGT_CTX_PAGES, &h->golden) || !alloc(h, EU_PAGES, &h->eu) || !alloc(h, 1, &h->euBatch)) { hgtStop(h); return HGT_ENOMEM; }
	uint32_t clk = rd(h, LCPLL_CTL);
	if (clk == ~0u || clk & LCPLL_OFF || !(clk & LCPLL_LOCK)) { LOG(h, "the chip's main clock is off (%x): nothing touched", clk); hgtStop(h); return HGT_ELOST; }
	if (!forcewake(h, true)) { LOG(h, "forcewake: no answer (ack %x threads %x)", rd(h, FORCEWAKE_ACK), rd(h, THREAD_STATUS)); hgtStop(h); return HGT_ELOST; }
	h->up = true;
	for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, hswPTE(h->scratch.bus[0]));     // an empty entry is a fault behind VT-d
	swizzleOff(h);
	int e = newSpace(h, 0);
	h->euPde = 1;
	if (!e) e = hgtMap(h, &h->space[0], 1 << 22, h->eu.bus, EU_PAGES);
	h->euVa = 1 << 22;
	h->residue = HGT_NOBODY;                                // whoever used the chip before us
	if (e) { hgtStop(h); return e; }
	if (!reset(h)) { hgtStop(h); return HGT_ELOST; }
	// Register state for new clients: what the chip has after a reset and our workarounds, never what another client left.
	// Client 1 is borrowed: enter saves nothing for it, leave writes its image.
	e = newSpace(h, 1);
	HgtSpace *g = &h->space[1];
	if (!e) {
		if (!leave(h) || !startEngine(h, g)) e = HGT_ELOST;
		else {
			Out o = begin(h, JOB_DW);
			setContext(o, g->ctxGGTT, MI_SAVE_EXT | MI_RESTORE_INHIBIT);
			end(h, o);
			h->cur = g;
			if (!enter(h, &h->space[0]) || !leave(h) || !startEngine(h, &h->space[0])) e = HGT_ELOST;
			copy(h->golden.cpu, g->ctx.cpu, HGT_CTX_PAGES * 4096);
			const uint32_t *d = (const uint32_t *)h->golden.cpu;
			uint32_t n = 0;
			for (uint32_t k = 0; k < HGT_CTX_PAGES * 1024; k++) if (d[k] == ppDir(g)) { if (n < 4) h->goldenDir[n] = k; n++; }
			LOG(h, "a register image holds the directory in %u places (first: dword %x)", n, n ? h->goldenDir[0] : 0);
			h->goldenDirs = n;
			if (n > 4) e = HGT_ELOST;
		}
	}
	dropSpace(h, g);
	if (e) { hgtStop(h); return e; }
	uint32_t cap = steady(h, RP_STATE_CAP);
	if (cap & 0xff) clock(h, cap & 0xff);                   // the fastest non-turbo step, as long as the driver runs
	h->st = HgtStats{};
	h->ops.delay(h->ops.ctx, 1000);
	h->power = false;
	LOG(h, "engine up: ring head %x, directory %x, clock step %u of %u (50 MHz each)", rd(h, RING_HEAD), rd(h, PP_DIR_BASE), rd(h, RPSTAT1) >> 7 & 0x7f, cap & 0xff);
	return HGT_OK;
}

void hgtStop(Hgt *h)
{
	if (h->up) {
		if (h->stuck && !resetting(h) && forcewake(h, true)) h->stuck = false;   // given up without an answer, it may still run: asked once more, off() says what came of it
		if (h->awake) off(h);
		if (h->stuck) LOG(h, "the engine doesn't answer: its memory stays taken");
		if (h->swizzled) rmw(h, TILECTL, 0, TILECTL_SWZCTL);
		h->swizzled = false;
		if (!h->stuck) {                                        // an engine that still runs writes through an empty entry into the firmware's memory (seen on the chip)
			for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, 0);
			ggttFlush(h);
		}
		forcewake(h, false);
	}
	for (HgtSpace &s : h->space) dropSpace(h, &s);
	drop(h, &h->ring);
	drop(h, &h->hws);
	drop(h, &h->scratch);
	drop(h, &h->golden);
	drop(h, &h->eu);
	drop(h, &h->euBatch);
	for (HgtCheck &c : h->check) { drop(h, &c.prog); drop(h, &c.page); }
	for (HgtMem &m : h->chunk) drop(h, &m);
	h->up = false;
	h->cur = nullptr;
	h->partDone = h->partPut;
}

static void retire(Hgt *h);
static bool rest(Hgt *h, HgtSpace *s);
void hgtSleep(Hgt *h)
{
	if (!h->up || h->slept) return;
	h->toSleep = h->power = true;
	if (!h->lost) {
		if (h->cur && h->cur->idx) while (!rest(h, h->cur)) h->ops.delay(h->ops.ctx, 5);      // its registers are in its image, the kernel's space is loaded
		while (!h->lost && h->issued != h->done) { retire(h); h->ops.delay(h->ops.ctx, 5); }
	}
	if (!h->lost && h->cur) { h->partAt = h->ops.now(h->ops.ctx); leave(h); h->cur = nullptr; }
	if (h->awake) off(h);
	forcewake(h, false);
	h->awake = h->toSleep = false;
	h->slept = true;
}

int hgtWake(Hgt *h)
{
	if (!h->slept) return HGT_OK;
	h->slept = false;
	if (h->lost) return HGT_ELOST;
	const uint32_t clk = rd(h, LCPLL_CTL);
	bool ok = clk != ~0u && !(clk & LCPLL_OFF) && clk & LCPLL_LOCK;
	h->up = false;                                          // as at the start: nobody holds forcewake
	ok = ok && forcewake(h, true);
	h->up = true;
	if (!ok) { LOG(h, "after the sleep: no answer (clock %x)", clk); h->lost = true; hgtPump(h); return HGT_ELOST; }
	for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, hswPTE(h->scratch.bus[0]));
	rebind(h);
	swizzleOff(h);
	if (!h->residue) h->residue = HGT_NOBODY;               // what the units hold after it is anybody's guess
	if (!reset(h)) { hgtPump(h); return HGT_ELOST; }
	if (uint32_t cap = steady(h, RP_STATE_CAP) & 0xff) clock(h, cap);
	h->startNs = h->issueNs = h->wakeNs = h->ops.now(h->ops.ctx);
	h->waitNs = 0;
	h->power = false;
	hgtPump(h);
	return HGT_OK;
}

void hgtIrq(Hgt *h, bool on) { h->irq = on; if (h->up && !h->lost) { wr(h, RING_IMR, on ? ~GT_RENDER_USER : ~0u); rd(h, RING_IMR); } }

bool hgtIdle(const Hgt *h) { return h->done == h->put; }

// How many pieces of this client's make a part, from one of `n` that took so long
static void learn(HgtSpace *s, uint32_t n, uint64_t t, uint64_t took)
{
	if (!n) return;
	uint64_t fit = took ? n * HGT_PART_NS / took : ~0ull;
	if (fit > 4 * n) fit = 4 * n;
	if (!fit) fit = 1;
	if (n >= s->pieces || fit < s->pieces) s->pieces = (uint32_t)fit;        // one that ended with its job says nothing about longer ones
	if (n == 1 && took > HGT_PART_NS) s->fineUntil = t + HGT_FINE_NS;
}
// With interrupts the engine says when it's done. Without: often while jobs wait for the engine, and for the first ms after something went there, since most jobs are short: the worker sends
// those that need a change of client, and with 1 ms between its looks each took 1 ms longer than its work (measured: 1.4 to 1.6 ms for an empty job, 0.3 to 0.5 when the program's call sent it)
uint32_t hgtNextLook(const Hgt *h, uint64_t now, bool irqs)
{
	if (hgtIdle(h)) return 100000;
	if (irqs) return 4000;
	return h->issued != h->put || now - h->issueNs < 1000000 ? 100 : 1000;
}

// Something has been on the ring for a while. True: it isn't the client's fault that nothing comes of it. The chip is silent, or it never got to know of it and has now been told again. A job that ran on
// meanwhile doesn't pay for the silence
static bool unheard(Hgt *h)
{
	const uint64_t t = h->ops.now(h->ops.ctx);
	if (!h->silentNs && t - (h->startNs > h->issueNs ? h->startNs : h->issueNs) < HGT_ASK_NS) return false;
	if (silent(h)) {
		if (!h->silentNs) { h->silentNs = t; h->silences++; LOG(h, "client %u: the chip doesn't answer", h->cur ? h->cur->idx : 0); }
		tooLong(h, h->silentNs);
		return true;
	}
	if (h->silentNs) {
		const uint64_t lasted = t - h->silentNs;
		answers(h, h->silentNs);
		h->startNs += lasted; h->issueNs += lasted;
		if (h->waitNs) h->waitNs += lasted;
		if (h->startNs > t) h->startNs = t;
		if (h->issueNs > t) h->issueNs = t;
		if (h->waitNs > t) h->waitNs = t;
		h->silentNs = 0;
	}
	if (h->again == 3 || !unknown(h)) return false;
	LOG(h, "client %u: the chip doesn't know of its job (tail %x, not %x): told again", h->cur ? h->cur->idx : 0, rd(h, RING_TAIL), h->tail);
	h->again++;
	sendAgain(h);
	h->startNs = h->issueNs = t;
	if (h->waitNs) h->waitNs = t;
	return true;
}

static void retire(Hgt *h)
{
	while (onRing(h) && passed(h, partAt(h, h->partDone).crumb)) {
		const HgtPart p = partAt(h, h->partDone);
		if (h->cur && !ranAtHome(h, p)) break;              // before anything of it counts
		HgtJob &j = *p.j;
		h->ringDone = p.ringEnd;
		h->partDone++;
		h->silentNs = 0; h->again = 0;
		const uint64_t t = h->ops.now(h->ops.ctx), took = t - h->startNs;
		// longer than anybody could know, and others lost time to it
		if (h->waitNs && j.s && j.s->prog && took > expected(h, j.s->prog, t)) { const uint64_t from = h->startNs > h->waitNs ? h->startNs : h->waitNs; if (t - from > HGT_USUAL_NS) blame(h, j.s->prog->user, t - from); }
		const uint64_t usual = j.s ? j.s->jobNs : 0;
		ranFor(h, j.s, t, took);
		if (j.s && j.progLen && !p.pieces) j.s->jobNs = usual;     // from `shut`: says nothing about its parts
		if (j.s) learn(j.s, p.pieces, t, took);
		h->startNs = t;
		if (p.last) {
			h->done++;
			if (j.s && j.seq > j.s->good) j.s->good = j.seq;
			finish(h, j);
			h->st.jobs++;
		}
	}
	// A job with a rest: nothing else is behind it. Does somebody want the engine, or is it to stop?
	if (HgtJob *j = begun(h)) {
		if (j->open) { if (onRing(h) < 2 && (j->s->leaving || j->s->hold || j->s->stale || othersWait(h))) { if (!onRing(h)) h->startNs = h->ops.now(h->ops.ctx); shut(h, *j); } }
		else if (onRing(h)) {}
		else if (j->s->leaving) { finish(h, *j); h->done++; }
		else if (j->bound) issue(h, *j);
		else h->issued--;                                   // waits again
	}
	if (h->done != h->issued) {
		if (onRing(h) && unheard(h)) return;
		const uint64_t t = h->ops.now(h->ops.ctx);
		if (!othersWait(h)) h->waitNs = 0; else if (!h->waitNs) h->waitNs = t;
		const bool gone = h->cur && h->cur->leaving;
		auto waited = [&](uint64_t from) { return h->waitNs ? t - (from > h->waitNs ? from : h->waitNs) : 0; };
		if (waited(h->startNs) > limit(h, t)) { if (!gone && limit(h, t) < h->jobMs * 1000000ull) h->st.reined++; hang(h, gone ? "its program is gone" : "it ran too long"); }
		else if (waited(h->issueNs) > h->jobMs * 1000000ull) hang(h, "what it had on the ring took too long");       // however many jobs that is: nobody waits for one after the other
		else if (t - h->startNs > h->jobAloneMs * 1000000ull || (gone && t - (h->startNs > h->cur->leftNs ? h->startNs : h->cur->leftNs) > h->leaveMs * 1000000ull)) hang(h, gone ? "its program is gone" : "it ran too long");
	} else h->waitNs = 0;
}

void hgtLose(Hgt *h) { if (h->up && !h->lost) { LOG(h, "TEST: the engine is given up"); lose(h); } }

void hgtPump(Hgt *h)
{
	if (!h->up || h->slept) return;
	retire(h);
	bool deaf = false;
	if (h->unbound && h->put != h->issued) {
		deaf = onRing(h) && silent(h);                      // `retire` waits for it
		if (!deaf) settle(h);
	}
	while (!h->lost && !deaf) {
		HgtJob *next = choose(h);
		if (!next) break;
		HgtJob &j = *next;
		const bool busy = onRing(h), more = next == begun(h);
		if (j.s->dead) {                                    // its client hung: nothing of it runs any more
			if (busy) break;                                // keeps the order simple
			finish(h, j);
			h->issued++, h->done++;
			continue;
		}
		if (h->everyCut && j.progDone && j.s == h->cur && !j.bound) {        // somebody else in between, and what its threads left is cleared
			if (busy) break;
			if (!enter(h, &h->space[0])) continue;
			h->residue = HGT_NOBODY;
		}
		if (j.s != h->cur || j.s->stale) {
			if (busy) break;
			if (j.s == h->cur && !enter(h, &h->space[0])) continue;
			if (!enter(h, j.s)) continue;                   // its client is dead or the chip is lost: seen above
		}
		if (!room(h, j)) break;
		if (!busy) h->startNs = h->ops.now(h->ops.ctx);
		if (j.progDone && h->sliceNs > j.partNs) h->st.cuts++;
		issue(h, j);
		j.partNs = h->issueNs;
		if (!more) h->issued++;
	}
	if (h->lost) {
		for (HgtSpace &s : h->space) s.dead = s.open;
		while (h->done != h->put) finish(h, at(h, h->done++));
		h->issued = h->done;
		h->partDone = h->partPut;
	}
}

static HgtUser *userOf(Hgt *h, const HgtOwner &o)          // nobody's programs (pid 0) are each a user of their own
{
	HgtUser *u = nullptr;
	for (HgtUser &x : h->user) if (o.pid && x.uid == o.uid && (x.refs || x.used || x.lost)) return &x;
	const uint64_t t = h->ops.now(h->ops.ctx);
	for (HgtUser &x : h->user) if (const uint64_t n = lost(h, &x, t); !x.refs && (!u || n < u->lost || (n == u->lost && x.used < u->used))) u = &x;     // there is one: no more users than connections
	*u = HgtUser{};
	u->uid = o.pid ? o.uid : HGT_ANY_USER;
	u->lostAt = t;
	return u;
}

HgtSpace *hgtOpen(Hgt *h, int *err, const HgtOwner &owner)
{
	*err = h->lost || !h->up ? HGT_ELOST : HGT_EFULL;
	if (*err == HGT_ELOST) return nullptr;
	uint32_t mine = 0, users = 0;
	HgtProgram *p = nullptr, *none = nullptr;
	for (HgtProgram &x : h->program) {
		if (!x.refs) { if (!none) none = &x; continue; }
		if (!owner.pid || x.who.uid != owner.uid || !x.who.pid) continue;
		users += x.refs;
		if (x.who.pid == owner.pid && !__builtin_memcmp(x.who.code, owner.code, sizeof owner.code)) { p = &x; mine = x.refs; }
	}
	if (mine >= HGT_OWN_SPACES || users >= (mine ? HGT_USER_SPACES * 3 / 4 : HGT_USER_SPACES)) return nullptr;        // the last quarter is for processes that have none
	if (!p) p = none;
	if (!p) return nullptr;
	for (uint32_t i = 1; i < HGT_SPACES; i++) if (!h->space[i].open) {
		if ((*err = newSpace(h, i))) return nullptr;
		h->space[i].owner = p->who = owner;
		if (!p->refs) { p->user = userOf(h, owner); p->user->refs++; }
		h->space[i].prog = p;
		p->refs++;
		return &h->space[i];
	}
	return nullptr;
}

bool hgtQuiesce(Hgt *h, HgtSpace *s)
{
	while (!hgtTryQuiesce(h, s)) h->ops.delay(h->ops.ctx, 5);
	return !h->stuck;
}

// Only the client whose directory is loaded reaches anything, and only with what is on the ring: jobs that still wait begin
// with a TLB invalidation of their own
bool hgtTryQuiesce(Hgt *h, HgtSpace *s)
{
	if (s->checking) { s->hold = true; return false; }      // the parser reads its pages. Never at hgtClose: a call of the client still runs
	return rest(h, s);
}
static bool rest(Hgt *h, HgtSpace *s)
{
	if (h->up && !h->lost && h->cur == s) {
		retire(h);
		if (h->cur == s && h->issued != h->done) { s->hold = true; return false; }
		if (h->cur == s) enter(h, &h->space[0]);            // its directory and TLB entries are gone from the chip
	}
	s->hold = false;
	return true;
}

void hgtLeave(Hgt *h, HgtSpace *s)
{
	for (uint32_t i = h->issued; i != h->put; i++) if (at(h, i).s == s) finish(h, at(h, i));
	if (!s->leaving) s->leftNs = h->ops.now(h->ops.ctx);
	s->leaving = true;
}

uint32_t hgtLeftovers(Hgt *h)
{
	uint32_t n = 0;
	const uint32_t e = hswPTE(h->scratch.bus[0]);
	if (!h->up || h->lost) return 0;
	for (uint32_t i = 1; i < HGT_SPACES; i++) {
		if (h->space[i].open) continue;
		for (uint32_t k = 0; k < HGT_CTX_PAGES; k++) n += rd(h, GSM + (h->border + P_CTX + i * 32 + k) * 4) != e;
		for (uint32_t k = 0; k < 512; k++) n += rd(h, GSM + (h->border + P_PD + i * 512 + k) * 4) != e;
	}
	for (uint32_t i = 0; h->done == h->put && i < HGT_COPY_PAGES; i++) n += h->copyUsed[i];
	return n;
}

bool hgtClose(Hgt *h, HgtSpace *s)
{
	hgtLeave(h, s);
	hgtQuiesce(h, s);
	uint32_t e = hswPTE(h->scratch.bus[0]);
	for (uint32_t k = 0; k < 512; k++) ggtt(h, s->pdPage + k, e);
	for (uint32_t k = 0; k < HGT_CTX_PAGES; k++) ggtt(h, s->ctxGGTT + k, e);
	ggttFlush(h);
	if (h->residue == s) h->residue = HGT_NOBODY;           // the next client may get the same place
	dropSpace(h, s);
	return !h->stuck;
}

int hgtMap(Hgt *h, HgtSpace *s, uint64_t va, const uint64_t *bus, uint32_t pages)
{
	if (va & 0xfff || !pages || va >= HGT_VA_SIZE || pages > (HGT_VA_SIZE - va) >> 12) return HGT_EINVAL;
	for (uint32_t i = 0; i < pages; i++) if (bus[i] >> 39 || bus[i] & 0xfff) return HGT_EINVAL;
	uint32_t first = (uint32_t)(va >> 12), last = first + pages - 1;
	bool fresh = false;
	for (uint32_t d = first >> 10; d <= last >> 10; d++) {
		if (s->pt[d].cpu) continue;
		if (!alloc(h, 1, &s->pt[d])) { if (fresh) { ggttFlush(h); if (h->cur == s) s->stale = true; } return HGT_ENOMEM; }
		copy(s->pt[d].cpu, s->scratchPT.cpu, 4096);
		barrier();
		ggtt(h, s->pdPage + d, hswPDE(s->pt[d].bus[0]));
		fresh = true;
	}
	for (uint32_t p = first; p <= last; p++) ((volatile uint32_t *)s->pt[p >> 10].cpu)[p & 1023] = hswPTE(bus[p - first]);
	barrier();
	if (fresh) {
		ggttFlush(h);
		if (h->cur == s) s->stale = true;                   // the chip read the directory when it was loaded
	}
	return HGT_OK;
}

int hgtUnmap(Hgt *h, HgtSpace *s, uint64_t va, uint32_t pages)
{
	(void)h;
	if (va & 0xfff || va >= HGT_VA_SIZE || pages > (HGT_VA_SIZE - va) >> 12) return HGT_EINVAL;
	uint32_t e = hswPTE(s->scratch.bus[0]);
	for (uint32_t p = (uint32_t)(va >> 12), n = pages; n--; p++) if (s->pt[p >> 10].cpu) ((volatile uint32_t *)s->pt[p >> 10].cpu)[p & 1023] = e;
	barrier();
	return HGT_OK;
}

int hgtCheckBegin(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, HgtCheck **out)
{
	if (h->lost || !h->up || h->closing) return HGT_ELOST;
	if (s->dead || s->leaving) return HGT_EDEAD;
	if (n > HGT_JOB_BATCHES) return HGT_EINVAL;
	uint64_t bytes = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (b[i].va & 7 || !b[i].bytes || b[i].va >= HGT_VA_SIZE || b[i].bytes > HGT_VA_SIZE - b[i].va) return HGT_EINVAL;
		bytes += b[i].bytes;
	}
	HgtProgram *p = s->prog, users = {};
	for (const HgtProgram &x : h->program) if (x.refs && (&x == p || (p->who.pid && x.who.pid && x.who.uid == p->who.uid))) { users.jobs += x.jobs; users.copy += x.copy; users.checks += x.checks; }
	const uint64_t t = h->ops.now(h->ops.ctx);
	if (s->checking || s->hold || p->checks || p->jobs >= HGT_OWN_JOBS) return HGT_EFULL;
	// Room for the copy and what the ring does: first as much as the batches themselves have, and four times as much each time that isn't enough
	uint32_t pages = s->room ? s->room : bytes / 4096 + 8 < HGT_OWN_COPY ? (uint32_t)(bytes / 4096) + 8 : (uint32_t)HGT_OWN_COPY;
	if (h->unchecked) pages = 0;
	if (pages > HGT_OWN_COPY - p->copy) return HGT_EFULL;   // its own jobs have it
	s->wantedAt = t;                                        // what it lacks from here on, others have
	HgtCheck *c = nullptr;
	for (HgtCheck &x : h->check) if (!x.s) c = &x;
	if (!c || h->put - h->done + h->checks >= HGT_JOBS) return HGT_EFULL;
	if (p->who.pid && (users.jobs >= (p->jobs ? HGT_USER_JOBS * 3 / 4 : HGT_USER_JOBS) || users.checks >= HGT_USER_CHECKS || users.copy + pages > (p->copy ? HGT_USER_COPY * 3 / 4 : HGT_USER_COPY))) return HGT_EFULL;
	uint32_t at = 0;
	for (uint32_t i = 0, k = 0; k < pages; i++) { if (i == HGT_COPY_PAGES) return HGT_EFULL; k = h->copyUsed[i] ? 0 : k + 1; at = i + 1 - k; }
	if (!alloc(h, HP_PROG_MAX / 1024, &c->prog) || !alloc(h, 1, &c->page)) return HGT_ENOMEM;
	for (uint32_t i = at / 256; pages && i <= (at + pages - 1) / 256; i++) if (!h->chunk[i].cpu) {
		if (!alloc(h, 256, &h->chunk[i])) return HGT_ENOMEM;
		bind(h, h->border + P_COPY + i * 256, &h->chunk[i]);
		ggttFlush(h);
	}
	for (uint32_t i = 0; i < pages; i++) h->copyUsed[at + i] = 1;
	s->wantedAt = 0;
	s->checking = true;
	p->copy += pages; p->checks++; h->checks++;
	c->s = s; c->n = n; c->at = at; c->pages = pages; c->fine = s->fineUntil > t; c->coarse = s->pieces >= HGT_COARSE;
	for (uint32_t i = 0; i < n; i++) c->b[i] = b[i];
	*out = c;
	return HGT_OK;
}

void hgtCheck(Hgt *h, HgtCheck *c)
{
	c->e = HGT_OK; c->why = nullptr; c->end = c->progAt = c->at * 1024; c->progLen = 0; c->ns = 0;
	if (!c->pages) return;
	struct { Hgt *h; HgtSpace *s; } both = {h, c->s};
	const uint32_t room = c->pages * 1024;
	HgtParse p;
	p.ctx = &both; p.fetch = fetch; p.chunk = chunk;
	p.first = c->at * 1024; p.limit = p.first + (room < HP_COPY_MAX ? room : (uint32_t)HP_COPY_MAX);
	p.base = (h->border + P_COPY) << 12;
	p.prog = (uint32_t *)c->prog.cpu; p.page = (uint32_t *)c->page.cpu;
	const uint64_t t = h->ops.now(h->ops.ctx);
	p.compute = c->s->compute;
	p.every = h->everyCut; p.fine = c->fine; p.coarse = c->coarse;
	hgtParseBegin(&p);
	int e = HP_OK;
	for (uint32_t i = 0; !e && i < c->n; i++) e = hgtParseBatch(&p, c->b[i].va, c->b[i].bytes);
	if (!e) e = hgtParseEnd(&p);
	c->end = p.at;
	c->compute = p.compute;
	c->progAt = (p.at + 1023) & ~1023u; c->progLen = p.progLen;
	const bool most = c->pages == HGT_OWN_COPY;
	if (!e && c->progAt + c->progLen > (c->at + c->pages) * 1024) e = HP_LONG;
	for (uint32_t i = 0; !e && i < p.progLen; i++) { const uint32_t d = c->progAt + i; chunk(&both, d / HP_CHUNK)[d % HP_CHUNK] = p.prog[i]; }
	if (e == HP_NOMEM || (e == HP_LONG && !most)) c->e = HGT_EAGAIN;           // over the end of its room
	else if (e) { c->e = HGT_EREFUSED; c->why = p.why ? p.why : "copy too long"; c->badVa = p.badVa; c->badCmd = p.badCmd; }
	c->ns = h->ops.now(h->ops.ctx) - t;
}

int hgtCheckEnd(Hgt *h, HgtCheck *c, uint64_t *seq)
{
	HgtSpace *s = c->s;
	HgtProgram *p = s->prog;
	c->s = nullptr;
	s->checking = false;
	p->checks--; h->checks--;
	HgtUser *u = p->user;
	const uint64_t t = h->ops.now(h->ops.ctx), rest = t - u->endedAt;
	if (!u->jobs) {                                         // nobody saves up time while idle, and a debt wears off
		u->used = u->used > rest ? u->used - rest : 0;
		if (u->used < h->usedFloor) u->used = h->usedFloor;
		u->endedAt = t;
	}
	if (!p->jobs && p->used < u->floor) { p->given += u->floor - p->used; p->used = u->floor; }
	p->used += c->ns;
	u->used += c->ns;
	h->st.parseNs += c->ns;
	int e = c->e;
	if (h->lost || h->closing) e = HGT_ELOST; else if (s->dead || s->leaving) e = HGT_EDEAD;
	const uint32_t keep = e ? 0 : c->pages ? (c->progAt + c->progLen + 1023) / 1024 - c->at : 0;
	copyBack(h, p, c->at + keep, c->pages - keep);
	s->room = 0;
	if (e == HGT_EAGAIN) s->room = c->pages * 4 < HGT_OWN_COPY ? c->pages * 4 : (uint32_t)HGT_OWN_COPY;
	if (e == HGT_EREFUSED && h->st.refused++ < 50) LOG(h, "client %u: batch refused at %x: %s (command %x)", s->idx, c->badVa, c->why, c->badCmd);
	if (e) return e;
	h->st.copied += (c->end - c->at * 1024) * 4;
	HgtJob &j = at(h, h->put);
	j.s = s;
	j.n = c->n;
	for (uint32_t i = 0; i < c->n; i++) j.b[i] = c->b[i];
	j.copyPage = c->at; j.copyPages = keep;
	if (c->pages) s->compute = c->compute;
	j.progAt = c->progAt; j.progLen = c->progLen; j.progDone = 0; j.bound = j.open = false;
	*seq = j.seq = ++s->submitted;
	if (p->who.uid == HGT_DESKTOP) { const uint64_t gap = t - p->endedAt; h->st.desk[p->jobs ? 5 : gap < 100000 ? 0 : gap < 300000 ? 1 : gap < 1000000 ? 2 : gap < 4000000 ? 3 : 4]++; }      // seen up to 1 ms late without interrupts, so gaps look shorter then
	if (!p->jobs) p->since = t;
	p->jobs++;
	p->user->jobs++;
	h->put++;
	// Straight to the ring if that is all there is to do. Else it's the worker's (hgtPump): a change of client takes 0.1 ms with the caller's lock held, and if each program's call made
	// one, the calls of all others would stand in line for it
	// Not while a job's rest waits for its turn on the ring: that comes first, and may let others in
	if (s == h->cur && !s->stale && h->put - h->issued == 1 && !begun(h)) hgtPump(h);
	return HGT_OK;
}

int hgtSubmit(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, uint64_t *seq)
{
	HgtCheck *c;
	for (;;) {
		int e = hgtCheckBegin(h, s, b, n, &c);
		if (e) return e;
		hgtCheck(h, c);
		if ((e = hgtCheckEnd(h, c, seq)) != HGT_EAGAIN) { if (!e && h->issued != h->put) hgtPump(h); return e; }
	}
}

bool hgtReset(Hgt *h) { return hgtIdle(h) && reset(h); }

int hgtRunRing(Hgt *h, const uint32_t *dw, uint32_t n)
{
	if (n > 48 || !hgtIdle(h) || (h->cur != &h->space[0] && !enter(h, &h->space[0]))) return HGT_EINVAL;
	Out o = begin(h, JOB_DW);
	while (n--) put(o, *dw++);
	crumb(o, ++h->crumb);
	end(h, o);
	if (waitCrumb(h, h->crumb, 1000000)) return HGT_OK;
	LOG(h, "ring test: no answer, acthd %x head %x tail %x ipehr %x", rd(h, RING_ACTHD), rd(h, RING_HEAD), rd(h, RING_TAIL), rd(h, RING_IPEHR));
	reset(h);
	return HGT_ELOST;
}
uint32_t hgtHwsRead(Hgt *h, uint32_t dw) { return hws(h, dw); }
uint32_t hgtHwsGGTT(const Hgt *h) { return (h->border + P_HWS) << 12; }
