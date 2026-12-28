// SPDX-License-Identifier: MIT
// idisp with two outputs on one Gen9 chip, against a simulated chip that has two or three of everything: whatever is done to one
// output, the other one's registers, clock, share of the data buffer and vblanks stay, also if the chip answers wrongly or a pipe hangs.
// Simulated: says nothing about a real monitor. One output alone: idisp_gen9_test.cpp
#include "idisp.h"
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#define CHECK(c, ...) do { if (!(c)) { printf("%s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)

typedef uint32_t u32;
static const u32 kOn = 1u << 31;
#if defined(__has_feature)
#if __has_feature(address_sanitizer) && !defined(__SANITIZE_ADDRESS__)
#define __SANITIZE_ADDRESS__ 1
#endif
#endif
#ifdef __SANITIZE_ADDRESS__
static const u32 kStep = 101;              // every how many-th read goes wrong: the plain build does the longer run
#else
static const u32 kStep = 29;               // 3 was run once by hand
#endif
static const uint8_t kEdid[128] = {        // of idisp_test.cpp: a Dell E198WFP, 1440x900, DVI
	0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x10, 0xac, 0x06, 0xf0, 0x00, 0x00, 0x00, 0x00,
	0x07, 0x12, 0x01, 0x03, 0x80, 0x29, 0x1a, 0x78, 0xee, 0xc1, 0x25, 0xa3, 0x56, 0x4b, 0x99, 0x27,
	0x11, 0x50, 0x54, 0xbf, 0xef, 0x80, 0x95, 0x00, 0x71, 0x4f, 0x81, 0x80, 0x95, 0x0f, 0x01, 0x01,
	0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x9a, 0x29, 0xa0, 0xd0, 0x51, 0x84, 0x22, 0x30, 0x50, 0x98,
	0x36, 0x00, 0x98, 0xff, 0x10, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x38, 0x4b, 0x1e,
	0x53, 0x0e, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xff, 0x00, 0x30,
	0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfc,
	0x00, 0x44, 0x45, 0x4c, 0x4c, 0x20, 0x45, 0x31, 0x39, 0x38, 0x57, 0x46, 0x50, 0x0a, 0x00, 0x87,
};
struct Chip {
	bool forgot = false;                   // the monitors lost their DisplayPort links
	std::map<u32, u32> r;
	double us = 0, frames[3] = {}, mailAt = -99, idleAt[4] = {};
	bool runs[3] = {}, neverStops[3] = {}, noLock[4] = {}, noSagv = false, sagv = true;
	u32 guard = 0;                             // the outputs nobody may touch now: a bit each, by their pipes
	int stops[3] = {};
	int port[3] = {-1, -1, -1};
	uint8_t edid[4][128] = {}, dpcd[4][0x700] = {};      // by socket; edid[n][1] = 0: none there
	bool dp[4] = {};
	u32 at = 0, reads = 0, oddRead = 0, oddKind = 0, goneAt = 0, backAt = ~0u;
	std::vector<std::string> bad;
	std::string log;

