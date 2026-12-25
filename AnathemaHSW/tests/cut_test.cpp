// A long job doesn't keep others waiting until its end: other programs run between two of its dispatches, and between two parts of one long dispatch. On the simulated chip.
// c++ -std=gnu++17 -g cut_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp && ./a.out [-v]. With -DWHOLE_JOBS it builds with the driver as it was before (79ea06a2) and fails. SPDX-License-Identifier: MIT
#define HGT_TESTS
#include "sim.h"
#include "../hgt_parse.h"
#include <memory>
#include <algorithm>
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); fails++; } } while (0)
static const uint64_t MS = 1000000;
struct Rig {
	Sim s; HgtOps o; std::unique_ptr<Hgt> h{new Hgt()}; uint32_t pids = 100;
	Rig() { o = s.ops(); CHECK(!hgtStart(h.get(), &o, (uint64_t)BORDER << 12)); }
	~Rig() { CHECK(!hgtLeftovers(h.get())); hgtStop(h.get()); CHECK(!s.allocs && !s.violations && !s.privileged); }
	void tick(uint64_t ns = 500000) { hgtPump(h.get()); s.t += ns; }
};
// A program with commands at 0x100000, a page of shaders at 0x20000 and one of data at 0x30000
struct Prog {
	Rig &r; Hgt *h; HgtSpace *s; HgtMem c{}, k{}, d{}; uint32_t *p; uint64_t q = 0, sent = 0;
	Prog(Rig &r, uint32_t uid, uint32_t pages = 64) : r(r), h(r.h.get()) {
		int e; const uint32_t pid = ++r.pids; s = hgtOpen(h, &e, {pid, uid, {(uint8_t)pid, (uint8_t)(pid >> 8)}}); if (!s) { printf("open %d\n", e); exit(1); }
		r.o.alloc(r.o.ctx, pages, &c); r.o.alloc(r.o.ctx, 1, &k); r.o.alloc(r.o.ctx, 1, &d); hgtMap(h, s, 0x100000, c.bus, pages); hgtMap(h, s, 0x20000, k.bus, 1); hgtMap(h, s, 0x30000, d.bus, 1); p = (uint32_t *)c.cpu; }
	~Prog() { if (s) hgtClose(h, s); for (HgtMem *m : {&c, &k, &d}) r.o.free(r.o.ctx, m); }
	uint32_t data(uint32_t i) { return ((volatile uint32_t *)d.cpu)[i]; }
	void put(std::initializer_list<uint32_t> l) { for (uint32_t v : l) *p++ = v; }
	void store(uint32_t i, uint32_t v) { put({MI(OP_STORE_DW, 2), 0, 0x30000 + i * 4, v}); }
	void spin(uint32_t us, uint32_t groups = 140) { spinPage((uint32_t *)k.cpu, us); p = copyGroups(p, 0x20000, 0, groups); }
	void again(uint32_t groups = 140) { put({GPGPU_WALKER | 9, 0, 1u << 30, 0, groups, 0, 1, 0, 1, 0xffff, ~0u, MEDIA_STATE_FLUSH, 0}); }       // one more dispatch that says nothing else
	void go() { put({MI(OP_BATCH_END, 0), 0}); HgtBatch b{0x100000, (uint32_t)((char *)p - (char *)c.cpu)}; p = (uint32_t *)c.cpu; const int e = hgtSubmit(h, s, &b, 1, &q); if (e) printf("submit %d\n", e); CHECK(!e); sent = r.s.t; }
	bool busy() { return s->submitted != s->completed; }
	void end() { while (busy()) r.tick(); }
};
// Small jobs, one at a time, 60 a second: the longest wait of one. For as long as `on` says
template <class F> static uint64_t desk(Rig &r, Prog &d, F on, uint64_t *count = nullptr)
{
	uint64_t worst = 0, next = r.s.t; uint32_t n = 0; bool out = false;
	while (on() || out) {
		if (out && !d.busy()) { out = false; worst = std::max(worst, r.s.t - d.sent); CHECK(d.data(0) == n && !d.s->dead); }
		if (!out && r.s.t >= next && on()) { d.store(0, ++n); d.go(); out = true; next = r.s.t + 16 * MS; }
		r.tick();
	}
	if (count) *count = n;
	return worst;
}

