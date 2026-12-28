// Host tests of hgt on the simulated chip:  c++ -std=gnu++17 -g -fsanitize=address,undefined hgt_test.cpp ../hgt.cpp -o t && ./t [-v]
// SPDX-License-Identifier: MIT
#define HGT_TESTS
#include "sim.h"
#include <memory>
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); fails++; } } while (0)

struct Rig {
	Sim s; HgtOps o; std::unique_ptr<Hgt> h{new Hgt()}; int rc;
	Rig(bool v) { s.verbose = v; o = s.ops(); rc = hgtStart(h.get(), &o, (uint64_t)BORDER << 12); h->unchecked = true; }      // most tests want batches that no parser would let through
	void run() { for (int i = 0; i < 2000000 && !hgtIdle(h.get()); i++) { hgtPump(h.get()); s.t += 50000; } }
};
struct Buf {
	Rig &r; HgtMem m{}; HgtSpace *sp; uint32_t va, at = 0;
	Buf(Rig &r, HgtSpace *sp, uint32_t va, uint32_t pages) : r(r), sp(sp), va(va) { r.o.alloc(r.o.ctx, pages, &m); if (hgtMap(r.h.get(), sp, va, m.bus, pages)) fails++; }
	~Buf() { r.o.free(r.o.ctx, &m); }
	uint32_t *p() { return (uint32_t *)m.cpu; }
	void put(std::initializer_list<uint32_t> l) { for (uint32_t v : l) p()[at++] = v; }
	void store(uint32_t a, uint32_t v) { put({MI(OP_STORE_DW, 2), 0, a, v}); }
	void copy(const Buf &tool, uint32_t which, uint32_t n) { at = (uint32_t)(copyPages(p() + at, tool.va, which, n) - p()); }
	int go(uint64_t *seq) { put({MI(OP_BATCH_END, 0), 0}); HgtBatch b{va, at * 4}; at = 0; return hgtSubmit(r.h.get(), sp, &b, 1, seq); }
};
static HgtSpace *open(Rig &r) { int e; HgtSpace *s = hgtOpen(r.h.get(), &e); if (!s) { printf("open: %d\n", e); exit(1); } return s; }