	Chip() { boot(true); for (auto &e : edid) memset(e, 0, 128); }
	void boot(bool clocks)                     // clocks: as the firmware leaves a chip without a monitor; else after S3
	{
		r.clear();
		r[0x42000] = 7u << 25;
		for (int p = 0; p < 3; p++) runs[p] = false;
		sagv = true;
		if (clocks) { r[0x46010] = 3u << 30; r[0x6C060] = 1; r[0x46000] = 1u << 26 | 0x436; r[0x6C058] = 1; r[0x45404] = 0xF0000003; }
	}
	void say(const char *f, ...) __attribute__((format(printf, 2, 3)))
	{
		char b[200];
		va_list a;
		va_start(a, f);
		vsnprintf(b, sizeof b, f, a);
		va_end(a);
		bad.push_back(b);
	}
	void plug(int s, const uint8_t *e, bool isDP = false)
	{
		memset(edid[s], 0, 128);
		if (e) memcpy(edid[s], e, 128);
		dp[s] = isDP;
		dpcd[s][0] = 0x12; dpcd[s][1] = 20; dpcd[s][2] = 0x84;
		if (r[0xC4030] & 0x10u << (8 * (s - 1)) && !(r[0xC4004] & 1u << (20 + s))) r[0xC4008] |= 1u << (20 + s);
	}
	int pllOf(int s) { return (int)(r[0x6C05C] >> (3 * s + 1) & 3); }
	bool clock(int s) { return s > 0 && !(r[0x6C05C] & 1u << (15 + s)) && r[0x6C060] >> (8 * pllOf(s)) & 1; }
	bool uses(int p, int pll) { return runs[p] && port[p] > 0 && pllOf(port[p]) == pll; }
	bool shows(int p) { const u32 o = (u32)p * 0x1000; return runs[p] && clock(port[p]) && r[0x60400 + o] & kOn && r[0x70180 + o] & kOn && r[0x64000 + 0x100 * (u32)port[p]] & kOn; }
	bool two() { return runs[0] + runs[1] + runs[2] > 1; }
	void tick(double d)
	{
		us += d;
		for (int p = 0; p < 3; p++) {
			if (runs[p] && !clock(port[p])) { say("pipe %d runs without a clock", p); runs[p] = false; stops[p]++; }
			if (runs[p] && !(r[0x70008 + (u32)p * 0x1000] & kOn) && !neverStops[p]) { runs[p] = false; stops[p]++; }
			if (runs[p]) frames[p] += d / 16667;
		}
		if (two() && sagv && !noSagv && us - mailAt > 200) say("two pipes run while the memory may stop");
	}
	// the bits of a register that belong to the guarded output
	u32 guarded(u32 a)
	{
		u32 m = 0;
		for (u32 p = 0; p < 3; p++) if (guard & 1u << p) m |= ofPipe(p, a);
		return m;
	}
	u32 ofPipe(u32 p, u32 a)
	{
		const u32 s = (u32)port[p], n = (u32)pllOf((int)s), o = p * 0x1000;
		static const u32 on[4] = {0x46010, 0x46014, 0x46040, 0x46060};
		if ((a >= 0x60000 + o && a < 0x60450 + o) || (a >= 0x70000 + o && a < 0x70400 + o) || (a >= 0x68100 + 0x800 * p && a < 0x68300 + 0x800 * p) ||
		    a == 0x45270 + 4 * p || a == 0x46140 + 4 * p || (a >= 0x64000 + 0x100 * s && a < 0x64100 + 0x100 * s) ||
		    (a >= 0x64E00 + 0x60 * s && a < 0x64E60 + 0x60 * s) || a == on[n] || a == on[0] || a == 0x6C038 + 8 * n || a == 0x6C03C + 8 * n ||
		    a == 0x44404 + 0x10 * p || a == 0x4440C + 0x10 * p || a == 0x46000 || a == 0x45008) return ~0u;
		if (a == 0x45404) return 0xAAAAAAAA;
		if (a == 0x6C05C) return 1u << (15 + s) | 7u << (3 * s);
		if (a == 0x6C058) return 0x3f | 0x3fu << (6 * n);
		if (a == 0x650C0) return 0xfu << (4 * p);
		return 0;
	}
	void aux(int s)
	{
		const u32 c = 0x64010 + 0x100 * (u32)s;
		uint8_t b[20], out[20] = {};
		for (int i = 0; i < 20; i++) b[i] = (uint8_t)(r[c + 4 + ((u32)i & ~3u)] >> (24 - 8 * (i & 3)));
		tick(300);
		if (!dp[s] || !edid[s][1]) { r[c] = (r[c] & ~kOn) | 1u << 28; return; }
		const u32 cmd = b[0] >> 4, ad = (b[0] & 15u) << 16 | (u32)b[1] << 8 | b[2], len = b[3] + 1u;
		u32 n = 1;
		uint8_t *m = dpcd[s];
		if (cmd == 8) for (u32 i = 0; i < len; i++) m[ad + i] = b[4 + i];
		if (cmd == 4) at = b[4];
		if ((cmd == 5 || cmd == 1) && ad == 0x50) { for (u32 i = 0; i < len; i++) out[1 + i] = edid[s][at++ % 128]; n = 1 + len; }
		if (cmd == 9) {
			const u32 want[3] = {20, 10, 6}, f = r[0x6C058] >> (6 * pllOf(s));
			const bool ok = !forgot && clock(s) && r[0x64000 + 0x100 * (u32)s] & kOn && (f >> 1 & 7) < 3 && m[0x100] == want[f >> 1 & 7] && f & 1 && !(f & 32);
			m[0x202] = m[0x203] = ok ? 0x77 : 0;
			m[0x204] = ok;
			for (u32 i = 0; i < len; i++) out[1 + i] = m[ad + i];
			n = 1 + len;
		}
		for (u32 i = 0; i < 20; i += 4) r[c + 4 + i] = (u32)out[i] << 24 | (u32)out[i + 1] << 16 | (u32)out[i + 2] << 8 | out[i + 3];
		r[c] = (r[c] & ~(kOn | 0x1fu << 20)) | 1u << 30 | n << 20;
	}
	u32 waits()
	{
		u32 w = r[0xC4008] & r[0xC400C] ? 1u << 23 : 0;
		for (u32 p = 0; p < 3; p++) if (r[0x44408 + 16 * p] & r[0x4440C + 16 * p]) w |= 1u << (16 + p);
		return w;
	}
	void vblank(u32 p) { if (!(r[0x44404 + 16 * p] & 1)) r[0x44408 + 16 * p] |= 1; }
	uint8_t *ddc()                             // pins 5, 4, 6 are ports B, C, D
	{
		static const int s[7] = {0, 0, 0, 0, 2, 1, 3};
		const int k = s[r[0xC5100] % 7];
		return k && edid[k][1] && !dp[k] && (r[0xC5104] >> 1 & 0x7f) == 0x50 ? edid[k] : nullptr;
	}
	u32 rd(u32 a)
	{
		reads++;
		tick(1);
		if (goneAt && reads >= goneAt && reads < backAt) return ~0u;
		u32 v = r.count(a) ? r[a] : 0;
		if (a == 0x138124 && us - mailAt >= 20) v &= ~kOn;
		if (a == 0xC4000) { v = 0; for (int i = 1; i < 4; i++) if (edid[i][1] && r[0xC4030] & 0x10u << (8 * (i - 1))) v |= 1u << (20 + i); }
		if (a == 0xC5108) v = ddc() ? 1u << 11 : 1u << 10;
		if (a == 0xC510C && ddc()) { memcpy(&v, ddc() + at % 128, 4); at += 4; }
		if (a == 0x44200) v = (v & kOn) | waits();
		for (u32 p = 0; p < 3; p++) {
			if (a == 0x70008 + p * 0x1000) v = (v & ~(1u << 30)) | (runs[p] ? 1u << 30 : 0);
			if (a == 0x70040 + p * 0x1000) v = (u32)frames[p];
			if (a == 0x70048 + p * 0x1000) v = (u32)frames[p] * 16667;
			if (a == 0x64100 + p * 0x100) v = (v & ~128u) | (v & kOn ? 0 : 128);
			if (a == 0x64144 + p * 0x100) v = (r[a - 4] >> 8 & 7) == 2 ? 1u << 25 : 0;
		}
		if (reads == oddRead) return oddKind == 0 ? ~0u : oddKind == 1 ? 0 : oddKind == 2 ? v ^ kOn : v ^ 0x00010101;
		return v;
	}
	void wr(u32 a, u32 v)
	{
		tick(1);
		if (goneAt && reads >= goneAt && reads < backAt) return;
		const u32 was = r.count(a) ? r[a] : 0;
		if ((v ^ was) & guarded(a)) say("the other output's register %05x: %08x -> %08x", a, was, v);
		static const u32 on[4] = {0x46010, 0x46014, 0x46040, 0x46060};
		r[a] = v;
		for (int n = 0; n < 4; n++) {
			if (a == on[n]) {
				for (int p = 0; p < 3; p++) if (n && uses(p, n) && (v ^ was) & kOn) say("PLL %d switched under pipe %d", n, p);
				const bool lock = v & kOn && !noLock[n] && r[0x6C058] >> (6 * n) & 1;
				r[0x6C060] = (r[0x6C060] & ~(1u << (8 * n))) | (lock ? 1u << (8 * n) : 0);
				if (!n) r[a] = (v & ~(1u << 30)) | (lock ? 1u << 30 : 0);
			}
			if (n && (a == 0x6C038 + 8 * (u32)n || a == 0x6C03C + 8 * (u32)n) && r[on[n]] & kOn) say("PLL %d changed while it runs", n);
			if (n && a == 0x6C058 && (v ^ was) >> (6 * n) & 0x3f && r[on[n]] & kOn) say("PLL %d's word changed while it runs", n);
		}
		if (a == 0x45404) { r[a] = (v & 0xAAAAAAAA) | (v & 0xAAAAAAAA) >> 1; if (was & 0xAAAAAAAA & ~v) say("a power well given back"); }
		if (a == 0x45008) r[a] = v & kOn ? v | 1u << 30 : v;
		if (a == 0x138124) {
			mailAt = us;
			if ((v & 0xff) == 7) r[0x138128] = 1;
			else if ((v & 0xff) == 0x21) { if (!noSagv) sagv = r[0x138128] != 0; r[0x138128] = !noSagv && !sagv; }
			else say("mail %08x", v);
		}
		if (a == 0xC5104) at = 0;
		if (a == 0xC4008) r[a] = was & ~v;
		if (a == 0xC4030) r[a] = v & ~0x030303u;
		for (u32 p = 0; p < 3; p++) {
			const u32 o = p * 0x1000;
			if (a == 0x44408 + 16 * p) r[a] = was & ~v;
			if (a == 0x46140 + 4 * p && v) port[p] = (int)(v >> 29) - 1;
			if (a == 0x70008 + o && v & kOn && !(was & kOn)) {
				if (!clock(port[p])) say("pipe %u on without a clock", p);
				for (u32 q = 0; q < 3; q++) if (q != p && runs[q] && port[q] == port[p]) say("two pipes on port %d", port[p]);
				runs[p] = true;
			}
			if (a == 0x7019C + o && r[0x70180 + o] & kOn)
				for (u32 q = 0; q < 3; q++) {
					const u32 x = r[0x7027C + o], y = r[0x7027C + q * 0x1000];
					if ((x >> 16) - (x & 0xffff) < 160 || x >> 16 > 891) say("pipe %u: buffer %08x", p, x);
					if (q != p && r[0x70180 + q * 0x1000] & kOn && (x & 0xffff) <= y >> 16 && (y & 0xffff) <= x >> 16) say("pipes %u and %u share a part of the buffer", p, q);
				}
		}
		for (int s = 1; s < 4; s++) if (a == 0x64010 + 0x100 * (u32)s) { r[a] = v & ~(1u << 30 | 1u << 28 | 1u << 25); if (v & kOn) aux(s); }
	}
};
static u32 ioRd(void *c, u32 r) { return ((Chip *)c)->rd(r); }
static void ioWr(void *c, u32 r, u32 v) { ((Chip *)c)->wr(r, v); }
static void ioDelay(void *c, u32 us) { ((Chip *)c)->tick(us); }
static void ioLog(void *c, const char *f, ...)
{
	char b[300];
	va_list a;
	va_start(a, f);
	vsnprintf(b, sizeof b, f, a);
	va_end(a);
	((Chip *)c)->log += std::string(b) + "\n";
}

