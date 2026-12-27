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
int main()
{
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
