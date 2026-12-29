// host test of desk_watch.h with the record's own rules (accelstate.h): whole starts, and what the next one does
#include <assert.h>
#include <stdio.h>
#include "../desk_watch.h"
static const uint64_t S = 1000000000ull;
struct Start {
	AccelRecord &r; HswDesk d = {}; uint64_t t = 20 * S; IntelDesk now = {}; bool use, off = false; AccelJobs jobs = accelJobsUnpack(accelJobsPack(false, 0, 0, 0));
	Start(AccelRecord &rec) : r(rec) { use = accelAtStart(r, true, false); }
	HswDeskSays look()
	{
		const HswDeskSays s = hswDeskLook(&d, now, t, jobs, 10000);
		if (s == kDeskThere) accelServerThere(r, true, false);
		if (s == kDeskGone || s == kDeskPlain) accelServerThere(r, false, false);
		if (s == kDeskGoneAfterSome) accelServerThere(r, false, true);
		if (s == kDeskGood) accelGood(r);
		if (s == kDeskStuck) { accelFailed(r); off = true; }
		if (s == kDeskTooSlow) { accelSlow(r); off = true; }
		return s;
	}
	void run(uint64_t sec, bool pictures) { for (uint64_t i = 0; i < sec * 5 && !off; i++) { t += S / 5; if (pictures) now.frames++; look(); } }
	void open(bool pipe) { now.serverAt = t; now.pipe = pipe; look(); }
	void close() { now.serverAt = 0; now.pipe = 0; look(); }
};
// up to three screens on one chip, and one WindowServer (pid 7 unless said) that has them all
struct Screens {
	Start &s; IntelDesk one[3] = {}; uint32_t n;
	Screens(Start &st, uint32_t count) : s(st), n(count) {}
	HswDeskSays look()
	{
		s.now = {};
		for (uint32_t i = 0; i < n; i++) hswDeskAdd(&s.now, one[i]);
		hswDeskSame(&s.now, s.d, n);
		return s.look();
	}
	void open(uint32_t i, bool pipe, bool dark = false, int pid = 7) { one[i].serverAt = s.t; one[i].pipe = pipe; one[i].dark = dark; one[i].pid = pid; s.t += S / 100; }
	void close(uint32_t i) { one[i].serverAt = 0; one[i].pipe = 0; }
	void run(uint64_t sec, uint32_t drawn) { for (uint64_t i = 0; i < sec * 5 && !s.off; i++) { s.t += S / 5; for (uint32_t k = 0; k < n; k++) one[k].frames += drawn >> k & 1; look(); } }
};
static void screens()
{
	AccelRecord r;
	for (uint32_t n = 1; n <= 3; n++) for (uint32_t drawn = 1; drawn < 1u << n; drawn++) {                             // pictures on any of them are pictures
		r = {}; Start s(r); Screens m(s, n); for (uint32_t i = 0; i < n; i++) m.open(i, true);
		m.run(1810, drawn); assert(!s.off && r.state == kAccelGood);
	}
	for (uint32_t lit = 0; lit < 3; lit++) {                                                                        // one monitor, on any socket: the dark screens neither excuse nor accuse
		r = {}; Start s(r); Screens m(s, 3); for (uint32_t i = 0; i < 3; i++) m.open(i, true, i != lit);
		m.run(170, 0); assert(!s.off && r.state == kAccelTrying); m.run(15, 0); assert(s.off && !r.bad);
		r = {}; Start g(r); Screens k(g, 3); for (uint32_t i = 0; i < 3; i++) k.open(i, true, i != lit);
		k.run(1810, 1u << lit); assert(!g.off && r.state == kAccelGood);
	}
	for (uint32_t d = 0; d < 2; d++) {                                                                                     // only the dark one was asked for the pipe: software
		r = {}; Start s(r); Screens m(s, 2); m.open(0, d == 0, d == 0); m.open(1, d == 1, d == 1); m.run(300, 0); assert(!s.off && r.state == kAccelEnded);
	}
	for (uint32_t p = 0; p < 2; p++) {                                                                                     // one of two lit ones was: a picture has to come
		r = {}; Start s(r); Screens m(s, 2); m.open(0, p == 0); m.open(1, p == 1); m.run(170, 0); assert(!s.off && r.state == kAccelTrying); m.run(15, 0); assert(s.off);
	}
	{ r = {}; Start s(r); Screens m(s, 3); for (uint32_t i = 0; i < 3; i++) m.open(i, true, true); m.run(900, 0); assert(!s.off && r.state == kAccelEnded); // no monitor at all
	  m.one[2].dark = 0; m.run(170, 0); assert(!s.off && r.state == kAccelTrying); m.run(15, 0); assert(s.off && !r.bad); }                           // the wait counts from the monitor
	{ r = {}; Start s(r); Screens m(s, 2); m.open(0, true); m.open(1, true); m.run(200, 3); const uint64_t first = s.d.first; assert(first);
	  m.close(0); m.run(1, 0); assert(s.d.here && s.d.first == first); m.close(1); m.look(); assert(r.state == kAccelGood); }
	{ r = {}; Start s(r); Screens m(s, 2); m.open(0, true); m.open(1, true); m.run(60, 3); const uint64_t seen = s.d.seen;                        // another WindowServer is one
	  m.close(0); m.close(1); m.open(0, true, false, 8); m.open(1, true, false, 8); m.look(); assert(s.d.seen != seen && !s.d.first); }
	// marks
	for (uint32_t n = 1; n <= 3; n++) for (uint32_t c = 0; c < 64; c++) {
		const int says[3] = {(int)(c & 3), (int)(c >> 2 & 3), (int)(c >> 4 & 3)};            // 0 has it, 1 table full, 2 not this task's, 3 doesn't know
		int held[3] = {};
		const int got = hswDeskMarkAll(n, true, 0, 1, 3, [&](uint32_t i, bool on) { if (!says[i]) held[i] += on ? 1 : -1; return says[i]; });
		bool full = false, ok = false;
		int kept = 0;
		for (uint32_t i = 0; i < n; i++) full |= says[i] == 1, ok |= !says[i], kept += held[i], assert(held[i] >= 0);
		assert(full ? got == 1 && !kept : ok ? !got && kept : got >= 2 && !kept);
		if (n == 1) assert(got == says[0]);
		uint32_t told = 0;
		(void)hswDeskMarkAll(n, false, 0, 1, 3, [&](uint32_t i, bool on) { assert(!on); told |= 1u << i; return says[i]; });
		assert(told == (1u << n) - 1);                                                         // an end reaches all, whatever one says
	}
}
int main()
{
	screens();
	AccelRecord r;
	{ Start s(r); assert(s.use); s.open(true); s.run(60, true); }                                                   // power cut a minute after the first picture
	{ Start s(r); assert(!s.use && r.state == kAccelRest); }                                                        // plain
	{ Start s(r); assert(s.use); s.open(true); s.run(60, true); s.close(); assert(r.state == kAccelEnded); }        // shut down at the login: no verdict
	{ Start s(r); assert(s.use && r.bad == 1); s.open(true); s.run(200, true); s.close(); assert(r.state == kAccelGood); }
	{ Start s(r); assert(s.use && !r.bad); }                                                                        // forgotten; and a hang before WindowServer
	{ Start s(r); assert(!s.use); }
	{ Start s(r); assert(s.use); s.open(true); s.run(5, true); }                                                    // the second in a row
	for (int i = 0; i < 3; i++) { Start s(r); assert(!s.use && r.state == kAccelOff); }
	r = {};
	for (int i = 0; i < 2; i++) {                                                                                   // a job of WindowServer's stands still: counted, off at the second
		Start s(r); assert(s.use); s.jobs = accelJobsUnpack(accelJobsPack(true, 11 * S, 9, 8));
		s.open(true); s.run(170, false); assert(!s.off); s.run(15, false); assert(s.off && r.bad == (uint32_t)i + 1 && r.state == (i ? kAccelOff : kAccelFailed));
	}
	r = {};
	for (int i = 0; i < 5; i++) {                                                                                   // no picture in time without one, or before the poller looked: never counted
		Start s(r); assert(s.use); if (i & 1) s.jobs = accelJobsUnpack(0);
		s.open(true); s.run(170, false); assert(!s.off); s.run(15, false); assert(s.off && !r.bad && r.state == kAccelEnded);
	}
	{ Start s(r); s.t = 140 * S; s.open(true); s.run(270, false); assert(!s.off); s.run(20, false); assert(s.off && !r.bad); }          // a slow PC: twice the time to the first open
	{ Start s(r); s.jobs = accelJobsUnpack(accelJobsPack(true, 9 * S, 9, 8)); s.open(true); s.run(179, false); assert(!s.off); s.run(5, true); assert(!s.off); }        // a long job that may take so long
	r = {};
	r = {};
	{ Start s(r); s.open(true); s.run(100, false); s.run(1810, true); assert(!s.off && r.state == kAccelGood); s.close(); s.t += S; s.open(true); s.run(300, false); assert(!s.off && r.state == kAccelGood); }
	r = {};
	{ Start s(r); s.open(false); s.run(59, false); assert(r.state == kAccelTrying); s.run(300, false); assert(!s.off && r.state == kAccelEnded); }     // draws in software
	{ Start s(r); assert(s.use && !r.bad); s.open(true); s.run(1, true); s.close(); s.t += S; s.open(true); s.run(1, true); assert(r.state == kAccelTrying); }  // a new WindowServer is a try again
	r = {};
	for (int i = 0; i < 4; i++) {                                                                                   // the monitor is off, and the PC is switched off at its button: no verdict
		Start s(r); assert(s.use && !r.bad); s.now.dark = 1; s.open(true); s.run(i * 200 + 1, false); assert(!s.off && r.state == kAccelEnded);
	}
	{ Start s(r); s.now.dark = 1; s.open(true); s.run(900, false); s.now.dark = 0; s.run(170, false); assert(!s.off && r.state == kAccelTrying);      // on after 15 minutes: the time counts from there
	  s.run(15, false); assert(s.off && !r.bad); }
	{ Start s(r); s.now.dark = 1; s.open(true); s.run(900, false); s.now.dark = 0; s.run(100, false); s.run(200, true); s.close(); assert(r.state == kAccelGood); }
	r = {};
	{ Start s(r); s.open(true); s.run(10, false); s.now.dark = 1; s.run(400, false); assert(!s.off && r.state == kAccelEnded); }      // pulled before the first picture
	puts("desk: ok");
}