struct Edid { uint8_t b[128]; };
static Edid serial(u32 n)
{
	Edid e;
	memcpy(e.b, kEdid, 128);
	memcpy(e.b + 12, &n, 4);
	uint8_t s = 0;
	for (int i = 0; i < 127; i++) s = (uint8_t)(s + e.b[i]);
	e.b[127] = (uint8_t)-s;
	return e;
}
struct Pair {
	Chip c;
	IDisp o[3];
	int outs;
	Pair(const Pair &) = delete;
	explicit Pair(bool clocks = true, int outputs = 2) : outs(outputs)
	{
		c.boot(clocks);
		memset(&o, 0x5a, sizeof o);
		o[0] = IDisp{};
		o[0].io = {&c, ioRd, ioWr, ioDelay, ioLog};
		o[0].gen = kIDGen9;
		o[0].ddi = -1;
		CHECK(!idProbe(&o[0]) && idColdStart(&o[0]), "cold start\n%s", c.log.c_str());
		for (int i = 1; i < outs; i++) {
			CHECK(idJoin(&o[i], &o[0]), "join");
			// what a further one has of the chip's own part is never used: nonsense there would show
			IDChip junk;
			memset(&junk, 0xa5, sizeof junk);
			junk.io = o[0].io; junk.gen = o[0].gen; junk.ultULX = false;
			(IDChip &)o[i] = junk;
		}
	}
	void rules(const char *what) { CHECK(c.bad.empty(), "%s: %s (%zu)\n%s", what, c.bad[0].c_str(), c.bad.size(), c.log.c_str()); }
	u32 others(int n) { u32 m = 0; for (int i = 0; i < outs; i++) if (i != n && o[i].on) m |= 1u << i; return m; }
	bool find(int n, u32 sockets = ~0u)
	{
		IDisp now = o[n];                      // as the kext does it, on a copy
		if (!idFindMonitor(&now, sockets & idPlugged(&o[n]))) return false;
		idTake(&o[n], &now);
		return true;
	}
	bool mode(int n, u32 i = 0)
	{
		FBMode l[64];
		const u32 k = idEdidModes(o[n].sink.edid, o[n].sink.edidLen, l, 64);
		for (u32 j = 0; j < k; j++) {
			if (!idModeOK(&o[n], l[j]) || i--) continue;
			IDState s;
			CHECK(idCompute(&o[n], l[j], IDSurface{(u32)(n + 1) << 24, (u32)l[j].srcW * 4}, &s), "compute");
			c.guard = others(n);
			const bool r = idSetMode(&o[n], &s);
			c.guard = 0;
			return r;
		}
		CHECK(false, "no such mode");
	}
	bool power(int n, bool on)
	{
		c.guard = others(n);
		const bool r = idSetPower(&o[n], on);
		c.guard = 0;
		return r;
	}
	bool alive(int n) { const double f = c.frames[n]; c.tick(100000); return c.shows(n) && c.frames[n] > f + 4; }
	void both(bool isDP = false)
	{
		const Edid a = serial(1), b = serial(2);
		c.plug(1, a.b);
		c.plug(2, b.b, isDP);
		CHECK(find(0) && find(1) && o[0].ddi == 1 && o[1].ddi == 2, "sockets %d %d\n%s", o[0].ddi, o[1].ddi, c.log.c_str());
		CHECK(mode(0) && mode(1), "modes\n%s", c.log.c_str());
		CHECK(alive(0) && alive(1), "both show\n%s", c.log.c_str());
		rules("both");
	}
};