int main(int argc, char **)
{
	bool v = argc > 1;
	{   // bring-up, the ring's own store, and nothing left behind
		Rig r(v);
		CHECK(!r.rc);
		uint32_t dw[] = {MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, hgtHwsGGTT(r.h.get()) + HGT_HWS_TEST * 4, 0x600df00d};
		CHECK(!hgtRunRing(r.h.get(), dw, 4));
		CHECK(hgtHwsRead(r.h.get(), HGT_HWS_TEST) == 0x600df00d);
		hgtStop(r.h.get());
		CHECK(!r.s.allocs && !r.s.violations);
		for (uint32_t i = 0; i < HGT_GGTT_END; i++) if (r.s.gtt[i] != (i < BORDER + HGT_GUARD ? 0xdead0000 : 0)) { CHECK(!"GGTT entries"); break; }
	}
	{   // two clients in turn, the same addresses, each its own memory and registers
		Rig r(v);
		HgtSpace *a = open(r), *b = open(r);
		uint64_t q;
		{
			Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1), da(r, a, 0x400000, 2), db(r, b, 0x400000, 2), ta(r, a, 0x20000, 1), tb(r, b, 0x20000, 1);
			copyPair(ta.p(), 0, 0x400000, 0x401000); copyPair(tb.p(), 0, 0x400000, 0x401000); copyPair(tb.p(), 1, 0x7ff00000, 0x400000);
			for (uint32_t i = 1; i <= 1000; i++) {
				if (i == 1) cb.put({MI(OP_SRM, 1), 0x2608, 0x400110});
				else ca.put({MI(OP_SRM, 1), 0x2608, 0x400110});
				ca.store(0x400000, i); ca.copy(ta, 0, 1);
				cb.store(0x400000, ~i); cb.copy(tb, 0, 1);
				if (i == 1) { ca.go(&q); r.run(); r.s.gpr[2] = 0xaaaa; cb.go(&q); r.run(); continue; }      // as if one of its programs had left it there
				if (ca.go(&q) || cb.go(&q)) { CHECK(!"submit"); break; }
				r.run();
				if (da.p()[1024] != i || db.p()[1024] != ~i) { CHECK(!"own memory"); break; }
			}
			CHECK(db.p()[68] == 0 && da.p()[68] == 0xaaaa);           // a new client doesn't see registers of the one before; they come back
			CHECK(r.h->st.switches >= 1999 && !r.h->st.badDir && a->completed == 1000);
			// what isn't mapped reads as nothing of anybody's
			ca.store(0x7ff00000, 0x5ec2e7); ca.go(&q); cb.copy(tb, 1, 1); cb.go(&q); r.run();
			CHECK(db.p()[0] == 0);
			// not allowed: GGTT writes, registers, another directory
			ca.put({MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, hgtHwsGGTT(r.h.get()) + HGT_HWS_TEST * 4, 1, MI(OP_LRI, 1), PP_DIR_BASE, 0}); ca.go(&q); r.run();
			CHECK(r.s.privileged == 2 && hgtHwsRead(r.h.get(), HGT_HWS_TEST) == 0);
			hgtClose(r.h.get(), a); hgtClose(r.h.get(), b);
		}
		hgtStop(r.h.get());
		CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // what a client leaves in the execution units is cleared before the next one runs, but not for itself or the kernel
		Rig r(v);
		HgtSpace *a = open(r), *b = open(r);
		uint64_t q;
		{
			Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
			ca.store(0x10800, 1); ca.go(&q); r.run(); CHECK(r.s.clears == 1);      // the user of the chip before us
			ca.store(0x10800, 1); ca.go(&q); r.run(); hgtQuiesce(r.h.get(), a);
			ca.store(0x10800, 1); ca.go(&q); r.run(); CHECK(r.s.clears == 1);
			const uint64_t resets = r.h->st.resets; r.s.lazy = 2;   // a thread that isn't reached: something of a's is still on it. a is out, the engine reset
			cb.store(0x10800, 1); cb.go(&q); r.run(); CHECK(r.s.clears == 2 && r.h->st.reclears == 2 && a->dead && r.h->st.resets == resets + 1 && !b->dead && cb.p()[512] == 1);
			hgtClose(r.h.get(), a); a = open(r); hgtMap(r.h.get(), a, 0x10000, ca.m.bus, 1); ca.sp = a;
			cb.put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10000}); cb.go(&q); r.run(); CHECK(b->dead);
			ca.store(0x10800, 2); ca.go(&q); r.run(); CHECK(r.s.clears == 3 && ca.p()[512] == 2);     // also after a hang
			hgtClose(r.h.get(), a); a = open(r);                    // the same place, another client
			Buf c2(r, a, 0x10000, 1); c2.store(0x10800, 3); c2.go(&q); r.run(); CHECK(r.s.clears == 4 && c2.p()[512] == 3);
			CHECK(!r.s.violations);
			r.s.lazy = 1000;                                        // one that never succeeds: nobody runs any more
			hgtClose(r.h.get(), b); b = open(r);
			Buf c3(r, b, 0x10000, 1); c3.store(0x10800, 4); c3.go(&q); r.run(); CHECK(r.h->lost && c3.p()[512] == 0);
			hgtClose(r.h.get(), a); hgtClose(r.h.get(), b);
		}
		hgtStop(r.h.get());
		CHECK(!r.s.allocs && !r.s.violations);
		Rig n(v);                                                   // and the simulated chip does notice when it isn't done
		n.h->keepResidue = true;
		a = open(n); Buf c4(n, a, 0x10000, 1); c4.store(0x10800, 1); c4.go(&q); n.run(); CHECK(n.s.violations == 1);
		hgtClose(n.h.get(), a); hgtStop(n.h.get());
	}
	{   // a hang costs its client only; the other's waiting job runs
		Rig r(v);
		HgtSpace *a = open(r), *b = open(r);
		uint64_t q;
		{
			Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1), db(r, b, 0x400000, 1);
			ca.put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10000});
			HgtBatch again{0x10000, 8}; CHECK(!ca.go(&q)); CHECK(!hgtSubmit(r.h.get(), a, &again, 1, &q));
			cb.store(0x400000, 77); CHECK(!cb.go(&q));
			r.run();
			CHECK(db.p()[0] == 77 && a->dead && !b->dead && r.h->st.resets == 1 && a->completed == 2);
			CHECK(ca.go(&q) == HGT_EDEAD);
			hgtClose(r.h.get(), a);
			a = open(r);
			Buf c2(r, a, 0x10000, 1); c2.store(0x10800, 5); CHECK(!c2.go(&q)); r.run(); CHECK(c2.p()[512] == 5);
			// and a reset that doesn't work ends everything instead of hanging the kernel
			r.s.resetWorks = false;
			cb.put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10000}); cb.go(&q); r.run();
			CHECK(r.h->lost && b->dead && a->dead && c2.go(&q) == HGT_ELOST);
			// it may still use its memory: nothing is given back, and none of its registers is touched
			int before = r.s.allocs;
			CHECK(!hgtQuiesce(r.h.get(), a) && !hgtClose(r.h.get(), a) && !hgtClose(r.h.get(), b));
			CHECK(r.s.allocs == before);
			hgtStop(r.h.get());
			CHECK(r.s.allocs == before);
		}
		CHECK(!r.s.violations);
	}
	// some reads of the ring's registers are odd while the chip is well (on the real one, 18 odd ones in 6 s ended the engine for good and the desktop stood still): nobody's
	// work is lost, whatever they say and wherever they fall
	for (uint32_t kind = 0; kind < 4; kind++) for (uint32_t in : {50u, 10u}) {
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q; uint32_t wrong = 0, dead = 0, i = 1;
		r.s.wildKind = kind; r.s.wildIn = in; r.s.wildSeed = kind * 100 + in;
		{
			Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
			for (; i <= 3000 && !r.h->lost && !dead; i++) {
				ca.store(0x10800, i); cb.store(0x10800, ~i);
				if (ca.go(&q) || cb.go(&q)) { dead++; break; }
				r.run();
				dead += a->dead + b->dead; wrong += ca.p()[512] != i || cb.p()[512] != ~i;
			}
			if (v || r.h->lost || dead || wrong) printf("  odd reads, kind %u, one in %u: %llu of them, %u rounds, resets %llu, lost %d, dead %u, wrong %u\n", kind, in, (unsigned long long)r.s.wilds, i - 1, (unsigned long long)r.h->st.resets, r.h->lost, dead, wrong);
			CHECK(!r.h->lost && !dead && !wrong && r.s.wilds > 100 && !r.s.violations);
		}
	}
	for (uint32_t kind : {1u, 2u}) for (bool all : {false, true}) { // every read (of the ring, or of the whole chip, which then hears nothing either) is wrong for a second: the one who had the engine may be out, the others' work comes afterwards
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q;
		{
			Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
			ca.store(0x10800, 1); ca.go(&q); r.run();
			r.s.wildKind = kind; r.s.wildAll = all; r.s.wildIn = 1; r.s.wildUntil = r.s.t + 1000000000;
			cb.store(0x10800, 2); CHECK(!cb.go(&q)); r.run();
			if (v || r.h->lost) printf("  every read odd for 1 s, kind %u%s: resets %llu, lost %d, dead %d, says %u\n", kind, all ? ", the whole chip" : "", (unsigned long long)r.h->st.resets, r.h->lost, b->dead, cb.p()[512]);
			CHECK(!r.h->lost && !b->dead && cb.p()[512] == 2 && r.s.t > r.s.wildUntil && !r.s.violations);
		}
		// and for good: given up after 20 s, not tried for ever
		{
			HgtSpace *c = open(r); Buf cc(r, c, 0x10000, 1); r.s.wildUntil = ~0ull; const uint64_t t0 = r.s.t;
			cc.store(0x10800, 3); if (!cc.go(&q)) r.run();
			CHECK(r.h->lost && c->dead && r.s.t - t0 > 18000000000ull && r.s.t - t0 < 23000000000ull && !r.s.violations);
			if (v) printf("  given up, kind %u%s: ring on %u, memory kept %d\n", kind, all ? ", the whole chip" : "", r.s.reg[RING_CTL] & 1, r.h->stuck);
		}
		// the driver goes. The engine answers again: stopped, and only then its addresses and memory are taken. Or it never does: it keeps both
		if (all || kind == 1) r.s.wildIn = 0;
		const bool on = r.s.reg[RING_CTL] & 1;
		hgtStop(r.h.get());
		if (v || r.s.violations) printf("  then stopped, kind %u%s: ring %d -> %u, buffers left %d\n", kind, all ? ", the whole chip" : "", on, r.s.reg[RING_CTL] & 1, (int)r.s.allocs);
		CHECK(!r.s.violations && (r.s.wildIn || (!(r.s.reg[RING_CTL] & 1) && !r.h->stuck)));
	}
	for (bool all : {false, true}) for (uint32_t s : {3u, 8u, 15u, 19u, 40u}) {   // no answer for s seconds: up to 20 everything goes on afterwards, but for the one who had the engine. In a sleep or on the way out of one nobody waits for longer than 5
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q;
		{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
		  ca.store(0x10800, 1); ca.go(&q); r.run();
		  r.s.wildKind = 1; r.s.wildAll = all; r.s.wildIn = 1; const uint64_t t0 = r.s.t; r.s.wildUntil = t0 + s * 1000000000ull;
		  cb.store(0x10800, 2); CHECK(!cb.go(&q)); r.run(); const uint64_t ms = (r.s.t - t0) / 1000000;
		  if (v) printf("  no answer for %u s%s: %s after %lu ms\n", s, all ? ", the whole chip" : "", r.h->lost ? "given up" : "goes on", ms);
		  CHECK(r.h->lost == (s == 40) && b->dead == (s == 40) && ms < 22000 && (s == 40 || (cb.p()[512] == 2 && ms <= s * 1000 + 1100)) && !r.s.violations); }
		if (s == 40) continue;
		hgtSleep(r.h.get()); r.s.wildIn = 1; const uint64_t t0 = r.s.t; r.s.wildUntil = ~0ull; const int e = hgtWake(r.h.get()); CHECK(e == HGT_ELOST && r.h->lost && r.s.t - t0 < 8000000000ull);
	}
	// The same whole-chip silence for the one who HAS the engine, on a desktop mostly WindowServer: what it hands over then never arrives, and that isn't its fault. It lives, its work comes afterwards, and so do the others'
	for (uint32_t kind : {1u, 2u}) for (uint32_t ms : {30u, 3500u, 8000u, 40000u}) for (int who = 0; who < 3; who++) {      // who: 0 its next job, 1 somebody else's, 2 both
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q; const bool over = ms > 20000;
		Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
		cb.store(0x10800, 1); cb.go(&q); r.run(); ca.store(0x10800, 1); ca.go(&q); r.run();
		r.s.wildKind = kind; r.s.wildAll = true; r.s.wildIn = 1; const uint64_t t0 = r.s.t; r.s.wildUntil = t0 + ms * 1000000ull;
		if (who != 1) { ca.store(0x10800, 2); CHECK(!ca.go(&q)); }
		if (who) { cb.store(0x10800, 2); CHECK(!cb.go(&q)); }
		r.run(); const uint64_t took = (r.s.t - t0) / 1000000;
		const bool fine = !a->dead && !b->dead && !r.h->st.hangs && (who == 1 || ca.p()[512] == 2) && (!who || cb.p()[512] == 2);
		if (v || (!over && !fine)) printf("  silent for %u ms, kind %u, who %d: %s after %lu ms, dead %d %d, hangs %llu, says %u %u\n", ms, kind, who, r.h->lost ? "given up" : "goes on", took, a->dead, b->dead, (unsigned long long)r.h->st.hangs, ca.p()[512], cb.p()[512]);
		CHECK(over ? r.h->lost && took < 23000 : !r.h->lost && fine && took <= ms + 1100);
		CHECK(!r.s.violations);
		if (over) continue;
		ca.store(0x10800, 3); CHECK(!ca.go(&q)); r.run(); CHECK(ca.p()[512] == 3 && !a->dead);
	}
	for (uint32_t kind : {1u, 2u}) for (uint32_t ms : {0u, 2000u, 8000u}) {       // a job that never ends is stopped all the same, the silence doesn't count, and whoever waited goes on
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q; Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
		ca.put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10000}); ca.go(&q); const uint64_t t0 = r.s.t; hgtPump(r.h.get()); cb.store(0x10800, 2); cb.go(&q);
		if (ms) { r.s.wildKind = kind; r.s.wildAll = true; r.s.wildIn = 1; r.s.wildFrom = t0 + 1000000000ull; r.s.wildUntil = r.s.wildFrom + ms * 1000000ull; }
		r.run(); const uint64_t took = (r.s.t - t0) / 1000000;
		if (v) printf("  endless, silent for %u ms: over after %lu ms, dead %d %d\n", ms, took, a->dead, b->dead);
		CHECK(a->dead && !b->dead && cb.p()[512] == 2 && r.h->st.hangs == 1 && took >= 2900 + ms && took < 3500 + ms && !r.h->lost && !r.s.violations);
	}
	const uint32_t only = getenv("SEED") ? atoi(getenv("SEED")) : 0, rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 30;
	for (uint32_t first : {58u, 6u}) {       // silences of 0 to 4 s at any moment between two programs that take turns, one more program opened in the middle of some. These two seeds soon notice when a part of it is missing; others: SEED, ROUNDS
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q, seed = only ? only : first; uint32_t wrong = 0, dead = 0, gone = 0, i = 1;
		auto rnd = [&](uint32_t n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(seed >> 33) % n; };
		Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
		r.s.wildAll = true;
		for (; i <= rounds && !r.h->lost && !dead; i++) {
			r.s.wildKind = 1 + rnd(2); r.s.wildIn = 0;
			if (rnd(2)) { r.s.wildFrom = r.s.t + rnd(2) * rnd(400000); r.s.wildUntil = r.s.wildFrom + (rnd(3) ? rnd(3000000) : rnd(4000) * 1000000ull); r.s.wildIn = 1; gone++; }
			if (rnd(3)) { ca.store(0x10800, i); if (ca.go(&q)) dead++; } else ca.p()[512] = i;
			for (uint32_t k = rnd(4); k--;) { hgtPump(r.h.get()); r.s.t += rnd(200000); }
			cb.store(0x10800, ~i); if (cb.go(&q)) dead++;
			if (!rnd(8)) { HgtSpace *c = open(r); { Buf cc(r, c, 0x10000, 1); cc.store(0x10800, i); if (cc.go(&q)) dead++; r.run(); dead += c->dead; wrong += cc.p()[512] != i; } while (!hgtClose(r.h.get(), c)) { hgtPump(r.h.get()); r.s.t += 50000; } }
			r.run(); dead += a->dead + b->dead; wrong += ca.p()[512] != i || cb.p()[512] != ~i;
		}
		if (v || dead || wrong) printf("  silences at any moment: %u in %u rounds, dead %u, wrong %u, hangs %llu, resets %llu\n", gone, i - 1, dead, wrong, (unsigned long long)r.h->st.hangs, (unsigned long long)r.h->st.resets);
		CHECK(!r.h->lost && !dead && !wrong && !r.s.violations);
		if (only) break;
	}
	{   // a chip whose engine doesn't wake up, whose main clock is off, or that isn't there: given up without touching the engine
		for (int k = 0; k < 4; k++) {
			Sim s; HgtOps o = s.ops(); std::unique_ptr<Hgt> h{new Hgt()};
			if (k == 0) s.wakes = false;
			if (k == 1) s.reg[LCPLL_CTL] = 0x84000037;
			if (k == 2) s.reg[LCPLL_CTL] = s.reg[FORCEWAKE_ACK] = ~0u;
			if (k == 3) s.reg[LCPLL_CTL] = 0x04000037;
			CHECK(hgtStart(h.get(), &o, (uint64_t)BORDER << 12) == HGT_ELOST);
			CHECK(!s.allocs && !s.violations && !h->up);
		}
	}
	{   // asleep between two jobs (nobody should, but another driver can release forcewake): not read, woken again
		Rig r(v);
		HgtSpace *a = open(r); uint64_t q;
		{
			Buf c(r, a, 0x10000, 1); c.store(0x10800, 9);
			r.h->awake = false; r.s.reg[FORCEWAKE_ACK] = 0;
			CHECK(!c.go(&q)); r.run();
			if (v || r.h->lost) printf("  put to sleep by somebody else: lost %d, resets %llu, dead %d, says %u\n", r.h->lost, (unsigned long long)r.h->st.resets, a->dead, c.p()[512]);
			CHECK(!r.h->lost && !a->dead && c.p()[512] == 9 && r.h->st.asleep && !r.s.violations);
		}
		hgtStop(r.h.get());
	}
	{   // a client's jobs run in a row while others wait, but not for ever, and nobody's overtake each other
		Rig r(v);
		HgtSpace *a = open(r), *b = open(r);
		uint64_t q, sw = 0;
		{
			Buf ca(r, a, 0x10000, 2), cb(r, b, 0x10000, 2);
			for (uint32_t slice : {2000u, 0u}) {
				r.h->sliceUs = slice; sw = r.h->st.switches; uint64_t kept = r.h->st.kept;
				Buf busy(r, a, 0x20000, 1); busy.store(0x11000, 0); busy.go(&q);      // the rest is queued behind it
				for (uint32_t i = 0; i < 40; i++) {
					Buf &c = i & 1 ? cb : ca;                   // each job: the last one's number to the next place, then its own
					uint32_t *p = c.p() + i * 8; const uint32_t t[] = {MI(OP_STORE_DW, 2), 0, 0x11000 + i / 2 * 4, i + 1, MI(OP_BATCH_END, 0), 0};
					memcpy(p, t, sizeof t); HgtBatch bt{0x10000 + i * 32, 24}; if (hgtSubmit(r.h.get(), i & 1 ? b : a, &bt, 1, &q)) fails++;
				}
				r.run();
				if (v) printf("  slice %u: %lu changes, %lu taken early\n", slice, r.h->st.switches - sw, r.h->st.kept - kept);
				CHECK(slice ? r.h->st.switches - sw <= 3 && r.h->st.kept > kept : r.h->st.switches - sw <= 42);
				for (uint32_t i = 0; i < 40; i++) CHECK((i & 1 ? cb : ca).p()[1024 + i / 2] == i + 1);
			}
			CHECK(a->completed == a->submitted && b->completed == b->submitted);
			hgtClose(r.h.get(), a); hgtClose(r.h.get(), b);
		}
		hgtStop(r.h.get());
		CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // unmapped pages are out of the chip's reach once hgtQuiesce returns; new tables reach a client that is on the engine; ring wraps
		Rig r(v);
		HgtSpace *a = open(r);
		uint64_t q;
		{
			Buf c(r, a, 0x10000, 1), d(r, a, 0x400000, 1);
			for (int i = 0; i < 3000; i++) { c.store(0x400000, i); if (c.go(&q)) { CHECK(!"submit"); break; } if (i % 7 == 0) r.run(); }
			r.run();
			{ Buf e(r, a, 0x30000000, 1); c.store(0x30000000, 9); c.go(&q); r.run(); CHECK(e.p()[0] == 9);
			  hgtUnmap(r.h.get(), a, 0x30000000, 1); hgtQuiesce(r.h.get(), a); }
			c.store(0x30000000, 10); c.go(&q); r.run();
			CHECK(hgtMap(r.h.get(), a, HGT_VA_SIZE - 4096, c.m.bus, 2) == HGT_EINVAL);
			HgtBatch b{0x7ffffff8, 16}; CHECK(hgtSubmit(r.h.get(), a, &b, 1, &q) == HGT_EINVAL);
			hgtClose(r.h.get(), a);
		}
		hgtStop(r.h.get());
		CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // how long a job may keep the engine: by time, and by whether somebody else waits
		struct { uint32_t turns, groups; bool other; uint32_t from, to; bool stopped; } t[] = {
			{0, 140, true, 3000, 3030, true}, {0, 140, false, 10000, 10050, true}, {0, 1000, true, 3000, 3030, true}, {0, 1000, false, 10000, 10050, true},
			{400000, 140, true, 400, 420, false}, {1900000, 140, false, 1900, 1920, false}, {2900000, 1000, true, 2900, 2930, false}, {9000000, 1000, false, 9000, 9030, false},
		};
		for (auto &x : t) {
			Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q;
			{ Buf ca(r, a, 0x10000, 1), ta(r, a, 0x20000, 1), cb(r, b, 0x10000, 1); spinPage(ta.p(), x.turns);
			  ca.at = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, x.groups) - ca.p()); CHECK(!ca.go(&q)); uint64_t t0 = r.s.t;
			  if (x.other) { cb.store(0x10800, 9); CHECK(!cb.go(&q)); }
			  while (!hgtIdle(r.h.get())) { hgtPump(r.h.get()); r.s.t += 500000; }
			  uint64_t ms = (r.s.t - t0) / 1000000; if (v) printf("  %u turns, %u groups, %s: %lu ms, %s\n", x.turns, x.groups, x.other ? "another waits" : "alone", ms, a->dead ? "stopped" : "finished");
			  CHECK(ms >= x.from && ms <= x.to && a->dead == x.stopped && !b->dead && (!x.other || cb.p()[512] == 9)); }
			hgtClose(r.h.get(), a); hgtClose(r.h.get(), b); hgtStop(r.h.get()); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // a program that exits or is killed with one long dispatch on the engine: a dispatch can't be interrupted, so it gets the time that a living program's job has. No reset for it, and nobody else loses anything
		struct { uint32_t turns; bool other; uint32_t ran, from, to; bool stopped; } t[] = {      // ran: ms before it leaves; from, to: ms from there
			{2000000, false, 10, 1980, 2010, false}, {2000000, true, 10, 1980, 2010, false}, {6000000, false, 4000, 1990, 2020, false}, {0, false, 10, 3000, 3030, true}, {0, true, 10, 2980, 3010, true}, {0, true, 2500, 490, 520, true}, {0, false, 9000, 990, 1010, true},
		};
		for (auto &x : t) {
			Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q;
			{ Buf ca(r, a, 0x10000, 1), ta(r, a, 0x20000, 1), cb(r, b, 0x10000, 1); spinPage(ta.p(), x.turns);
			  ca.at = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 140) - ca.p()); CHECK(!ca.go(&q));
			  if (x.other) { cb.store(0x10800, 9); CHECK(!cb.go(&q)); }
			  for (uint64_t t0 = r.s.t; r.s.t - t0 < x.ran * 1000000ull; r.s.t += 500000) hgtPump(r.h.get());
			  const uint64_t t0 = r.s.t; hgtLeave(r.h.get(), a); hgtLeave(r.h.get(), a);
			  while (!hgtTryQuiesce(r.h.get(), a)) r.s.t += 500000;
			  const uint64_t ms = (r.s.t - t0) / 1000000; if (v) printf("  left after %u ms, %u turns, %s: %lu ms more, %lu resets\n", x.ran, x.turns, x.other ? "another waits" : "alone", ms, r.h->st.resets);
			  CHECK(ms >= x.from && ms <= x.to && r.h->st.hangs == x.stopped && r.h->st.resets == x.stopped);
			  if (!x.other) { cb.store(0x10800, 9); CHECK(!cb.go(&q)); }
			  r.run(); CHECK(!b->dead && cb.p()[512] == 9); }
			hgtClose(r.h.get(), a); hgtClose(r.h.get(), b); hgtStop(r.h.get()); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // somebody comes late to a long job: it still gets its half second. A client that is gone too: closing waits for what runs. An unmap doesn't wait for jobs that wait
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q;
		{ Buf ca(r, a, 0x10000, 1), ta(r, a, 0x20000, 1), cb(r, b, 0x10000, 1); spinPage(ta.p(), 1900000);
		  uint32_t n = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 140) - ca.p()); ca.at = n; ca.go(&q); uint64_t t0 = r.s.t;
		  while (r.s.t - t0 < 1500000000) { hgtPump(r.h.get()); r.s.t += 500000; }
		  cb.store(0x10800, 1); cb.go(&q); r.run(); CHECK(!a->dead && cb.p()[512] == 1);
		  r.s.t += 5000000000; ca.at = n; ca.go(&q); cb.store(0x10800, 2); cb.go(&q); t0 = r.s.t; CHECK(hgtTryQuiesce(r.h.get(), b) && r.s.t - t0 < 100000 && cb.p()[512] == 1);
		  CHECK(!hgtTryQuiesce(r.h.get(), a)); hgtClose(r.h.get(), a); CHECK(r.s.t - t0 > 1890000000 && r.s.t - t0 < 1920000000 && !r.h->st.hangs); r.run(); CHECK(cb.p()[512] == 2 && !b->dead); }
		hgtClose(r.h.get(), b); hgtStop(r.h.get()); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // more register loads than the ring holds: in parts, all done, in order, and the other client's job after it
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q; enum { N = 20000 }; r.h->unchecked = false;
		{ Buf ca(r, a, 0x100000, 256), da(r, a, 0x400000, 20), cb(r, b, 0x10000, 1);
		  for (uint32_t i = 0; i < N; i++) ca.put({MI(OP_LRI, 1), 0x2600, i * 3 + 1, MI(OP_SRM, 1), 0x2600, 0x400000 + i * 4});
		  CHECK(!ca.go(&q)); cb.store(0x10800, 3); CHECK(!cb.go(&q)); while (!hgtIdle(r.h.get())) { hgtPump(r.h.get()); r.s.t += 5000; }      // the simulated chip does a command each time it is looked at
		  uint32_t bad = 0; for (uint32_t i = 0; i < N; i++) bad += da.p()[i] != i * 3 + 1;
		  if (v) printf("  20000 register loads: %u of them wrong, the other's %u, dead %d, refused %lu\n", bad, cb.p()[512], a->dead, r.h->st.refused);
		  CHECK(!bad && cb.p()[512] == 3 && !a->dead && !r.h->st.refused && !r.h->st.cuts && r.h->st.parts > 3); }      // no mark among the loads: nobody comes in between
		hgtClose(r.h.get(), a); hgtClose(r.h.get(), b); hgtStop(r.h.get()); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // whoever fills the queue doesn't make others wait for all of it
		Rig r(v); HgtSpace *a = open(r), *b = open(r); uint64_t q;
		{ Buf ca(r, a, 0x10000, 1), ta(r, a, 0x20000, 1), cb(r, b, 0x10000, 1); spinPage(ta.p(), 5000);
		  uint32_t n = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 140) - ca.p());
		  for (int k = 0; k < 60; k++) { ca.at = n; CHECK(!ca.go(&q)); }
		  uint64_t t0 = r.s.t, worst = 0;
		  for (uint32_t k = 1; k < 6; k++) {
			while (r.s.t - t0 < 40000000 * k) { hgtPump(r.h.get()); r.s.t += 100000; }
			uint64_t t1 = r.s.t; cb.store(0x10800, k); cb.go(&q); while (cb.p()[512] != k) { hgtPump(r.h.get()); r.s.t += 100000; } if (r.s.t - t1 > worst) worst = r.s.t - t1; }
		  if (v) printf("  a full queue of 5 ms jobs: the other waits %lu us at most\n", worst / 1000);
		  CHECK(worst < 16000000); r.run(); CHECK(a->good == 60); }
		hgtClose(r.h.get(), a); hgtClose(r.h.get(), b); hgtStop(r.h.get()); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // a user's account: two jobs stopped after 3 s while others wait, then its programs get 100 ms, or twice what their long jobs took. Nobody is refused, no other user notices, and it wears off
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; r.s.verbose = false; h->unchecked = false; uint32_t pid = 100;
		HgtSpace *ws = hgtOpen(h, &e, {88, 88, {88}}), *user2 = hgtOpen(h, &e, {5, 502, {1}}), *calm = hgtOpen(h, &e, {6, 501, {2}}), *known = hgtOpen(h, &e, {7, 501, {3}});
		auto job = [&](HgtSpace *a, uint32_t us, HgtSpace *waits) { const uint64_t t0 = r.s.t; bool sent = false; { Buf c(r, a, 0x10000, 1), k(r, a, 0x20000, 1), w(r, waits, 0x30000, 1); spinPage(k.p(), us); c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 140) - c.p()); CHECK(!c.go(&q));
			for (int i = 0; i < 200000 && !hgtIdle(h); i++) { hgtPump(h); if (!sent && h->cur == a && h->issued != h->done) { w.store(0x30800, 1); sent = !w.go(&q); } r.s.t += 500000; } } return (r.s.t - t0) / 1000000; };
		auto fresh = [&](uint32_t uid, uint32_t us, bool *stopped) { HgtSpace *a = hgtOpen(h, &e, {++pid, uid, {(uint8_t)pid}}); CHECK(a); const uint64_t ms = job(a, us, ws); *stopped = a->dead; hgtClose(h, a); return ms; };
		bool stop; uint64_t ms;     // known has a long job first, so that one of 700 ms is nothing new
		job(known, 2500000, ws); CHECK(!known->dead);
		for (int i = 0; i < 2; i++) { ms = fresh(501, 0, &stop); CHECK(stop && ms > 2990 && ms < 3600); }
		ms = fresh(501, 0, &stop); CHECK(stop && ms < 650 && h->st.reined == 1);     // at most half a second until it starts, and 100 ms
		fresh(501, 90000, &stop); CHECK(!stop); fresh(501, 200000, &stop); CHECK(stop);
		job(known, 700000, ws); CHECK(!known->dead); job(calm, 5000, ws); CHECK(!calm->dead);        // twice what it had; a short job
		fresh(502, 1000000, &stop); CHECK(!stop); job(user2, 5000, ws); job(ws, 2500000, calm); CHECK(!user2->dead && !ws->dead);
		// WindowServer has no account: stopped at 3 s, but never sooner, and it may come back at once
		for (int i = 0; i < 6; i++) { HgtSpace *w = hgtOpen(h, &e, {89, 88, {88}}); CHECK(w); ms = job(w, 0, calm); CHECK(w->dead && ms > 2990 && ms < 3100); hgtClose(h, w); }
		for (int i = 0; i < 30; i++) fresh(501, 0, &stop);      // however many: it's over after a minute and a half
		r.s.t += 95ull * 1000000000; ms = fresh(501, 1000000, &stop); CHECK(!stop);
		// a browser whose helper is killed ten times in the middle of a frame of 30 ms, or of an endless one: nobody is held to anything for it
		auto killed = [&](uint32_t us) { HgtSpace *a = hgtOpen(h, &e, {++pid, 501, {77}}); CHECK(a); { Buf c(r, a, 0x10000, 1), k(r, a, 0x20000, 1), w(r, ws, 0x30000, 1); spinPage(k.p(), us); c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 140) - c.p()); c.go(&q); w.store(0x30800, 1); w.go(&q);
			for (int i = 0; i < 40; i++) { hgtPump(h); r.s.t += 500000; } hgtLeave(h, a); const uint64_t t0 = r.s.t; r.run(); CHECK(r.s.t - t0 < (us ? 60000000 : 3002000000)); /* 3 s, and what the last look at it takes */ } hgtClose(h, a); };
		r.s.t += 300ull * 1000000000; for (int i = 0; i < 10; i++) killed(i & 1 ? 0 : 30000);
		fresh(501, 1000000, &stop); CHECK(!stop);
		for (HgtSpace *s : {ws, user2, calm, known}) hgtClose(h, s);
		CHECK(!hgtLeftovers(h)); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // a program that takes memory back while its own long job runs waits for itself: nobody else loses time, so nothing is counted and nothing stopped. The whole machine waits 3 s for a job before it sleeps
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; r.s.verbose = false; HgtSpace *a = hgtOpen(h, &e, {10, 501, {1}});
		{ Buf ca(r, a, 0x10000, 1), ka(r, a, 0x20000, 1); auto go = [&](uint32_t us) { spinPage(ka.p(), us); ca.at = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 140) - ca.p()); CHECK(!ca.go(&q)); };
		  go(5000000); while (!hgtTryQuiesce(h, a)) { hgtPump(h); r.s.t += 1000000; } CHECK(!a->dead && a->good == 1 && !a->prog->user->lost);
		  go(5000000); const uint64_t t0 = r.s.t; hgtSleep(h); CHECK(r.s.t - t0 < 3200000000ull && a->dead); CHECK(!hgtWake(h)); }
		hgtClose(h, a); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // a worker without interrupts, asleep for as long as it is told: a short job that it had to send itself (another client's than the last) is seen as done at once, not after 1 ms; a long one doesn't keep it busy
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; HgtSpace *a = hgtOpen(h, &e, {10, 501, {1}}), *b = hgtOpen(h, &e, {11, 502, {2}});
		{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1), ka(r, a, 0x20000, 1); CHECK(hgtNextLook(h, r.s.t, false) == 100000);
		  for (int i = 0; i < 6; i++) { Buf &c = i & 1 ? cb : ca; c.at = 0; c.store(0x10800, (uint32_t)i + 1); CHECK(!c.go(&q)); const uint64_t t0 = r.s.t; hgtPump(h);
			while (!hgtIdle(h) && r.s.t - t0 < 1000000000ull) { const uint64_t us = hgtNextLook(h, r.s.t, false); for (int k = 0; k < 400; k++) r.s.step(); r.s.t += us * 1000; hgtPump(h); }
			CHECK(c.p()[512] == (uint32_t)i + 1 && r.s.t - t0 <= 300000); }
		  spinPage(ka.p(), 20000); ca.at = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 140) - ca.p()); CHECK(!ca.go(&q)); const uint64_t t0 = r.s.t; int looks = 0; hgtPump(h);
		  while (!hgtIdle(h) && looks < 10000) { r.s.t += hgtNextLook(h, r.s.t, false) * 1000ull; hgtPump(h); looks++; }
		  CHECK(looks <= 10 + (int)((r.s.t - t0) / 1000000) + 1); }
		hgtClose(h, a); hgtClose(h, b); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // what is on the ring can't be taken back: after forty tiny jobs as many long ones as it takes, while nobody waits. Whoever comes then waits 3 s, not that long for each of them; jobs of 700 ms aren't stopped
		for (uint32_t us : {700000u, 2900000u}) for (uint32_t uid : {88u, 502u}) {
			Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; HgtSpace *a = hgtOpen(h, &e, {10, 501, {1}}), *b = hgtOpen(h, &e, {11, uid, {2}}); r.s.verbose = false;
			{ Buf ca(r, a, 0x10000, 1), ka(r, a, 0x20000, 1), cb(r, b, 0x10000, 1); auto go = [&](uint32_t n) { spinPage(ka.p(), n); ca.at = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 140) - ca.p()); return ca.go(&q); };
			  for (int i = 0; i < 40; i++) { go(1); for (int k = 0; k < 1000 && !hgtIdle(h); k++) { hgtPump(h); r.s.t += 20000; } }
			  for (int i = 0; i < 60; i++) CHECK(!go(us));
			  CHECK(h->issued - h->done <= HGT_RING_JOBS); const uint64_t t0 = r.s.t; cb.store(0x10800, 1); cb.go(&q); while (cb.p()[512] != 1 && r.s.t - t0 < 100000000000ull) { hgtPump(h); r.s.t += 500000; }
			  if (v) printf("  after forty tiny jobs, jobs of %u ms: %s waits %lu ms, %s\n", us / 1000, uid == 88 ? "WindowServer" : "another user", (r.s.t - t0) / 1000000, a->dead ? "stopped" : "not stopped");
			  CHECK(r.s.t - t0 < 3100000000ull && a->dead == (us > 1000000)); hgtLeave(h, a); r.run(); }
			hgtClose(h, a); hgtClose(h, b); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // several programs with long jobs that all end in time, and a desktop with a frame of 5 ms every 16 ms: they get half of the time together, not half of it each; none is stopped
		for (int n : {1, 4, 12}) for (uint32_t us : {400000u, 2900000u}) {        // of those with 2.9 s only the first two that nobody knows yet go through at once: 12 s of waiting is more than the account allows
			Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; r.s.verbose = false; std::vector<HgtSpace *> a; std::vector<std::unique_ptr<Buf>> b; HgtSpace *d = hgtOpen(h, &e, {88, 88, {88}});
			auto send = [&](HgtSpace *s, uint32_t t) { b.emplace_back(new Buf(r, s, 0x10000, 1)); b.emplace_back(new Buf(r, s, 0x20000, 1)); spinPage(b.back()->p(), t); Buf &c = *b[b.size() - 2]; c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 140) - c.p()); c.put({MI(OP_BATCH_END, 0), 0}); };
			auto go = [&](HgtSpace *s, size_t i) { HgtBatch x{0x10000, b[i * 2]->at * 4}; CHECK(!hgtSubmit(h, s, &x, 1, &q)); };
			HgtSpace *calm = hgtOpen(h, &e, {99, 501, {99}}); uint64_t calmAt = 0; std::unique_ptr<Buf> cc(new Buf(r, calm, 0x10000, 1)); cc->store(0x10800, 1); CHECK(!cc->go(&q));      // and one of their user with tiny jobs now and then
			send(d, 5000); for (int i = 0; i < n; i++) { a.push_back(hgtOpen(h, &e, {100u + i, 501, {(uint8_t)i}})); send(a.back(), us); }
			const uint64_t t0 = r.s.t; uint64_t sent = 0, waits = 0; bool out = false; std::vector<uint64_t> had(n);
			while (r.s.t - t0 < 200000000000ull) { for (int i = 0; i < n; i++) if (!a[i]->dead && a[i]->submitted == a[i]->completed) { go(a[i], i + 1); had[i]++; }
				if (out && d->submitted == d->completed) { out = false; if (r.s.t - sent > 60000000) waits += r.s.t - sent; } if (!out && r.s.t - sent > 16000000) { sent = r.s.t; go(d, 0); out = true; } if (calm->submitted == calm->completed && r.s.t - calmAt > 100000000) { calmAt = r.s.t; HgtBatch x{0x10000, 24}; CHECK(!hgtSubmit(h, calm, &x, 1, &q)); } hgtPump(h); r.s.t += 500000; }
			int dead = 0; uint64_t least = ~0ull; for (int i = 0; i < n; i++) { dead += a[i]->dead; least = std::min(least, had[i]); }
			if (v) printf("  %d programs with jobs of %u ms beside a desktop: it waits %.0f %% of the time, %d stopped, the least job count of one %lu\n", n, us / 1000, (double)waits / (double)(r.s.t - t0) * 100, dead, least);
			CHECK(waits < (r.s.t - t0) * 6 / 10 && (n > 2 && us > 400000 ? dead <= n - 2 : !dead && least > 1)); for (HgtSpace *s : a) hgtClose(h, s); hgtClose(h, d); hgtClose(h, calm); b.clear(); cc.reset(); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // somebody starts a new program with an endless job again and again, while a desktop draws: a new honest program of the same user, and one with long jobs, still get their turn
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; r.s.verbose = false; h->unchecked = false; uint32_t pid = 1000; std::vector<HgtMem> mem;
		struct P { HgtSpace *s; HgtMem c, k; uint64_t sent; }; auto make = [&](uint32_t uid) { P p{}; p.s = hgtOpen(h, &e, {++pid, uid, {(uint8_t)pid, (uint8_t)(pid >> 8)}}); r.o.alloc(r.o.ctx, 2, &p.c); r.o.alloc(r.o.ctx, 1, &p.k); hgtMap(h, p.s, 0x10000, p.c.bus, 2); hgtMap(h, p.s, 0x20000, p.k.bus, 1); return p; };
		auto go = [&](P &p, uint32_t us) { spinPage((uint32_t *)p.k.cpu, us); uint32_t *x = copyGroups((uint32_t *)p.c.cpu, 0x20000, 0, 140); *x++ = MI(OP_BATCH_END, 0); *x++ = 0; HgtBatch b{0x10000, (uint32_t)((char *)x - (char *)p.c.cpu)}; CHECK(!hgtSubmit(h, p.s, &b, 1, &q)); p.sent = r.s.t; };
		auto idle = [](P &p) { return p.s->submitted == p.s->completed; }; auto end = [&](P &p) { hgtClose(h, p.s); r.o.free(r.o.ctx, &p.c); r.o.free(r.o.ctx, &p.k); };
		P desk = make(88), bad = make(501), hog = make(501), fresh = make(501), calm = make(501); uint64_t worst = 0; uint32_t hogs = 0, stops = 0; go(hog, 2500000); go(bad, 0); go(fresh, 5000);
		while (r.s.t < 120000000000ull) {
			if (idle(desk) && r.s.t - desk.sent > 16000000) go(desk, 5000);
			if (idle(calm) && r.s.t - calm.sent > 30000000) go(calm, 100);      // has used the least of all: nobody new starts from there
			if (bad.s->dead) { end(bad); bad = make(501); go(bad, 0); stops++; }
			if (idle(hog)) { hogs++; CHECK(!hog.s->dead); go(hog, 2500000); }
			if (idle(fresh)) { worst = std::max(worst, r.s.t - fresh.sent); end(fresh); r.s.t += 50000000; fresh = make(501); go(fresh, 5000); }
			hgtPump(h); r.s.t += 500000;
		}
		worst = std::max(worst, r.s.t - fresh.sent);
		if (v) printf("  a bad program started anew %u times in 2 minutes: another new one waits %lu ms at most, one with jobs of 2.5 s gets %u of them done\n", stops, worst / 1000000, hogs);
		CHECK(worst < 12000000000ull && hogs >= 5 && stops < 200);
		// thirty at once that have each had a job of 3 s while nobody waited, and then only endless ones
		std::vector<P> many; std::vector<int> had(30); for (int i = 0; i < 30; i++) many.push_back(make(501));
		end(hog); end(bad); end(fresh); for (P &p : many) go(p, 3000000); while (!hgtIdle(h)) { hgtPump(h); r.s.t += 1000000; }
		hog = make(501); bad = make(501); fresh = make(501); go(fresh, 5000); uint64_t from = r.s.t; worst = 0;
		while (r.s.t - from < 120000000000ull) {
			if (idle(desk) && r.s.t - desk.sent > 16000000) go(desk, 5000);
			for (int i = 0; i < 30; i++) if (idle(many[i])) { if (many[i].s->dead) { end(many[i]); many[i] = make(501); had[i] = 0; } go(many[i], 0); }
			if (idle(fresh)) { worst = std::max(worst, r.s.t - fresh.sent); end(fresh); r.s.t += 50000000; fresh = make(501); go(fresh, 5000); }
			hgtPump(h); r.s.t += 500000;
		}
		worst = std::max(worst, r.s.t - fresh.sent); if (v) printf("  thirty bad programs that had long jobs before: another new one waits %lu ms at most\n", worst / 1000000);
		CHECK(worst < 30000000000ull); for (P &p : many) end(p); for (P *p : {&bad, &hog, &fresh, &desk, &calm}) end(*p); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // the chip uses another client's directory for a job, though it had the right one when it was asked: from before the job, or from the middle of it. The job has failed before anything of it counts,
		// also those behind it on the ring; its client is out, and the one whose memory it was; a third client goes on. (What the job wrote is written: only the chip could prevent that.)
		for (int how = 0; how < 5; how++) {
			Rig r(v); Hgt *h = r.h.get(); uint64_t q; r.s.verbose = false; HgtSpace *a = open(r), *b = open(r), *c = open(r); static uint32_t wrong; static int left, mode; static uint32_t from, right; left = 0;
			{ Buf ca(r, a, 0x10000, 4), da(r, a, 0x40000, 1), db(r, b, 0x40000, 1), cb(r, b, 0x10000, 1), cc(r, c, 0x10000, 1), dc(r, c, 0x40000, 1);
			  cc.store(0x40000, 3); cc.go(&q); r.run(); cb.store(0x40000, 2); cb.go(&q); r.run(); ca.store(0x40000, 1); ca.go(&q); r.run(); CHECK(da.p()[0] == 1 && db.p()[0] == 2 && a->good == 1); const uint64_t resets = h->st.resets;
			  // 0: when the first batch starts; 1: after its first store; 2: when it has ended; 3: when the second one of the same turn starts, then the first job counts; 4: before the first job, right again when it has ended. (Wrong only between the two looks at the register: nobody would notice)
			  h->unchecked = false; wrong = b->pdPage * 4 << 10; right = a->pdPage * 4 << 10; left = how == 3 ? 2 : 1; mode = how; from = 0; static auto look = [](Sim *s) { const bool was = s->inBatch; s->step(); if (s->inBatch && !was && s->bbGG && s->reg[PP_DIR_BASE] != s->kernelDir) { from = s->bb; if (left > 1) left--, from = 0; } if (mode == 4 && !left && was && !s->inBatch && s->reg[PP_DIR_BASE] == wrong) { s->loadDir(right); s->left = right; s->tlb.clear(); mode = 5; } if (left && from && mode < 4 && (mode == 0 || mode == 3 ? s->inBatch : mode == 1 ? s->bb >= from + 16 : !s->inBatch)) { left = 0; s->loadDir(wrong); s->left = wrong; s->tlb.clear(); } };
			  h->ops.now = [](void *x) { look((Sim *)x); return ((Sim *)x)->t += 200; };
			  h->ops.delay = [](void *x, uint32_t us) { ((Sim *)x)->t += us * 1000ull; for (int i = 0; i < 32; i++) look((Sim *)x); };
			  h->ops.rd = [](void *x, uint32_t reg) { Sim *s = (Sim *)x; if (reg != RING_HEAD) look(s); const bool dead = s->dead; s->dead = true; const uint32_t v = s->rd(reg); s->dead = dead; return reg == RING_MI_MODE && !dead ? (v & ~MODE_IDLE) | (s->idle() || s->reg[reg] & STOP_RING ? MODE_IDLE : 0) : v; };
			  static HgtSpace *A; static Hgt *H; A = a; H = h; h->ops.wr = [](void *x, uint32_t reg, uint32_t v) { Sim *s = (Sim *)x; if (mode == 4 && left && reg == RING_TAIL && H->cur == A) { left = 0; s->loadDir(wrong); s->left = wrong; s->tlb.clear(); } s->wr(reg, v); };
			  const uint64_t was = a->good; for (uint32_t k = 0; k < 3; k++) { ca.at = 0; ca.sp = a; ca.va = 0x10000; HgtBatch x{0x10000 + k * 4096, 40}; uint32_t *p = ca.p() + k * 1024; const uint32_t w[] = {MI(OP_STORE_DW, 2), 0, 0x40000 + 8 * k, 7 + k, MI(OP_STORE_DW, 2), 0, 0x40004 + 8 * k, 7 + k, MI(OP_BATCH_END, 0), 0}; memcpy(p, w, sizeof w); CHECK(!hgtSubmit(h, a, &x, 1, &q)); }
			  cc.at = 0; cc.store(0x40000, 33); cc.go(&q); r.run(); h->ops = r.o;
			  if (v) printf("  a wrong directory, case %d: the first job wrote %u %u in its own memory, %u %u in the other's; jobs that count %lu, client %s, the other %s, runs seen %lu\n", how, da.p()[0], da.p()[1], db.p()[0], db.p()[1], a->good - was, a->dead ? "out" : "goes on", b->dead ? "out" : "goes on", h->st.wrongRuns);
			  CHECK(!left && a->dead && b->dead && !c->dead && a->good - was == (how == 3 ? 1u : 0u) && h->st.wrongRuns == 1 && h->st.resets == resets + 1 && dc.p()[0] == 33 && a->completed == a->submitted); }
			for (HgtSpace *s : {a, b, c}) hgtClose(h, s);
			hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // a client's thread has been asked for and hasn't started when its job is over: nobody else gets the engine before it has been reset, and that client is out
		Rig r(v); Hgt *h = r.h.get(); uint64_t q; r.s.verbose = false; HgtSpace *a = open(r), *b = open(r);
		{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1); for (uint32_t i = 1; i < 4; i++) { ca.at = cb.at = 0; ca.store(0x10800, i); ca.go(&q); cb.store(0x10800, i); cb.go(&q); r.run(); } CHECK(!h->st.spawnWaits && !a->dead);
		  ca.at = 0; ca.store(0x10800, 5); ca.go(&q); r.run(); const uint64_t resets = h->st.resets; r.s.spawner = true; cb.at = 0; cb.store(0x10800, 6); cb.go(&q); r.run();
		  CHECK(ca.p()[512] == 5 && cb.p()[512] == 6 && a->dead && !b->dead && h->st.spawns == 1 && h->st.resets == resets + 1 && !r.s.spawner); }
		hgtClose(h, a); hgtClose(h, b); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // bit 0 of the directory read as set around a job, once before it and once after it: the address is right and the register too when it's asked, so the job counts. If the register keeps saying it, it doesn't
		for (int stays = 0; stays < 2; stays++) for (uint32_t n = 1; n < 3; n++) {
			Rig r(v); Hgt *h = r.h.get(); uint64_t q; r.s.verbose = false; HgtSpace *a = open(r);
			{ Buf ca(r, a, 0x10000, 1); ca.store(0x10800, 1); ca.go(&q); r.run(); r.s.odd = n; r.s.oddStays = stays; ca.at = 0; ca.store(0x10800, 2); ca.go(&q); r.run();
			  CHECK(!r.s.odd && ca.p()[512] == 2 && a->dead == !!stays && a->good == (stays ? 1u : 2u) && h->st.oddDir == (stays ? 0u : 1u) && h->st.wrongRuns == (stays ? 1u : 0u)); }
			hgtClose(h, a); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // the chip's word on the directory comes late, after the breadcrumb: waited for. And an old one of the same client from before doesn't pass for a new one
		Rig r(v); Hgt *h = r.h.get(); uint64_t q; r.s.verbose = false; HgtSpace *a = open(r), *b = open(r); static Hgt *H; static bool never; static uint32_t keep, polls; H = h;
		{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1); ca.store(0x10800, 1); ca.go(&q); r.run(); cb.store(0x10800, 1); cb.go(&q); r.run(); const uint64_t dirs = h->st.badDir;
		  for (int n = 0; n < 2; n++) { never = n; keep = polls = 0;
			h->ops.delay = [](void *c, uint32_t us) { volatile uint32_t *d = (volatile uint32_t *)H->hws.cpu + HGT_HWS_DIR; Sim *s = (Sim *)c; s->t += us * 1000ull; for (int i = 0; i < 32; i++) s->step(); if (s->ctx != H->space[1].ctxGGTT) return; if (*d) keep = *d, *d = 0; if (++polls > 100 && !never) *d = keep; };
			ca.at = 0; ca.store(0x10800, 5u + n); ca.go(&q); r.run(); CHECK(a->dead == !!n && ca.p()[512] == (n ? 6u - 1 : 5u) && h->st.badDir == dirs + (n ? 2 : 0)); h->ops = r.o; cb.at = 0; cb.store(0x10800, 9); cb.go(&q); r.run(); CHECK(cb.p()[512] == 9); }
		  // and an old word of the same client, from before a reset, doesn't pass for a new one: with none coming it's tried twice, then the client is out
		  HgtSpace *c = open(r); { Buf cc(r, c, 0x10000, 1); cc.store(0x10800, 1); cc.go(&q); r.run(); CHECK(hgtReset(h)); r.s.mute = true; const uint64_t n = h->st.badDir; cc.at = 0; cc.store(0x10800, 2); cc.go(&q); r.run(); r.s.mute = false; CHECK(c->dead && cc.p()[512] == 1 && h->st.badDir == n + 2); } hgtClose(h, c); }
		hgtClose(h, a); hgtClose(h, b); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // the machine sleeps with jobs running and waiting; the chip comes back with nothing it knew
		for (int spin = 0; spin < 2; spin++) {
			Rig r(v); Hgt *h = r.h.get(); uint64_t q; HgtSpace *a = open(r), *b = open(r), *c = open(r);
			{ Buf ca(r, a, 0x10000, 4), cb(r, b, 0x10000, 1), da(r, a, 0x400000, 2), ta(r, a, 0x20000, 1), cc(r, c, 0x10000, 1), tc(r, c, 0x20000, 1);
			  h->unchecked = spin; copyPair(ta.p(), 0, 0x400000, 0x401000);
			  ca.store(0x400000, 5); ca.copy(ta, 0, 1); CHECK(!ca.go(&q)); r.run(); CHECK(da.p()[1024] == 5);
			  r.s.gpr[3] = 0xaaaa;                              // a's register
			  if (spin) { spinPage(tc.p(), 0); cc.at = (uint32_t)(copyGroups(cc.p(), 0x20000, 0, 140) - cc.p()); CHECK(!cc.go(&q)); hgtPump(h); CHECK(h->cur == c); }
			  ca.store(0x400000, 6); ca.copy(ta, 0, 1); CHECK(!ca.go(&q)); cb.store(0x10800, 7); CHECK(!cb.go(&q));
			  hgtSleep(h); CHECK(c->dead == !!spin && !hgtIdle(h) && r.s.gtt.size());
			  { int n = r.s.violations; for (int i = 0; i < 100; i++) { hgtPump(h); r.s.t += 50000; } CHECK(n == r.s.violations && !hgtIdle(h)); }
			  r.s.reg.clear(); r.s.reg[LCPLL_CTL] = 0x44000037; for (uint32_t &e : r.s.gtt) e = 0xdead0000; r.s.gtlb.clear(); r.s.tlb.clear(); memset(r.s.gpr, 0x5a, sizeof r.s.gpr); memset(r.s.pde, 0x5a, sizeof r.s.pde); r.s.ctx = 0;
			  CHECK(!hgtWake(h) && !hgtWake(h)); r.run();
			  CHECK(da.p()[1024] == 6 && cb.p()[512] == 7 && !a->dead && !b->dead && !h->st.badDir && !r.s.violations);
			  h->unchecked = true; ca.put({MI(OP_SRM, 1), 0x260c, 0x400110}); CHECK(!ca.go(&q)); r.run(); CHECK(da.p()[68] == 0xaaaa); }
			for (HgtSpace *s : {a, b, c}) hgtClose(h, s);
			CHECK(!hgtLeftovers(h)); for (uint32_t i = 0; i < BORDER + HGT_GUARD; i++) if (r.s.gtt[i] != 0xdead0000) { CHECK(!"the display's entries"); break; }
			hgtSleep(h); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
		Rig r(v); Hgt *h = r.h.get(); uint64_t q; HgtSpace *a = open(r); { Buf ca(r, a, 0x10000, 1); hgtSleep(h); r.s.reg[LCPLL_CTL] = ~0u; ca.store(0x10800, 1); CHECK(hgtWake(h) == HGT_ELOST && a->dead && ca.go(&q) == HGT_ELOST); }
		hgtClose(h, a); hgtStop(h);
	}
	{   // what one program may take: connections, jobs, memory for copies. Whoever is turned away because of others counts as waiting
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; h->unchecked = false; r.s.verbose = false;
		auto who = [](uint32_t pid, uint32_t uid) { HgtOwner o = {pid, uid, {}}; o.code[0] = (uint8_t)pid; return o; };
		std::vector<HgtSpace *> all; uint32_t of = 0;
		while (HgtSpace *s = hgtOpen(h, &e, who(100, 501))) all.push_back(s), of++;
		CHECK(of == HGT_OWN_SPACES && e == HGT_EFULL);
		for (uint32_t p = 101; p < 200; p++) while (HgtSpace *s = hgtOpen(h, &e, who(p, 501))) all.push_back(s);
		HgtSpace *desk = hgtOpen(h, &e, who(88, 88)); CHECK(all.size() > HGT_USER_SPACES * 3 / 4 + 20 && all.size() <= HGT_USER_SPACES && desk);
		{ Buf v1(r, desk, 0x10000, 1), d(r, desk, 0x400000, 1); std::vector<std::unique_ptr<Buf>> b; uint32_t got = 0, n = 0;
		  const uint32_t call = 0x31u << 23 | 1 << 22 | MI_BATCH_PPGTT | MI_BATCH_NON_SECURE;
		  for (HgtSpace *s : all) {                             // 8 MB of copy a job, from 40 KB of the client's
			Buf *c = new Buf(r, s, 0x10000, 2), *k = new Buf(r, s, 0x20000, 1), *z = new Buf(r, s, 0x40000, 8); for (Buf *x : {c, k, z}) b.emplace_back(x);
			spinPage(k->p(), 1500000); z->p()[8191] = MI(OP_BATCH_END, 0);
			c->at = (uint32_t)(copyGroups(c->p(), 0x20000, 0, 200) - c->p()); for (int i = 0; i < 250; i++) c->put({call, 0x40000});
			e = c->go(&q); got += !e; n++; CHECK(!e || e == HGT_EFULL); if (n > 60) break;
		  }
		  CHECK(got >= 3 && got < 10);
		  uint32_t pages = 0; for (uint8_t u : h->copyUsed) pages += u; CHECK(pages <= HGT_USER_COPY && pages > HGT_USER_COPY / 2);
		  v1.store(0x400000, 7); CHECK(!v1.go(&q)); uint64_t t0 = r.s.t; for (int i = 0; i < 50000 && d.p()[0] != 7; i++) { hgtPump(h); r.s.t += 100000; }
		  if (v) printf("  the desktop's job behind the copies of others: %lu ms\n", (r.s.t - t0) / 1000000);
		  CHECK(r.s.t - t0 < 1700000000);                       // the job that ran, not the others
		  r.run(); uint32_t jobs = 1; HgtSpace *s = all[0]; b[0]->at = (uint32_t)(copyGroups(b[0]->p(), 0x20000, 0, 200) - b[0]->p()); CHECK(!b[0]->go(&q)); while (jobs < 1000 && !(e = (b[0]->put({MI(OP_BATCH_END, 0), 0}), b[0]->go(&q)))) jobs++;
		  CHECK(e == HGT_EFULL && jobs == HGT_OWN_JOBS && !s->wantedAt); }
		r.run(); CHECK(!hgtLeftovers(h));
		{ // the same as others see it: the one turned away counts as waiting, so the limit is the short one
		  Buf c(r, all[0], 0x10000, 1), k(r, all[0], 0x20000, 1), w(r, desk, 0x10000, 1); r.s.t += 60000000000ull; spinPage(k.p(), 9000000); c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 200) - c.p()); CHECK(!c.go(&q));
		  for (int i = 0; i < 1000 && h->cur != all[0]; i++) { hgtPump(h); r.s.t += 1000000; } memset(h->copyUsed, 1, sizeof h->copyUsed); uint64_t t0 = r.s.t; uint32_t n = 0; w.store(0x10800, 3); uint32_t at = w.at;
		  while ((w.at = at, e = w.go(&q)) == HGT_EFULL && n++ < 20000) { hgtPump(h); r.s.t += 1000000; if (all[0]->dead) memset(h->copyUsed, 0, sizeof h->copyUsed); }
		  CHECK(!e && all[0]->dead && r.s.t - t0 < 3100000000ull); r.run(); }
		memset(h->copyUsed, 0, sizeof h->copyUsed);
		for (HgtSpace *s : all) hgtClose(h, s);
		hgtClose(h, desk); CHECK(!hgtLeftovers(h)); for (HgtProgram &p : h->program) CHECK(!p.refs && !p.jobs && !p.copy && !p.checks);
		hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // jobs just under the limit, from two programs: the one with short jobs gets half of the time, not one turn between two long jobs
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; HgtSpace *a[2] = {hgtOpen(h, &e, {10, 501, {1}}), hgtOpen(h, &e, {11, 501, {2}})}, *b = hgtOpen(h, &e, {12, 88, {3}});
		{ Buf c0(r, a[0], 0x10000, 1), c1(r, a[1], 0x10000, 1), k0(r, a[0], 0x20000, 1), k1(r, a[1], 0x20000, 1), cb(r, b, 0x10000, 1); Buf *c[2] = {&c0, &c1}; spinPage(k0.p(), 2900000); spinPage(k1.p(), 2900000);
		  uint64_t t0 = r.s.t, frames = 0, worst = 0, sent = 0, hog = 0;
		  while (r.s.t - t0 < 60000000000ull) {
			for (int i = 0; i < 2; i++) if (a[i]->submitted - a[i]->completed < 2) { c[i]->at = (uint32_t)(copyGroups(c[i]->p(), 0x20000, 0, 200) - c[i]->p()); if (c[i]->go(&q)) break; hog++; }
			if (b->submitted == b->completed) { if (sent) { frames++; if (r.s.t - sent > worst) worst = r.s.t - sent; } sent = r.s.t; cb.store(0x10800, 1); cb.go(&q); }
			hgtPump(h); r.s.t += 1000000;
		  }
		  if (v) printf("  beside two programs with jobs of 2.9 s: %lu short jobs in 60 s, the slowest after %lu ms; %lu long ones\n", frames, worst / 1000000, hog);
		  CHECK(frames > 5000 && worst < 6000000000ull && hog > 8 && !a[0]->dead && !a[1]->dead); r.run(); }
		for (HgtSpace *s : {a[0], a[1], b}) hgtClose(h, s);
		hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // the engine isn't kept idle for a program that has nothing to run, whatever it sends that is refused; one app's processes don't take a user's last places
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; h->unchecked = false; r.s.verbose = false; HgtSpace *a = hgtOpen(h, &e, {10, 501, {1}}), *s = hgtOpen(h, &e, {11, 501, {2}}), *n = hgtOpen(h, &e, {12, 88, {3}});
		{ Buf ca(r, a, 0x10000, 1), k(r, a, 0x20000, 1), cs(r, s, 0x10000, 1), cn(r, n, 0x10000, 1); cs.store(0x10800, 1); CHECK(!cs.go(&q)); r.run();
		  for (int round = 0; round < 2; round++) {             // the second time it is one with long jobs that waits: at most 20 ms after the helper's last real job
			spinPage(k.p(), 9500000); ca.at = (uint32_t)(copyGroups(ca.p(), 0x20000, 0, 200) - ca.p()); CHECK(!ca.go(&q)); r.run();
			cs.put({MI(3, 0)}); CHECK(cs.go(&q) == HGT_EREFUSED); Buf &c = round ? ca : cn; c.store(0x10800, 7); CHECK(!c.go(&q)); uint64_t t0 = r.s.t;
			for (int i = 0; i < 3000 && c.p()[512] != 7; i++) { cs.put({MI(3, 0)}); cs.go(&q); hgtPump(h); r.s.t += 1000000; }
			CHECK(c.p()[512] == 7 && r.s.t - t0 < 30000000);
			c.p()[512] = 0;
		  } }
		std::vector<HgtSpace *> all; for (uint32_t p = 20; p < 40; p++) while (HgtSpace *x = hgtOpen(h, &e, {p, 501, {4}})) all.push_back(x);
		HgtSpace *app = hgtOpen(h, &e, {50, 501, {5}}); CHECK(app); for (HgtSpace *x : all) hgtClose(h, x);
		for (HgtSpace *x : {a, s, n, app}) hgtClose(h, x);
		hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // a helper with one job every 15 ms can't keep the engine for itself (reviewer's J1): after another program's long job a desktop gets it at once if it is new or had one job of 60 ms,
		// and soon if all its jobs take 60 ms; another program with long jobs gets it once the engine has stood idle for a while. Helper's job: tiny, or 2 ms
		enum { NEW, ONE, STEADY, SMALL, HOG }; static const char *name[] = {"new", "had one job of 60 ms", "has had many of 60 ms", "had one of 5 ms", "had one of 2.9 s"};
		for (int kind = NEW; kind <= HOG; kind++) for (uint32_t busy : {0u, 2000u}) {
			Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; h->unchecked = false; r.s.verbose = false;
			HgtSpace *a = hgtOpen(h, &e, {100, 501, {1}}), *s = hgtOpen(h, &e, {101, 501, {2}}), *w = hgtOpen(h, &e, {300, kind == HOG ? 502u : 88u, {3}});
			{ Buf ca(r, a, 0x10000, 2), ka(r, a, 0x20000, 1), cs(r, s, 0x10000, 2), ks(r, s, 0x20000, 1), cw(r, w, 0x10000, 2), kw(r, w, 0x20000, 1);
			  auto spin = [&](Buf &c, Buf &k, uint32_t us) { spinPage(k.p(), us); c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 200) - c.p()); CHECK(!c.go(&q)); };
			  auto idle = [&] { while (!hgtIdle(h)) { hgtPump(h); r.s.t += 100000; } };
			  auto help = [&] { if (busy) spin(cs, ks, busy); else { cs.at = 0; cs.store(0x10800, 1); CHECK(!cs.go(&q)); } };
			  for (int i = 0; i < (kind == STEADY ? 20 : kind != NEW); i++) { spin(cw, kw, kind == SMALL ? 5000 : kind == HOG ? 2900000 : 60000); idle(); }
			  help(); idle(); spin(ca, ka, 9500000); while (!hgtIdle(h)) { hgtPump(h); r.s.t += 1000000; }
			  help(); cw.at = 0; cw.store(0x10800, 7); cw.p()[512] = 0; CHECK(!cw.go(&q)); const uint64_t t0 = r.s.t; uint64_t last = t0;
			  while (cw.p()[512] != 7 && r.s.t - t0 < 20000000000ull) { if (r.s.t - last > 15000000) { last = r.s.t; help(); } hgtPump(h); r.s.t += 500000; }
			  const uint64_t ms = (r.s.t - t0) / 1000000;
			  if (v) printf("  helper with a job of %u us every 15 ms: a program that %s waits %lu ms\n", busy ? busy : 10, name[kind], ms);
			  const uint32_t most[] = {10, 10, busy ? 300u : 200u, 10, busy ? 6100u : 200u};     // a tiny job counts as 0.5 to 1 ms: it is looked at no oftener
			  CHECK(ms < most[kind]); idle(); }
			for (HgtSpace *x : {a, s, w}) hgtClose(h, x);
			hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // the other side of it: a desktop that draws 60 times a second, 3 ms each, keeps half of the time beside two programs with jobs of 2.9 s, though the engine stands idle between its pictures
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; HgtSpace *a[2] = {hgtOpen(h, &e, {10, 501, {1}}), hgtOpen(h, &e, {11, 501, {2}})}, *b = hgtOpen(h, &e, {12, 88, {3}});
		{ Buf c0(r, a[0], 0x10000, 1), c1(r, a[1], 0x10000, 1), k0(r, a[0], 0x20000, 1), k1(r, a[1], 0x20000, 1), cb(r, b, 0x10000, 1), kb(r, b, 0x20000, 1); Buf *c[2] = {&c0, &c1}; spinPage(k0.p(), 2900000); spinPage(k1.p(), 2900000); spinPage(kb.p(), 3000);
		  const uint64_t t0 = r.s.t; uint64_t next = t0, frames = 0, hog = 0;
		  while (r.s.t - t0 < 60000000000ull) {
			for (int i = 0; i < 2; i++) if (a[i]->submitted - a[i]->completed < 2) { c[i]->at = (uint32_t)(copyGroups(c[i]->p(), 0x20000, 0, 200) - c[i]->p()); if (c[i]->go(&q)) break; hog++; }
			if (r.s.t >= next && b->submitted == b->completed) { next = r.s.t + 16600000; frames++; cb.at = (uint32_t)(copyGroups(cb.p(), 0x20000, 0, 200) - cb.p()); cb.go(&q); }
			hgtPump(h); r.s.t += 500000;
		  }
		  if (v) printf("  a desktop of 60 pictures a second beside two programs with jobs of 2.9 s: %lu pictures in 60 s, %lu long jobs\n", frames, hog);
		  CHECK(frames > 1400 && hog > 8); r.run(); }
		for (HgtSpace *s : {a[0], a[1], b}) hgtClose(h, s);
		hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // reviewer's fourth look: many processes of one user don't get more than one does, and their long jobs, each now and then, don't hold another user back: pictures of 5 and 60 ms
		for (uint32_t uid : {88u, 502u}) for (uint32_t mine : {5000u, 60000u}) {
			enum { N = 32 }; Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; const uint32_t theirs = mine == 5000 ? 48000 : 60000; std::vector<HgtSpace *> a; std::vector<std::unique_ptr<Buf>> c, k;
			HgtSpace *d = hgtOpen(h, &e, {1, uid, {1}}); for (uint32_t i = 0; i < N; i++) a.push_back(hgtOpen(h, &e, {100 + i, 501, {(uint8_t)(i + 2)}}));
			{ Buf cd(r, d, 0x10000, 1), kd(r, d, 0x20000, 1); spinPage(kd.p(), mine);
			  for (HgtSpace *s : a) { c.emplace_back(new Buf(r, s, 0x10000, 1)); k.emplace_back(new Buf(r, s, 0x20000, 1)); spinPage(k.back()->p(), theirs); }
			  auto go = [&](Buf &x) { x.at = (uint32_t)(copyGroups(x.p(), 0x20000, 0, 200) - x.p()); CHECK(!x.go(&q)); };
			  const uint64_t t0 = r.s.t; uint64_t sent = 0, worst = 0, frames = 0; uint32_t turn = 0;
			  while (r.s.t - t0 < 20000000000ull) {
				if (d->submitted == d->completed && r.s.t - sent > 16000000) { go(cd); sent = r.s.t; frames++; } else if (d->submitted != d->completed && r.s.t - sent > worst) worst = r.s.t - sent;
				if (mine == 5000) { for (uint32_t i = 0; i < N; i++) if (a[i]->submitted == a[i]->completed) go(*c[i]); }
				else { uint32_t busy = 0; for (HgtSpace *s : a) busy += s->submitted != s->completed; if (busy < 2 && a[turn]->submitted == a[turn]->completed) go(*c[turn]); if (busy < 2) turn = (turn + 1) % N; }
				hgtPump(h); r.s.t += 500000;
			  }
			  if (v) printf("  user %u, pictures of %u ms beside 32 processes of another with jobs of %u ms: %lu in 20 s, the slowest %lu ms\n", uid, mine / 1000, theirs / 1000, frames, worst / 1000000);
			  CHECK(worst < (mine == 5000 ? 120000000u : 400000000u) && frames > (mine == 5000 ? 250u : 60u)); r.run(); c.clear(); k.clear(); }
			hgtClose(h, d); for (HgtSpace *s : a) hgtClose(h, s);
			for (HgtUser &u : h->user) CHECK(!u.refs && !u.jobs);
			hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // after a user's long job, a new program of the same user waits half a second at most for one with short jobs; WindowServer doesn't, also if it had a long job itself
		for (int desk = 0; desk < 2; desk++) {
			Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; HgtSpace *a = hgtOpen(h, &e, {100, 501, {1}}), *s = hgtOpen(h, &e, {101, 501, {2}}), *w = hgtOpen(h, &e, {1, desk ? 88u : 501u, {3}});
			{ Buf ca(r, a, 0x10000, 1), ka(r, a, 0x20000, 1), cs(r, s, 0x10000, 1), ks(r, s, 0x20000, 1), cw(r, w, 0x10000, 1), kw(r, w, 0x20000, 1);
			  auto go = [&](Buf &c, Buf &k, uint32_t us) { spinPage(k.p(), us); c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 200) - c.p()); CHECK(!c.go(&q)); };
			  if (desk) { go(cw, kw, 1500000); r.run(); } go(cs, ks, 1000); r.run(); go(ca, ka, 6500000); r.run();
			  go(cs, ks, 4000); go(cw, kw, 3000); const uint64_t t0 = r.s.t; uint64_t last = t0;
			  while (w->submitted != w->completed && r.s.t - t0 < 20000000000ull) { if (s->submitted == s->completed && r.s.t - last > 18000000) { last = r.s.t; go(cs, ks, 4000); } hgtPump(h); r.s.t += 500000; }
			  if (v) printf("  after a long job, %s waits %lu ms\n", desk ? "WindowServer, which had one itself," : "a new program of the same user", (r.s.t - t0) / 1000000);
			  CHECK(r.s.t - t0 < (desk ? 20000000u : 530000000u)); r.run(); }
			for (HgtSpace *x : {a, s, w}) hgtClose(h, x);
			hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // the chip once says another directory than the one loaded (bit 0 set, once in 10 million changes, x2): nothing has run, the engine is reset and the client goes on. Twice in a row: it is out
		for (int times = 1; times < 3; times++) {
			Rig r(v); Hgt *h = r.h.get(); uint64_t q; HgtSpace *a = open(r), *b = open(r); static int left; r.s.verbose = false;
			{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1); ca.store(0x10800, 1); ca.go(&q); r.run(); cb.store(0x10800, 1); cb.go(&q); r.run(); const uint64_t resets = h->st.resets; left = times;
			  auto delay = h->ops.delay; static void (*real)(void *, uint32_t); real = delay; static Hgt *hh; hh = h; static uint32_t want; want = a->pdPage * 4 << 10;
			  h->ops.delay = [](void *c, uint32_t us) { real(c, us); volatile uint32_t *d = (volatile uint32_t *)hh->hws.cpu + HGT_HWS_DIR; if (left && *d == want && ((volatile uint32_t *)hh->hws.cpu)[HGT_HWS_CRUMB] == hh->crumb) { *d |= 1; left--; } };
			  ca.at = 0; ca.store(0x10800, 7); ca.go(&q); r.run(); h->ops.delay = delay;
			  CHECK(!left && h->st.badDir == (uint64_t)times && h->st.resets == resets + (uint64_t)times && a->dead == (times == 2) && ca.p()[512] == (times == 2 ? 1u : 7u));
			  cb.at = 0; cb.store(0x10800, 9); cb.go(&q); r.run(); CHECK(cb.p()[512] == 9 && !b->dead); }
			hgtClose(h, a); hgtClose(h, b); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // atomics in the level 3 cache are on, also after a reset and a sleep, but only if it has taken the split with a part for data
		for (int bad = 0; bad < 2; bad++) {
			Rig r(false); Hgt *h = r.h.get(); auto on = [&] { return !(r.s.reg[SCRATCH1] & SCRATCH1_L3_ATOMICS_DISABLE) && !(r.s.reg[ROW_CHICKEN3] & ROW3_L3_ATOMICS_DISABLE); };
			CHECK(on()); static bool lie; lie = bad;
			h->ops.rd = [](void *c, uint32_t reg) { uint32_t x = ((Sim *)c)->rd(reg); return lie && reg == L3CNTLREG2 ? x & ~(0x3fu << 21) : x; };
			r.s.reg[SCRATCH1] = 0; r.s.reg[ROW_CHICKEN3] = 0; CHECK(hgtReset(h) && on() == !bad); hgtSleep(h); CHECK(!hgtWake(h) && on() == !bad);
			lie = false; CHECK(hgtReset(h) && on() == !bad);        // refused once: off for good
			// two clients in turn try every way to change the split or the switch, with the parser and without it (then the chip ignores them); the simulated chip complains if a batch starts with atomics on and no part for data
			HgtSpace *a = open(r), *b = open(r); uint64_t q; const uint32_t before[] = {r.s.reg[L3SQCREG1], r.s.reg[L3CNTLREG2], r.s.reg[L3CNTLREG3], r.s.reg[SCRATCH1], r.s.reg[ROW_CHICKEN3], r.s.reg[SQ_CHICKEN_MBC]};
			{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1);
			  for (int parser = 0; parser < 2; parser++) { h->unchecked = !parser; for (uint32_t reg : {L3SQCREG1, L3CNTLREG2, L3CNTLREG3, SCRATCH1, ROW_CHICKEN3, SQ_CHICKEN_MBC}) for (int how = 0; how < 3; how++) for (Buf *x : {&ca, &cb}) {
				if (how == 0) x->put({MI(OP_LRI, 1), reg, reg == ROW_CHICKEN3 ? 1u << 22 : 0}); else if (how == 1) x->put({MI(OP_LRM, 1), reg, 0x10ff0}); else x->put({MI(0x2a, 1), 0x2600, reg});
				CHECK(x->go(&q) == (parser ? HGT_EREFUSED : HGT_OK)); r.run(); } }
			  h->unchecked = false; ca.store(0x10800, 5); CHECK(!ca.go(&q)); r.run(); CHECK(ca.p()[512] == 5); }
			{ int i = 0; for (uint32_t reg : {L3SQCREG1, L3CNTLREG2, L3CNTLREG3, SCRATCH1, ROW_CHICKEN3, SQ_CHICKEN_MBC}) CHECK(r.s.reg[reg] == before[i++]); }
			hgtClose(h, a); hgtClose(h, b);
			hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // the mixed run x2 of 2026-12-23, two hours in: a program with endless shaders every 150 s, another stopped every 270 s, both the same user's, whose other programs come and go. None of those is ever
		// refused, nor WindowServer. Then ten bad programs, each starting again as soon as it can, for ten minutes: the same. Then somebody with a new program each time, for ten minutes
		static const char *name[] = {"two bad programs, two hours", "ten bad programs, ten minutes", "a new program each time, ten minutes"};
		for (int kind = 0; kind < 3; kind++) {
			Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; r.s.verbose = false; h->unchecked = false; uint32_t pid = 1000, refused = 0, desk = 0, fresh = 0, n = 0; uint64_t worst = 0, lost = 0;
			auto one = [&](uint32_t uid, uint8_t c0, uint8_t c1, uint32_t us, HgtSpace *wait, bool *in) { HgtSpace *a = hgtOpen(h, &e, {++pid, uid, {c0, c1}}); *in = a; if (!a) return; const uint64_t t0 = r.s.t;
				{ Buf c(r, a, 0x10000, 1), k(r, a, 0x20000, 1), w(r, wait, 0x30000, 1); spinPage(k.p(), us); c.at = (uint32_t)(copyGroups(c.p(), 0x20000, 0, 140) - c.p()); c.go(&q); hgtPump(h);
				  if (us == ~0u) { w.store(0x30800, 1); w.go(&q); const uint64_t t1 = r.s.t; while (wait->submitted != wait->completed) { hgtPump(h); r.s.t += 1000000; } if (r.s.t - t1 > worst) worst = r.s.t - t1; lost += r.s.t - t0; } r.run(); }
				hgtClose(h, a); };
			HgtSpace *ws = hgtOpen(h, &e, {88, 88, {88}}); bool in;
			for (uint8_t k = 0; k < 4; k++) one(501, 1, k, 1000, ws, &in);         // programs of the user's that have worked
			const uint64_t start = r.s.t, end = start + (kind ? 600ull : 7200ull) * 1000000000; uint64_t due[10] = {}, step = 0;
			while (r.s.t < end) {
				for (uint8_t k = 0; k < (kind == 0 ? 2 : kind == 1 ? 10 : 1); k++) if (r.s.t >= due[k]) { const uint32_t c = kind == 2 ? fresh + 10 : k; one(501, (uint8_t)(2 + (c >> 8)), (uint8_t)c, ~0u, ws, &in); if (in) { n++; fresh++; } due[k] = r.s.t + (kind == 0 ? k ? 270ull : 150ull : 1ull) * 1000000000; }
				one(501, 1, (uint8_t)(step % 4), 1000, ws, &in); refused += !in; one(88, 88, 1, 1000, ws, &in); desk += !in; step++; r.s.t += 1000000000;
			}
			if (v) printf("  %s: %u jobs stopped, %.1f %% of the time lost, the longest wait of WindowServer %lu ms; the user's other programs refused %u of %lu times, WindowServer's %u\n", name[kind], n, 100.0 * (double)lost / (double)(r.s.t - start), worst / 1000000, refused, step, desk);
			CHECK(!refused && !desk && worst < 3300000000ull && lost * 8 < r.s.t - start && !ws->dead);
			hgtClose(h, ws); CHECK(!hgtLeftovers(h)); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
		}
	}
	{   // checking outside the lock: a client whose batch is being read keeps its pages, others go on; its time is charged, also when the job is refused
		Rig r(v); Hgt *h = r.h.get(); int e; uint64_t q; h->unchecked = false; r.s.verbose = false; HgtSpace *a = hgtOpen(h, &e, {10, 501, {1}}), *a2 = hgtOpen(h, &e, {10, 501, {1}}), *b = hgtOpen(h, &e, {11, 501, {2}});
		{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1); HgtCheck *c, *c2; HgtBatch ba{0x10000, 24}; ca.store(0x10800, 1); ca.put({MI(OP_BATCH_END, 0), 0});
		  CHECK(!hgtCheckBegin(h, a, &ba, 1, &c) && hgtCheckBegin(h, a, &ba, 1, &c2) == HGT_EFULL && hgtCheckBegin(h, a2, &ba, 1, &c2) == HGT_EFULL && !hgtTryQuiesce(h, a));
		  cb.store(0x10800, 2); CHECK(!cb.go(&q)); r.run(); CHECK(cb.p()[512] == 2);
		  hgtCheck(h, c); CHECK(!hgtCheckEnd(h, c, &q) && hgtTryQuiesce(h, a)); r.run(); CHECK(ca.p()[512] == 1 && a->prog == a2->prog);
		  uint64_t used = a->prog->used; ca.at = 0; ca.put({MI(3, 0)}); CHECK(ca.go(&q) == HGT_EREFUSED && a->prog->used > used && !a->prog->copy);
		  CHECK(!hgtCheckBegin(h, a, &ba, 1, &c)); h->closing = true; hgtCheck(h, c); CHECK(hgtCheckEnd(h, c, &q) == HGT_ELOST && !h->checks && hgtCheckBegin(h, a, &ba, 1, &c) == HGT_ELOST); }
		for (HgtSpace *s : {a, a2, b}) hgtClose(h, s);
		CHECK(!hgtLeftovers(h)); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // no memory in the middle of a map: what was mapped before counts, and the directory is read again
		Rig r(v); Hgt *h = r.h.get(); uint64_t q; HgtSpace *a = open(r); static int left; static bool (*real)(void *, uint32_t, HgtMem *); real = r.o.alloc;
		{ Buf c(r, a, 0x10000, 1), d(r, a, 0x20000, 2); c.store(0x20000, 1); c.go(&q); r.run(); left = 1; h->ops.alloc = [](void *x, uint32_t n, HgtMem *m) { return left-- > 0 && real(x, n, m); };
		  CHECK(hgtMap(h, a, 0x7ff000, d.m.bus, 2) == HGT_ENOMEM); h->ops.alloc = real; CHECK(!hgtMap(h, a, 0x7ff000, d.m.bus, 1)); c.store(0x7ff000, 9); c.go(&q); r.run(); CHECK(d.p()[0] == 9); }
		hgtClose(h, a); hgtStop(h); CHECK(!r.s.allocs && !r.s.violations);
	}
	{   // the clearing job lies somewhere else each time, its commands where no client's thread can write, and the TLB must have been emptied
		Rig r(v); Hgt *h = r.h.get(); uint64_t q; HgtSpace *a = open(r), *b = open(r); std::set<uint32_t> places, marks;
		{ Buf ca(r, a, 0x10000, 1), cb(r, b, 0x10000, 1); for (int i = 0; i < 100; i++) { Buf &c = i & 1 ? ca : cb; c.store(0x10800, 1); c.go(&q); r.run(); places.insert(h->euVa); marks.insert(h->mark); } }
		CHECK(places.size() > 95 && marks.size() == 100 && h->st.clears >= 100 && !h->st.reclears); uint32_t tables = 0; for (HgtMem &m : h->space[0].pt) tables += m.cpu != nullptr; CHECK(tables == 1);
		h->ops.rd = [](void *c, uint32_t reg) { uint32_t x = ((Sim *)c)->rd(reg); return reg == RING_INSTPM ? x | SYNC_FLUSH : x; };
		{ Buf ca(r, h->cur == a ? b : a, 0x10000, 1); ca.store(0x10800, 5); ca.go(&q); for (int i = 0; i < 1000 && !hgtIdle(h); i++) hgtPump(h); CHECK(ca.p()[512] == 0 && h->lost); }
		h->ops.rd = r.o.rd; hgtClose(h, a); hgtClose(h, b); hgtStop(h);
	}
	{   // tiled memory isn't swizzled, whatever the driver before us left, also after a reset
		Sim s; HgtOps o = s.ops(); std::unique_ptr<Hgt> h{new Hgt()}; s.reg[ARB_MODE] = ARB_MODE_SWIZZLE | 1; s.reg[TILECTL] = 0xf01;
		CHECK(!hgtStart(h.get(), &o, (uint64_t)BORDER << 12) && s.reg[ARB_MODE] == 1 && s.reg[TILECTL] == 0xf00);
		s.reg[ARB_MODE] |= ARB_MODE_SWIZZLE; h->unchecked = true; int e; HgtSpace *a = hgtOpen(h.get(), &e); uint64_t q; HgtMem m; o.alloc(o.ctx, 1, &m); hgtMap(h.get(), a, 0x10000, m.bus, 1);
		((uint32_t *)m.cpu)[0] = MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT; ((uint32_t *)m.cpu)[1] = 0x10000; HgtBatch b{0x10000, 8}; hgtSubmit(h.get(), a, &b, 1, &q);
		for (int i = 0; i < 2000000 && !hgtIdle(h.get()); i++) { hgtPump(h.get()); s.t += 50000; }
		CHECK(a->dead && s.reg[ARB_MODE] == 1); hgtClose(h.get(), a); o.free(o.ctx, &m); hgtStop(h.get()); CHECK(!s.violations && s.reg[TILECTL] == 0xf01);
		*h = Hgt{}; s.reg[FENCE0 + 7 * 8] = FENCE_VALID; CHECK(!hgtStart(h.get(), &o, (uint64_t)BORDER << 12) && s.reg[TILECTL] == 0xf01); hgtStop(h.get()); CHECK(s.reg[TILECTL] == 0xf01);
	}
	{   // the parser between client and chip
		Rig r(v);
		r.h->unchecked = false;
		HgtSpace *a = open(r), *b = open(r);
		uint64_t q;
		{
			Buf ca(r, a, 0x10000, 4), da(r, a, 0x400000, 1), cb(r, b, 0x10000, 1);
			ca.store(0x400000, 5); CHECK(!ca.go(&q));               // the batch is changed after the submit: the copy runs
			ca.p()[3] = 6; r.run(); CHECK(da.p()[0] == 5);
			ca.put({MI(OP_SRM, 1), GTIMR, 0x400000}); CHECK(ca.go(&q) == HGT_EREFUSED);
			ca.store(0x10800, 1); ca.put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10000}); CHECK(ca.go(&q) == HGT_EREFUSED && !a->dead);
			HgtBatch none{0x7000000, 64}; CHECK(hgtSubmit(r.h.get(), a, &none, 1, &q) == HGT_EREFUSED);
			// loads by the ring between the pieces: an indirect draw's register, copied by way of another, stored again
			da.p()[1] = 0x1234; ca.store(0x400010, 9);
			ca.put({MI(OP_LRM, 1), 0x2608, 0x400004, MI(0x2a, 1), 0x2608, 0x2430, MI(OP_LRI, 1), 0x243c, 77, MI(OP_SRM, 1), 0x2430, 0x400008, MI(OP_SRM, 1), 0x243c, 0x40000c});
			CHECK(!ca.go(&q)); r.run(); CHECK(da.p()[2] == 0x1234 && da.p()[3] == 77 && da.p()[4] == 9);
			// many jobs with many loads: ring and copies wrap round, everything comes back
			for (uint32_t i = 0; i < 400; i++) {
				uint32_t n = i % 7 * 100; for (uint32_t k = 0; k < n; k++) ca.put({MI(OP_LRI, 1), 0x2600, k});
				ca.put({MI(OP_LRI, 1), 0x2604, i}); ca.put({MI(OP_SRM, 1), 0x2604, 0x400000 + 4 * i});
				int e; while ((e = ca.go(&q)) == HGT_EFULL) { r.run(); break; } if (e && e != HGT_EFULL) { CHECK(!"submit"); break; }
				if (i % 50 == 0) { cb.store(0x10800, i); cb.go(&q); }
				if (i % 60 == 59) { r.run(); CHECK(da.p()[i] == i); }
			}
			r.run(); uint32_t used = 0; for (uint8_t u : r.h->copyUsed) used += u; CHECK(!used && !a->dead);
			// an address the driver has taken back isn't read
			hgtUnmap(r.h.get(), a, 0x10000, 4); CHECK(ca.go(&q) == HGT_EREFUSED);
			hgtClose(r.h.get(), a); hgtClose(r.h.get(), b);
		}
		hgtStop(r.h.get());
		CHECK(!r.s.allocs && !r.s.violations && !r.s.privileged);
	}
	printf("%s\n", fails ? "hgt: FAILED" : "hgt: all passed");
	return fails != 0;
}
