// Many tiny jobs from many connections: every one costs a change of client, which nobody is charged for. What is left for a desktop?   tiny_test [SECONDS]
// The simulated chip with a change of client as expensive as on the HD 4600 (README: 95 us) and a worker that looks at once, as with interrupts. SPDX-License-Identifier: MIT
#define HGT_TESTS
#include "sim.h"
#include <memory>
#include <algorithm>
static uint32_t changeNs = 95000;
struct Rig { Sim s; HgtOps o; std::unique_ptr<Hgt> h{new Hgt()}; Rig() {
	o = s.ops();
	o.wr = [](void *c, uint32_t r, uint32_t v) { Sim *s = (Sim *)c; if (r == PP_DIR_BASE) s->t += changeNs / 2; s->wr(r, v); };        // twice at a change: the kernel's own space for the clearing, then the client's
	if (hgtStart(h.get(), &o, (uint64_t)BORDER << 12)) puts("FAIL tiny: start"); } };
struct Prog {
	Rig &r; HgtSpace *s; HgtMem c{}, k{}; uint64_t sent = 0, q; int e = 0;
	Prog(Rig &r, uint32_t uid, uint32_t pid) : r(r) { s = hgtOpen(r.h.get(), &e, HgtOwner{pid, uid, {(uint8_t)pid}}); if (!s) return; r.o.alloc(r.o.ctx, 2, &c); r.o.alloc(r.o.ctx, 1, &k); hgtMap(r.h.get(), s, 0x10000, c.bus, 2); hgtMap(r.h.get(), s, 0x20000, k.bus, 1); }
	~Prog() { if (s) { hgtClose(r.h.get(), s); r.o.free(r.o.ctx, &c); r.o.free(r.o.ctx, &k); } }
	bool busy() { return s && s->submitted != s->completed; }
	int go(uint32_t us) { uint32_t *p = (uint32_t *)c.cpu; if (us) { spinPage((uint32_t *)k.cpu, us); p = copyGroups(p, 0x20000, 0, 140); } *p++ = MI(OP_BATCH_END, 0); *p++ = 0;
		HgtBatch b{0x10000, (uint32_t)((char *)p - (char *)c.cpu)}; int e = hgtSubmit(r.h.get(), s, &b, 1, &q); if (!e) sent = r.s.t; return e; }
};
// The desktop: a picture every 16.7 ms, of parts jobs, each sent when the one before is done
static double run(double secs, int procs, int each, uint32_t us, int parts, uint32_t partUs, const char *what, bool unmaps = false)
{
	Rig r; Prog d(r, 88, 88); std::vector<std::unique_ptr<Prog>> a;
	for (int i = 0; i < procs; i++) for (int k = 0; k < each; k++) { a.emplace_back(new Prog(r, 501, 1000 + i)); if (!a.back()->s) a.pop_back(); }
	const uint64_t from = r.s.t; uint64_t began = 0, next = from, jobs = 0; int left = 0, n = 0, late = 0; double worst = 0, sum = 0;
	while (r.s.t - from < (uint64_t)(secs * 1e9)) {
		const uint64_t t = r.s.t;
		if (left && !d.busy()) { if (--left) d.go(partUs); else { const double x = (t - began) / 1e6; n++; sum += x; worst = std::max(worst, x); late += x > 16.7; } }
		if (!left && t >= next) { began = t; next = t + 16700000; left = parts; d.go(partUs); }
		if (unmaps) { for (auto &p : a) if (!p->busy()) { hgtTryQuiesce(r.h.get(), p->s); p->go(us); } }       // as VM_BIND between any two jobs: the engine goes to the kernel's own space and back
		else for (auto &p : a) for (int k = 0; k < 8 && p->s->submitted - p->s->completed < 2; k++) if (p->go(us)) break;
		hgtPump(r.h.get()); r.s.t += 5000;
	}
	for (auto &p : a) jobs += p->s->completed;
	const HgtUser *u = nullptr; for (const HgtUser &x : r.h->user) if (x.uid == 501 && x.refs) u = &x;
	printf("%-64s %5.1f pictures/s, mean %6.1f ms, worst %7.1f ms, late %4d of %4d | %3zu connections, %7llu jobs, %6llu changes, charged %5.0f ms in %2.0f s\n", what, n / secs, n ? sum / n : 0, worst, late, n, a.size(), (unsigned long long)jobs,
	       (unsigned long long)r.h->st.switches, u ? (double)u->used / 1e6 : 0, secs);
	return n / secs;
}
int main(int argc, char **argv)
{
	const double s = argc > 1 ? atof(argv[1]) : 5; int fails = 0;
	{ Rig r; Prog a(r, 501, 1000), b(r, 502, 1001); const HgtUser *u = a.s->prog->user; auto ends = [&](Prog &p) { for (p.go(0); p.busy(); r.s.t += 5000) hgtPump(r.h.get()); };         // who pays a change: the one who gets the engine, or whose unmap needs it
	  ends(a); ends(b); uint64_t was = u->used; ends(b); const bool other = u->used == was; ends(a); const bool comes = u->used - was > changeNs / 2; was = u->used; const uint64_t n = r.h->st.switches; hgtTryQuiesce(r.h.get(), a.s);
	  if (!other || !comes || r.h->st.switches != n + 1 || u->used - was < changeNs / 2) { printf("FAIL tiny: a change of client is charged to the wrong one or to nobody (%d %d %llu)\n", other, comes, (unsigned long long)(u->used - was)); fails++; } }
	run(s, 0, 0, 0, 5, 1000, "desktop alone, 5 jobs of 1 ms a picture");
	run(s, 0, 0, 0, 20, 250, "desktop alone, 20 jobs of 0.25 ms a picture");
	for (int parts : {1, 5, 20}) for (int c : {1, 12}) {
		char w[96]; snprintf(w, sizeof w, "%2d jobs a picture (5 ms); attacker %2d processes x 8, empty jobs", parts, c);
		if (run(s, c, 8, 0, parts, 5000 / parts, w) < 30) { printf("FAIL tiny: less than 30 pictures a second, and nobody has more time on the account than the desktop\n"); fails++; }
	}
	run(s, 12, 8, 20, 5, 1000, " 5 jobs a picture; attacker 12 x 8, jobs of 20 us");
	for (int c : {1, 12}) if (run(s, c, 8, 0, 20, 250, c > 1 ? "20 jobs a picture; attacker 12 x 8, an unmap after each job" : "20 jobs a picture; attacker 1 x 8, an unmap after each job", true) < 30) { printf("FAIL tiny: unmaps\n"); fails++; }
	// What the share of time doesn't change (no failure): while nobody waits up to four jobs of one client go on the ring, and what is there can't be taken back
	if (argc > 2) for (int parts : {1, 5, 20}) for (int c : {1, 12}) for (uint32_t us : {1000u, 5000u, 45000u}) { char w[96]; snprintf(w, sizeof w, "%2d jobs a picture (5 ms); attacker %2d x 8, jobs of %u ms", parts, c, us / 1000); run(s, c, 8, us, parts, 5000 / parts, w); }
	return fails != 0;
}