#ifndef THREE                             // idisp_three_test.cpp takes the chip and the outputs from here
static void joining()
{
	Pair p;
	IDisp x;
	CHECK(!idJoin(&x, &p.o[1]), "to one that isn't the first");
	Pair t(true, 3);
	CHECK(!idJoin(&x, &t.o[0]) && t.o[2].num == 2 && t.o[2].pipe == 2, "a fourth one");
	Pair q(true, 1);
	const Edid e = serial(1);
	q.c.plug(1, e.b);
	CHECK(q.find(0), "find");
	FBMode l[64];
	IDState s;
	const u32 k = idEdidModes(q.o[0].sink.edid, 128, l, 64);
	CHECK(k && idCompute(&q.o[0], l[0], IDSurface{1u << 24, 1440 * 4}, &s) && idSetMode(&q.o[0], &s), "alone");
	CHECK(!idJoin(&x, &q.o[0]) && q.c.r[0x7027C] == 859u << 16, "joined while the first one has the whole buffer");
	IDisp h = IDisp{};
	h.cold = true;
	CHECK(!idJoin(&x, &h), "Haswell");
}

static void together()
{
	for (int dp = 0; dp < 2; dp++) {
		Pair p;
		p.both(dp);
		// does the monitor still have its link? Asking changes nothing; one that says nothing isn't one that lost it
		CHECK(!idLinkLost(&p.o[0]) && !idLinkLost(&p.o[1]), "a good link");
		p.c.forgot = true;
		CHECK(!idLinkLost(&p.o[0]) && idLinkLost(&p.o[1]) == (dp == 1), "a lost link");
		p.c.forgot = false;
		p.c.goneAt = 1;
		CHECK(!idLinkLost(&p.o[0]) && !idLinkLost(&p.o[1]), "no answer");
		p.c.goneAt = 0;
		CHECK(p.alive(0) && p.alive(1), "asked for the link\n%s", p.c.log.c_str());
		CHECK(!p.c.sagv, "SAGV");
		CHECK(p.c.pllOf(1) == 1 && p.c.pllOf(2) == 2, "PLLs %d %d", p.c.pllOf(1), p.c.pllOf(2));
		for (int n = 0; n < 2; n++) {
			const int st = p.c.stops[1 - n];
			for (u32 i = 1; i < 5; i++) CHECK(p.mode(n, i) && p.alive(n), "output %d mode %u\n%s", n, i, p.c.log.c_str());
			for (int i = 0; i < 3; i++) {
				CHECK(p.power(n, false) && !p.c.runs[n] && p.c.sagv && p.alive(1 - n), "output %d off", n);
				CHECK(p.power(n, true) && !p.c.sagv && p.alive(0) && p.alive(1), "output %d on", n);
			}
			CHECK(p.c.stops[1 - n] == st, "the other one stopped");
			p.rules("one after the other");
		}
		// both off, on again in the other order
		CHECK(p.power(0, false) && p.power(1, false) && p.power(1, true) && p.power(0, true) && p.alive(0) && p.alive(1), "off and on\n%s", p.c.log.c_str());
		p.rules("off and on");
	}
	Pair p;                                    // a chip without that request: said once, and both run
	p.c.noSagv = true;
	p.both();
	CHECK(p.power(1, false) && p.power(1, true) && p.alive(0) && p.alive(1) && p.o[0].sagvNone, "no SAGV");
	CHECK(p.c.log.find("can't be held") == p.c.log.rfind("can't be held"), "said twice");
	p.rules("no SAGV");
}