int main(int argc, char **)
{
	const bool v = argc > 1;
	for (int n = 1; n <= 2; n++) {   // twenty dispatches of 0.2 s in one job, or in two jobs one behind the other
		Rig r; Prog a(r, 501), b(r, 88);
		for (int k = 0; k < n; k++) { a.spin(200000); for (int i = 1; i < 20; i++) a.again(); a.go(); }
		const uint64_t t0 = r.s.t, worst = desk(r, b, [&] { return a.busy(); });
		if (v) printf("  %d jobs of 20 dispatches of 0.2 s: the other waits %lu ms at most, they are done after %lu ms, %s\n", n, worst / MS, (r.s.t - t0) / MS, a.s->dead ? "stopped" : "not stopped");
		CHECK(worst < 250 * MS && !a.s->dead && r.s.walks == 20u * n && a.s->good == (uint64_t)n && r.s.t - t0 < 9000 * MS * n);
	}
	for (int seen = 0; seen < 2; seen++) {   // one dispatch of 3 s in many groups, from a program that nobody knows and from one that has had such
		Rig r; r.s.byGroup = true; Prog a(r, 501), b(r, 88); const uint32_t groups = 65536;
		for (int i = 0; i < seen; i++) { a.spin(6409, groups); a.go(); a.end(); }
		r.s.groups = 0; a.spin(6409, groups); a.go();
		const uint64_t worst = desk(r, b, [&] { return a.busy(); });
		if (v) printf("  one dispatch of 3 s in 65536 groups%s: the other waits %lu ms at most, %lu groups, %s\n", seen ? ", again" : "", worst / MS, r.s.groups, a.s->dead ? "stopped" : "not stopped");
		CHECK(worst < 80 * MS && !a.s->dead && r.s.groups == groups);
	}
	{   // four programs with jobs of 2.9 s in 64 dispatches, which can't be cut finer than 45 ms: not each picture of a desktop waits for one of those
		Rig r; Prog b(r, 88); std::vector<std::unique_ptr<Prog>> a; for (int i = 0; i < 4; i++) a.emplace_back(new Prog(r, 501));
		uint64_t n = 0, worst = 0, next = 0, had = 0; bool out = false; const uint64_t t0 = r.s.t;
		while (r.s.t - t0 < 30000 * MS) {
			for (auto &x : a) if (!x->busy()) { x->spin(45300); for (int i = 1; i < 64; i++) x->again(); x->go(); had++; }
			if (out && !b.busy()) { out = false; n++; worst = std::max(worst, r.s.t - b.sent); next = std::max(r.s.t, b.sent + 16 * MS); }
			if (!out && r.s.t >= next) { b.spin(5000); b.go(); out = true; }
			r.tick();
		}
		if (v) printf("  a desktop beside four programs with dispatches of 45 ms: %lu pictures a second, the slowest %lu ms, %lu of their jobs begun\n", n / 30, worst / MS, had);
		CHECK(n / 30 >= 34 && worst < 120 * MS && had >= 7); for (auto &x : a) { CHECK(!x->s->dead); hgtLeave(r.h.get(), x->s); }
	}
	{   // registers and state of the job are still there after others ran in between, and its commands run in order; the other changes the same registers and has a dispatch of its own
		Rig r; Prog a(r, 501), b(r, 88); enum { N = 12 };
		a.put({MI(OP_LRI, 1), 0x2600, 0xabc}); a.spin(20000); a.put({MI(OP_SRM, 1), 0x2600, 0x30100});
		for (uint32_t i = 1; i < N; i++) { a.store(i, i); a.put({MI(OP_LRI, 1), 0x2604, i}); a.again(); a.put({MI(OP_SRM, 1), 0x2604, 0x30100 + i * 4}); }
		a.put({MI(OP_LRI, 3), 0x2608, HP_MARK, 0x260c, 77, MI(OP_SRM, 1), 0x2608, 0x30204, MI(OP_SRM, 1), 0x260c, 0x30208}); a.put({MI(OP_SRM, 1), 0x2600, 0x30200}); a.go();
		uint32_t between = 0;
		while (a.busy()) { b.put({MI(OP_LRI, 3), 0x2600, 1, 0x2604, 2}); b.spin(100); b.go(); while (b.busy()) r.tick(100000); between += a.busy(); }
		for (uint32_t i = 1; i < N; i++) CHECK(a.data(i) == i && a.data(64 + i) == i);
		CHECK(a.data(64) == 0xabc && a.data(128) == 0xabc && a.data(129) == HP_MARK && a.data(130) == 77 && !a.s->dead);
		if (v) printf("  another program's job ran %u times inside of one\n", between);
		CHECK(between >= N / 2);
	}
#ifndef WHOLE_JOBS
	for (int on = 0; on < 2; on++) {   // the test switch: a whole change of client at each cut, dispatches in four, though nobody else is there. Off as the driver starts
		Rig r; CHECK(!r.h->everyCut); r.h->everyCut = on; Prog a(r, 501); a.spin(1000); for (int i = 1; i < 30; i++) a.again(); a.store(0, 7); a.store(1, 8); a.go(); a.end(); a.spin(1000); a.go(); a.end();
		if (v) printf("  switch %s: %lu changes, %d clearings, %lu parts\n", on ? "on" : "off", r.h->st.switches, r.s.clears, r.h->st.parts);
		CHECK(a.data(1) == 8 && r.s.walks == (on ? 124u : 31u) && a.s->good == 2 && (on ? r.s.clears == 124 && r.h->st.switches == 247 && r.h->st.parts == 125 && r.h->st.cuts == 123 : r.s.clears == 1 && r.h->st.switches == 1 && !r.h->st.cuts));
	}
#endif
	{   // killed between two dispatches: gone after the one that runs, nothing left behind, the others go on
		Rig r; Prog b(r, 88); uint64_t t0;
		{ Prog a(r, 501); a.spin(40000); for (int i = 1; i < 100; i++) a.again(); a.go(); for (int i = 0; i < 100; i++) r.tick(); b.store(0, 1); b.go(); t0 = r.s.t; hgtLeave(r.h.get(), a.s); }
		CHECK(r.s.t - t0 < 60 * MS); b.end(); const uint64_t walks = r.s.walks; if (v) printf("  killed: gone after %lu ms, %lu of its 100 dispatches ran, %lu resets\n", (r.s.t - t0) / MS, walks, r.h->st.hangs);
		CHECK(b.data(0) == 1 && walks < 10 && !r.h->st.hangs);
	}
	{   // the PC sleeps between two dispatches: it doesn't wait for the job's end, and the job goes on after it with its state
		Rig r; Prog a(r, 501); a.put({MI(OP_LRI, 1), 0x2600, 0xabc}); a.spin(200000); for (int i = 1; i < 30; i++) a.again(); a.put({MI(OP_SRM, 1), 0x2600, 0x30000}); a.go(); for (int i = 0; i < 700; i++) r.tick();
		const uint64_t t0 = r.s.t; hgtSleep(r.h.get()); const uint64_t took = r.s.t - t0; memset(r.s.gpr, 0, sizeof r.s.gpr); CHECK(!hgtWake(r.h.get())); if (!a.s->dead) a.end();
		if (v) printf("  asleep after %lu ms, then the rest: %lu of 30 dispatches, %s\n", took / MS, r.s.walks, a.s->dead ? "stopped" : "not stopped");
		CHECK(took < 250 * MS && r.s.walks == 30 && a.data(0) == 0xabc && !a.s->dead);
	}
	{   // the fourth of its dispatches never ends: the job is stopped, others go on, and its other jobs are gone with it
		Rig r; Prog a(r, 501), b(r, 88); a.spin(30000); a.again(); a.again(); const uint32_t at = (uint32_t)(a.p - (uint32_t *)a.c.cpu);
		copyPair((uint32_t *)a.k.cpu, 1, 0x400000, 0x400000); for (uint32_t i = 0; i < sizeof kSpin / 4; i++) ((uint32_t *)a.k.cpu)[i] = kSpin[i];
		a.put({MEDIA_CURBE_LOAD | 2, 0, 64, 0x800}); a.again(); a.again(); CHECK(at); a.go(); a.store(5, 5); a.go();
		uint64_t count; const uint64_t worst = desk(r, b, [&] { return a.busy(); }, &count);
		if (v) printf("  its fourth dispatch never ends: the other waits %lu ms at most, %lu dispatches ran, %lu jobs of the other, %lu hangs, %x\n", worst / MS, r.s.walks, count, r.h->st.hangs, a.data(5));
		CHECK(worst > 2900 * MS && worst < 3200 * MS && a.s->dead && a.s->good == 0 && a.data(5) == 0 && r.s.walks == 4 && count > 3 && r.h->st.hangs == 1);
	}
	{   // memory taken back while a long job runs: the wait is for the dispatch that runs, not for the job
		Rig r; Prog a(r, 501); a.spin(100000); for (int i = 1; i < 20; i++) a.again(); a.go(); for (int i = 0; i < 300; i++) r.tick();
		const uint64_t t0 = r.s.t; while (!hgtTryQuiesce(r.h.get(), a.s)) r.tick(); const uint64_t took = r.s.t - t0; CHECK(took < 120 * MS && a.busy()); a.end(); CHECK(a.s->good == 1 && r.s.walks == 20);
		if (v) printf("  memory taken back after %lu ms\n", took / MS);
	}
	{   // the same with a job of many short dispatches, of which the next ones would go on the ring while it waits
		Rig r; Prog a(r, 501, 64); a.spin(500); for (int i = 1; i < 4000; i++) a.again(); a.go(); for (int i = 0; i < 300; i++) r.tick();
		const uint64_t t0 = r.s.t, had = r.s.walks; while (!hgtTryQuiesce(r.h.get(), a.s)) r.tick(); const uint64_t took = r.s.t - t0; CHECK(had > 100 && took < 16 * MS && a.busy()); a.end(); CHECK(a.s->good == 1 && r.s.walks == 4000);
		if (v) printf("  the same after %lu dispatches of 0.5 ms: after %lu ms\n", had, took / MS);
	}
	{   // alone: a program with much to do is hardly slower for it, though somebody looks at the engine every millisecond only
		for (uint32_t us : {100u, 5000u}) {
			Rig r; Prog a(r, 501, 512); const uint32_t n = us == 100 ? 10000 : 400; a.spin(us); for (uint32_t i = 1; i < n; i++) a.again(); a.go(); const uint64_t t0 = r.s.t;
			while (a.busy()) { for (uint64_t e = r.s.t + MS; r.s.t < e; r.s.t += 5000) for (int i = 0; i < 4; i++) r.s.step(); hgtPump(r.h.get()); }
			const double more = ((double)(r.s.t - t0) / ((double)n * us * 1000) - 1) * 100;
			if (v) printf("  alone, %u dispatches of %u us: %.1f %% longer than they take, in %lu parts\n", n, us, more, r.h->st.parts);
			CHECK(more < 7 && r.s.walks == n);          // most of it is the simulated chip: a command each 1.25 us
		}
	}
	{   // alone, one dispatch of groups that take 3 ms each: its parts follow each other without waiting for the last group of the one before (on the HD 4600 7 % were lost to that)
		Rig r; r.s.byGroup = true; Prog a(r, 501); const uint64_t t0 = r.s.t; for (int i = 0; i < 5; i++) { a.spin(3226, 30000); a.go(); while (a.busy()) { for (uint64_t e = r.s.t + 100000; r.s.t < e; r.s.t += 5000) for (int k = 0; k < 4; k++) r.s.step(); hgtPump(r.h.get()); } }
		const double more = ((double)(r.s.t - t0) / (5 * 30000 / 140. * 3226000) - 1) * 100;
		if (v) printf("  alone, dispatches of 0.7 s in groups of 3 ms: %.1f %% longer than they take, %lu parts\n", more, r.h->st.parts);
		CHECK(more < 1.5 && r.s.groups == 150000 && r.h->st.parts > 50);
	}
	{   // the same with groups of 120 ms, and others come: they wait for the groups that run, nobody is stopped for them, and a kill, a sleep and memory taken back in the middle are all right
		for (int how = 0; how < 6; how++) {
			Rig r; r.s.byGroup = true; Prog b(r, 88); std::unique_ptr<Prog> a(new Prog(r, 501)); a->spin(120000, 4480); a->go(); uint64_t worst = 0; const uint64_t t0 = r.s.t;
			while (r.s.t - t0 < 700 * MS) r.tick();
			const uint64_t t1 = r.s.t;
			if (how == 0) worst = desk(r, b, [&] { return a->busy(); });
			if (how == 1) { hgtSleep(r.h.get()); worst = r.s.t - t1; CHECK(!a->s->dead && !hgtWake(r.h.get())); a->end(); }
			if (how == 2) { while (!hgtTryQuiesce(r.h.get(), a->s)) r.tick(); worst = r.s.t - t1; a->end(); }
			if (how == 3) { b.store(0, 5); b.go(); hgtLeave(r.h.get(), a->s); b.end(); worst = r.s.t - t1; a.reset(); }
			if (how == 4) { hgtLeave(r.h.get(), a->s); a->end(); worst = r.s.t - t1; }
			HgtMem m{}; if (how == 5) { r.o.alloc(r.o.ctx, 1, &m); CHECK(!hgtMap(r.h.get(), a->s, 0x50000000, m.bus, 1) && a->s->stale); a->end(); CHECK(!a->s->dead); hgtUnmap(r.h.get(), a->s, 0x50000000, 1); hgtQuiesce(r.h.get(), a->s); r.o.free(r.o.ctx, &m); }
			if (v) printf("  groups of 120 ms, %s: %lu ms at most, %lu groups, %lu stopped\n", how == 0 ? "others wait" : how == 1 ? "a sleep" : how == 2 ? "memory taken back" : how == 3 ? "killed" : how == 4 ? "it leaves, nobody waits" : "memory at a new place", worst / MS, r.s.groups, r.h->st.hangs);
			CHECK(worst < 520 * MS && (how == 3 || how == 4 || (r.s.groups == 4480 && !r.h->st.hangs)));
		}
	}
	printf("%s\n", fails ? "cuts: FAILED" : "cuts: all passed");
	return fails != 0;
}