// cables: which output gets which monitor
static void cables()
{
	const Edid a = serial(1), b = serial(2), zero = serial(0);
	Pair p;
	CHECK(!p.find(0) && !p.find(1), "nothing there");
	p.c.plug(3, a.b);
	CHECK(p.find(1) && p.o[1].ddi == 3 && p.mode(1) && p.alive(1) && !p.find(0), "the second one alone, and its monitor isn't found twice\n%s", p.c.log.c_str());
	p.c.plug(1, b.b);
	CHECK(p.find(0) && p.o[0].ddi == 1 && p.mode(0) && p.alive(0) && p.alive(1), "then the first");
	// the second one's is pulled and comes back in another socket
	p.c.plug(3, nullptr);
	CHECK(!p.find(1) && p.power(1, false), "pulled");
	idDrop(&p.o[1]);
	p.c.plug(2, a.b);
	CHECK(p.find(1) && p.o[1].ddi == 2 && p.mode(1) && p.alive(0) && p.alive(1), "back in another socket\n%s", p.c.log.c_str());
	CHECK(idTaken(&p.o[0]) == 4 && idTaken(&p.o[1]) == 2, "taken");
	// the first goes, the second lives; its socket is free for the second only after idDrop
	p.c.plug(1, nullptr);
	CHECK(p.power(0, false) && p.alive(1), "the first pulled");
	p.rules("cables");
	for (const Edid *e : {&a, &zero}) {        // two with one serial number
		Pair q;
		q.c.plug(1, e->b);
		q.c.plug(2, e->b);
		CHECK(q.find(0) && q.find(1) && q.o[0].ddi != q.o[1].ddi && q.mode(0) && q.mode(1) && q.alive(0) && q.alive(1), "equal monitors");
		q.rules("equal monitors");
	}
	Pair s;                                    // one that doesn't say what it is
	Edid bad = a;
	bad.b[20] ^= 0x55;
	s.c.plug(1, bad.b);
	s.c.plug(2, b.b);
	CHECK(s.find(0) && s.o[0].ddi == 2 && !s.find(1) && s.mode(0) && s.alive(0), "nonsense in one socket");
	s.rules("nonsense");
}

// one output fails: the other one shows its picture on
static void failing()
{
	for (int n = 0; n < 2; n++) {
		{
			Pair p;
			p.both(n);
			p.c.neverStops[n] = true;
			CHECK(!p.power(n, false) && p.alive(1 - n), "a pipe that doesn't stop");
			CHECK(!p.mode(n, 1) && p.alive(1 - n), "and no mode");
			p.c.neverStops[n] = false;
			CHECK(p.mode(n, 2) && p.alive(0) && p.alive(1), "stops again\n%s", p.c.log.c_str());
			p.rules("doesn't stop");
		}
		{
			Pair p;
			p.both();
			p.c.noLock[1 + n] = true;
			CHECK(!p.mode(n, 1) && !p.o[n].on && p.alive(1 - n), "no lock");
			p.c.noLock[1 + n] = false;
			CHECK(p.mode(n, 1) && p.alive(0) && p.alive(1), "lock again\n%s", p.c.log.c_str());
			p.rules("no lock");
		}
		{                                          // something else stops this one: the start from nothing spares the other
			Pair p;
			p.both();
			p.c.r[0x60400 + 0x1000 * (u32)n] = 0;
			CHECK(p.mode(n, 1) && p.alive(0) && p.alive(1), "started anew beside the other\n%s", p.c.log.c_str());
			p.rules("anew");
		}
	}
	Pair p;                                        // the DisplayPort monitor doesn't talk any more
	p.both(true);
	CHECK(p.power(1, false), "off");
	p.c.edid[2][1] = 0;
	CHECK(!p.power(1, true) && p.alive(0), "silent");
	p.rules("silent");
}

// every read of a mode set, of an off and an on answers wrongly once; or none is answered from there on
static void odd()
{
	u32 failed = 0, runs = 0;
	for (int n = 0; n < 2; n++) {
		u32 count = 0;
		for (int kind = -1; kind < 5; kind++)
			for (u32 k = 1; kind < 0 ? k < 2 : k <= count; k += kStep) {
				Pair p;
				p.both(n);
				const u32 r0 = p.c.reads;
				const int st = p.c.stops[1 - n];
				if (kind == 4) p.c.goneAt = r0 + k;                     // until the check below clears it
				else if (kind >= 0) { p.c.oddRead = r0 + k; p.c.oddKind = (u32)kind; }
				const bool ok = p.mode(n, 1) && p.power(n, false) && p.power(n, true);
				runs++;
				if (kind < 0) { CHECK(ok, "without faults"); count = p.c.reads - r0; continue; }
				p.c.oddRead = p.c.goneAt = 0;
				p.rules("odd answer");
				CHECK(p.c.stops[1 - n] == st && p.c.shows(1 - n), "output %d, kind %d at %u: the other one went dark\n%s", n, kind, k, p.c.log.c_str());
				if (!ok) failed++;
				const bool again = p.power(n, true) && p.o[n].on;
				CHECK((again || p.mode(n, 1)) && p.alive(n), "output %d, kind %d at %u: doesn't come back\n%s", n, kind, k, p.c.log.c_str());
				if (kind == 4 && p.o[1 - n].dead) CHECK(p.power(1 - n, true), "the other one back");
				CHECK(p.mode(1 - n, 2) && p.alive(0) && p.alive(1), "output %d, kind %d at %u: then the other one\n%s", n, kind, k, p.c.log.c_str());
				if (!p.c.bad.empty()) printf("output %d, kind %d at %u of %u: ", n, kind, k, count);
				p.rules("after an odd answer");
			}
	}
	printf("  %u runs with wrong or no answers, %u needed another try\n", runs, failed);
}

static void systemSleep()
{
	for (int stale = 0; stale < 2; stale++)
		for (int first = 0; first < 2; first++) {
			Pair p;
			p.both(first);
			if (stale) p.c.neverStops[first] = true;                  // "on" when the power goes
			(void)p.power(0, false);
			(void)p.power(1, false);
			p.c.neverStops[first] = false;
			p.c.boot(false);
			for (int i = 0; i < 2; i++) {
				const int n = i ? 1 - first : first;
				p.c.guard = i && !stale ? 1u << first : 0;
				CHECK(idResume(&p.o[n]), "resume\n%s", p.c.log.c_str());
				p.c.guard = 0;
				if (!stale) CHECK(p.power(n, true) && p.alive(n), "on after the sleep\n%s", p.c.log.c_str());
			}
			for (int i = 0; stale && i < 2; i++) CHECK((p.power(i, true) && p.alive(i)) || (p.mode(i) && p.alive(i)), "output %d after a sleep it didn't go off for\n%s", i, p.c.log.c_str());
			CHECK(p.alive(0) && p.alive(1), "both after the sleep");
			p.rules("sleep");
		}
}

static void interrupts()
{
	Pair p;
	Chip &c = p.c;
	p.both();
	IDisp *a = &p.o[0], *b = &p.o[1];
	idIrqEnable(a, true, true);
	CHECK(!(c.r[0x4441C] & 1) && c.r[0x4440C] == 1, "only the first one's");
	idIrqEnable(b, true, true);
	CHECK(c.r[0x4441C] == 1 && c.r[0x4440C] == 1 && a->irqHpd == kIDSockets, "both");
	u32 t = 1000;
	for (u32 m = 1; m < 4; m++) {
		if (m & 1) c.vblank(0);
		if (m & 2) c.vblank(1);
		CHECK(c.waits() && idIrq(a, t) == ((m & 1 ? idEvVblank(0) : 0) | (m & 2 ? idEvVblank(1) : 0)) && !c.waits() && c.r[0x44200] & kOn, "vblank %u", m);
	}
	// a mode set, off and on of either: the other one's vblank and the sockets stay on (guard looks at IMR and IER); its own come back
	for (int n = 0; n < 2; n++) {
		CHECK(p.mode(n, 1), "mode");
		const Edid e = serial(9);
		c.plug(3, n ? nullptr : e.b);
		CHECK(c.waits() == 1u << 23, "a socket's event waits");
		CHECK(p.power(n, false) && p.power(n, true), "power");
		CHECK(c.waits() == 1u << 23 && idIrq(a, t) == kIDEvHotplug && a->plugSeen == 8 && !c.waits(), "and isn't lost");
		a->plugSeen = 0;
		CHECK(c.r[0x4440C] == 1 && c.r[0x4441C] == 1 && !idIrqCheck(a), "as it was");
	}
	p.rules("interrupts");
	c.r[0x4441C] = 0;                              // the second one's lost
	CHECK(idIrqCheck(a) && c.r[0x4441C] == 1 && a->irqSaw[2] == 0 && !idIrqCheck(a), "the check sees the second pipe");
	c.r[0x4440C] = 0;
	CHECK(idIrqCheck(a) && c.r[0x4440C] == 1, "and the first");
	c.vblank(1);
	c.r[0x44418] |= kOn;
	(void)idIrq(a, t);
	CHECK(b->dry == 1 && a->dry == 0, "whose buffer ran dry");
	idIrqDisable(b);
	c.vblank(1);
	CHECK(!c.waits() && a->irqHpd == kIDSockets && c.r[0x4440C] == 1, "the second one's off");
	idIrqEnable(b, true, true);
	idIrqDisable(a);
	CHECK(c.r[0x4441C] == 1 && !c.r[0x4440C] && a->irqHpd == kIDSockets && c.r[0x44200] & kOn, "the first one's off");
	idIrqDisable(b);
	CHECK(!(c.r[0x44200] & kOn) && !a->irqHpd && !c.r[0xC400C], "all off");
	idIrqEnable(a, true, true);
	idIrqEnable(b, true, true);
	u32 ev = 0, n = 0;
	for (; n < 20000 && !(ev & kIDEvStorm); n++) { c.vblank(1); ev = idIrq(a, t + 500); }
	CHECK(ev & kIDEvStorm && a->irqOff && !c.r[0x4440C] && !c.r[0x4441C] && !(c.r[0x44200] & kOn), "a storm: all off after %u", n);
	idIrqEnable(b, true, true);
	CHECK(!c.r[0x4441C], "and stays off");
	CHECK(p.mode(0) && p.mode(1) && p.alive(0) && p.alive(1), "modes go on");
}

// a wrong answer at every read of the start of both, or none from there on. Whatever that start came to: no rule is broken, and what
// did come up shows; with a chip that answers again, the outputs that were let in both come up
static void starting()
{
	u32 count = 0, runs = 0, refused = 0, alone = 0;
	for (int kind = -1; kind < 5; kind++)
		for (u32 k = 1; kind < 0 ? k < 2 : k <= count; k += kStep) {
			Chip c;
			IDisp o[2];
			const Edid e[2] = {serial(1), serial(2)};
			c.boot(false);
			c.plug(1, e[0].b);
			c.plug(2, e[1].b, true);
			o[0] = o[1] = IDisp{};
			o[0].io = {&c, ioRd, ioWr, ioDelay, ioLog};
			o[0].gen = kIDGen9;
			o[0].ddi = -1;
			const u32 r0 = c.reads;
			if (kind == 4) c.goneAt = r0 + k;
			else if (kind >= 0) { c.oddRead = r0 + k; c.oddKind = (u32)kind; }
			auto show = [&](int n) {
				IDisp now = o[n];
				if (!o[n].sink.edidLen) {
					if (!idFindMonitor(&now, idPlugged(&o[n]))) return false;
					idTake(&o[n], &now);
				}
				FBMode l[64];
				IDState s;
				const u32 m = idEdidModes(o[n].sink.edid, o[n].sink.edidLen, l, 64);
				for (u32 j = 0; j < m; j++)
					if (idModeOK(&o[n], l[j])) return idCompute(&o[n], l[j], IDSurface{(u32)(n + 1) << 24, (u32)l[j].srcW * 4}, &s) && idSetMode(&o[n], &s);
				return false;
			};
			const bool lead = !idProbe(&o[0]) && idColdStart(&o[0]), second = lead && idJoin(&o[1], &o[0]);
			bool up[2] = {lead && show(0), false};
			up[1] = second && show(1);
			runs++;
			if (kind < 0) { CHECK(up[0] && up[1], "start without faults\n%s", c.log.c_str()); count = c.reads - r0; }
			c.oddRead = c.goneAt = 0;
			CHECK(c.bad.empty(), "start, kind %d at %u: %s\n%s", kind, k, c.bad[0].c_str(), c.log.c_str());
			if (!lead) { refused++; continue; }        // macOS keeps the boot picture's framebuffer, nothing of ours runs
			CHECK(second, "start, kind %d at %u: no second output\n%s", kind, k, c.log.c_str());
			if (up[0] != up[1]) alone++;
			c.tick(100000);
			for (int n = 0; n < 2 && kind != 4; n++) CHECK(!up[n] || c.shows(n), "start, kind %d at %u: output %d is said to show\n%s", kind, k, n, c.log.c_str());
			// as after display off and on: that is what a chip given up on is looked at again for
			for (int n = 0; n < 2; n++) if (o[n].dead) (void)idSetPower(&o[n], true);
			for (int n = 0; n < 2; n++) if (!up[n] || !c.shows(n)) CHECK(show(n) || show(n), "start, kind %d at %u: output %d never comes\n%s", kind, k, n, c.log.c_str());
			c.tick(100000);
			CHECK(c.shows(0) && c.shows(1), "start, kind %d at %u: both in the end (%d %d)\n%s", kind, k, c.shows(0), c.shows(1), c.log.c_str());
			CHECK(c.bad.empty(), "after the start, kind %d at %u: %s\n%s", kind, k, c.bad[0].c_str(), c.log.c_str());
		}
	printf("  %u starts of both with wrong or no answers: %u refused, %u with one output first\n", runs, refused, alone);
}

// waking: a wrong answer at every read; a chip that is away for a while; another monitor or none in either socket
static void waking()
{
	u32 count = 0, runs = 0, failed = 0;
	for (int first = 0; first < 2; first++)
		for (int kind = -1; kind < 6; kind++)
			for (u32 k = 1; kind < 0 ? k < 2 : k <= count; k += kStep) {
				Pair p;
				p.both(first);
				CHECK(p.power(0, false) && p.power(1, false), "off");
				p.c.boot(false);
				const u32 r0 = p.c.reads;
				if (kind >= 4) { p.c.goneAt = r0 + k; if (kind == 5) p.c.backAt = r0 + k + 40; }
				else if (kind >= 0) { p.c.oddRead = r0 + k; p.c.oddKind = (u32)kind; }
				bool ok = true;
				for (int i = 0; i < 2; i++) {
					const int n = i ? 1 - first : first;
					ok = idResume(&p.o[n]) && p.power(n, true) && ok;
				}
				runs++;
				if (kind < 0) { CHECK(ok, "waking without faults"); count = p.c.reads - r0; continue; }
				p.c.oddRead = p.c.goneAt = 0;
				p.c.backAt = ~0u;
				p.rules("waking");
				if (!ok) failed++;
				for (int n = 0; n < 2; n++) CHECK((p.power(n, true) && p.alive(n)) || (p.mode(n) && p.alive(n)), "first %d, kind %d at %u: output %d doesn't come back\n%s", first, kind, k, n, p.c.log.c_str());
				CHECK(p.alive(0) && p.alive(1), "first %d, kind %d at %u: both\n%s", first, kind, k, p.c.log.c_str());
				p.rules("after waking");
			}
	printf("  %u times waking both with wrong, late or no answers, %u needed another try\n", runs, failed);

	const Edid other = serial(7);
	for (int n = 0; n < 2; n++)
		for (int none = 0; none < 2; none++) {
			Pair p;
			p.both();
			CHECK(p.power(0, false) && p.power(1, false), "off");
			p.c.boot(false);
			p.c.plug(n + 1, none ? nullptr : other.b);
			CHECK(idResume(&p.o[0]) && idResume(&p.o[1]) && p.power(1 - n, true) && p.alive(1 - n), "the one that stayed\n%s", p.c.log.c_str());
			if (none) { CHECK(!p.find(n) && (p.power(n, false), p.alive(1 - n)), "gone in the sleep"); idDrop(&p.o[n]); p.c.plug(3, other.b); }
			else idDrop(&p.o[n]);
			CHECK(p.find(n) && p.mode(n) && p.alive(0) && p.alive(1), "another one after the sleep\n%s", p.c.log.c_str());
			p.rules("another monitor");
		}
}

// the firmware shows a picture on one monitor or on both; ours take its place, or its first one comes back
static void takeOver()
{
	enum { kBoth, kOnePipe, kOneMonitor, kPulled, kHangs, kHangsAWhile, kGone, kCases };
	static const char *const name[] = {"both", "the firmware shows on one", "one monitor", "the second is pulled meanwhile", "the second pipe never stops", "it stops late", "the chip is gone"};
	for (int k = 0; k < kCases; k++)
		for (int way = 0; way < 3; way++) {                    // the driver gives up: not at all, after "all off", after a mode on each
			Pair p;
			p.both(true);
			Chip &c = p.c;
			if (k == kOnePipe || k == kOneMonitor) CHECK(p.power(1, false), "off");
			if (k == kOneMonitor) c.plug(2, nullptr);
			// a driver that knows nothing of how this picture came about
			IDisp was;
			memset(&p.o, 0x5a, sizeof p.o);
			p.o[0] = IDisp{};
			p.o[0].io = {&c, ioRd, ioWr, ioDelay, ioLog};
			p.o[0].gen = kIDGen9;
			p.o[0].ddi = -1;
			CHECK(idProbe(&p.o[0]) && p.o[0].ddi == 1 && p.o[0].on, "%s: probe\n%s", name[k], c.log.c_str());
			const auto regs = c.r;
			CHECK(idFwKeep(&p.o[0], &was) && c.shows(0) && c.shows(1) == (k != kOnePipe && k != kOneMonitor), "%s: keep\n%s", name[k], c.log.c_str());
			if (k == kPulled) c.plug(2, nullptr);
			if (k == kHangs || k == kHangsAWhile) c.neverStops[1] = true;
			if (k == kGone) c.goneAt = c.reads + 10;
			const bool cold = idColdStart(&p.o[0]);
			CHECK(cold == (k < kHangs), "%s: cold start %d\n%s", name[k], cold, c.log.c_str());
			if (cold) {
				CHECK(!c.runs[0] && !c.runs[1] && idJoin(&p.o[1], &p.o[0]), "%s: join\n%s", name[k], c.log.c_str());
				const bool second = k == kBoth || k == kOnePipe;
				if (way != 1) {
					CHECK((p.o[0].sink.edidLen || p.find(0)) && p.o[0].ddi == 1 && p.mode(0) && p.alive(0), "%s: the first\n%s", name[k], c.log.c_str());
					CHECK(p.find(1) == second && (!second || (p.o[1].ddi == 2 && p.mode(1) && p.alive(1) && p.alive(0))), "%s: the second\n%s", name[k], c.log.c_str());
				}
				if (!way) { p.rules(name[k]); continue; }
			}
			if (cold) for (int n = 0; n < 2; n++) if (p.o[n].on) CHECK(p.power(n, false), "off");      // the driver ends its own outputs first
			if (k == kHangsAWhile) { c.neverStops[1] = false; c.tick(100000); }
			const bool back = idFwBack(&p.o[0], &was);
			CHECK(back == (k != kGone) && back == p.o[0].on, "%s, %d: back %d\n%s", name[k], way, back, c.log.c_str());
			if (k == kGone) continue;
			CHECK(p.alive(0), "%s, %d: the first isn't back\n%s", name[k], way, c.log.c_str());
			for (u32 a : {0x60000u, 0x6000Cu, 0x6001Cu, 0x60400u, 0x70180u, 0x70188u, 0x7019Cu, 0x7027Cu}) {
				const auto it = regs.find(a);
				CHECK(c.r[a] == (it == regs.end() ? 0 : it->second), "%s, %d: %05x is %08x\n%s", name[k], way, a, c.r[a], c.log.c_str());
			}
			// that output alone sleeps and wakes, as without the take-over
			if (k == kHangs) { CHECK(!idGen9Arm(&p.o[0]) && c.shows(0), "two pipes run: as today no display off"); continue; }
			CHECK(c.r[0x6C05C] & 1u << 17, "%s, %d: port C is off but has its clock\n%s", name[k], way, c.log.c_str());
			CHECK(idGen9Arm(&p.o[0]) && idSetPower(&p.o[0], false) && !c.runs[0] && idSetPower(&p.o[0], true) && p.alive(0), "%s, %d: off and on\n%s", name[k], way, c.log.c_str());
			p.rules(name[k]);
		}
}

int main()
{
	takeOver();
	joining();
	together();
	cables();
	failing();
	interrupts();
	systemSleep();
	starting();
	waking();
	odd();
	printf("idisp_two: ok (simulated chip)\n");
}
#endif
