// SPDX-License-Identifier: MIT
// idisp with two and three outputs on one Haswell chip (HD 4600), against a simulated chip that keeps to the display manual's rules
// for several pipes (PRM vol. 11a: PLL selection, table of changes, notes of the port sequences; 11b: low power watermarks).
// Whatever is done to one output, the others' registers, clocks and vblanks stay. Simulated: says nothing about a real monitor.
// One output alone: idisp_test.cpp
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
static const u32 kStep = 29;
#endif
static const u32 kWmPipe[3] = {0x45100, 0x45104, 0x45200};

// an EDID whose preferred mode is 1920x1080 at about 60 Hz with this pixel clock (its blanking follows)
struct Edid { uint8_t b[128]; };
static Edid monitor(u32 n, u32 kHz = 148500)
{
	Edid e = {{0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x10, 0xac, 0x06, 0xf0, 0, 0, 0, 0, 0x07, 0x12, 0x01, 0x04, 0xa5, 0x29, 0x1a, 0x78, 0xee}};
	memcpy(e.b + 12, &n, 4);
	for (int i = 38; i < 54; i++) e.b[i] = 1;
	const u32 ht = 2200, vb = kHz * 1000 / ht / 60 - 1080;
	uint8_t *t = e.b + 54;
	t[0] = (uint8_t)(kHz / 10); t[1] = (uint8_t)(kHz / 10 >> 8);
	t[2] = 1920 & 255; t[3] = 280 & 255; t[4] = (1920 >> 8) << 4 | 280 >> 8;
	t[5] = 1080 & 255; t[6] = (uint8_t)vb; t[7] = (uint8_t)((1080 >> 8) << 4 | vb >> 8);
	t[8] = 88; t[9] = 44; t[10] = 4 << 4 | 5; t[17] = 0x1e;
	for (int k = 72; k < 126; k += 18) e.b[k + 3] = 0x10;
	uint8_t s = 0;
	for (int i = 0; i < 127; i++) s = (uint8_t)(s + e.b[i]);
	e.b[127] = (uint8_t)-s;
	return e;
}

struct Chip {
	std::map<u32, u32> r;
	double us = 0, frames[3] = {}, lpOffAt = -1e9, secondAt = -1;
	double firstFrames = 0;                    // of the pipe that ran already when the second came
	int first = -1;
	bool runs[3] = {}, neverStops[3] = {}, stuck[2] = {};      // stuck: a PLL that takes no new value
	int stops[3] = {}, port[3] = {-1, -1, -1};
	bool pchWas = false;
	int dry = 0;
	u32 guard = 0;                             // the outputs nobody may touch now: a bit each, by their pipes
	uint8_t edid[4][128] = {}, dpcd[4][0x700] = {};      // by socket; edid[n][1] = 0: none there
	bool dp[4] = {};
	u32 at = 0, reads = 0, oddRead = 0, oddKind = 0, goneAt = 0;
	std::vector<std::string> bad, wrote;
	std::string log;

	Chip()                                     // as the firmware leaves a chip without a monitor
	{
		r[0x45404] = 0;
		r[0x130040] = 0x44000037; r[0x42014] = 0x24000002; r[0x145D10] = 0x05a2404f; r[0x145D14] = 0x140000a0;
		for (u32 p = 0; p < 5; p++) r[0x46100 + 4 * p] = 7u << 29;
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
		pch();
	}
	u32 sel(int s) { return r[0x46100 + 4 * (u32)s] >> 29; }
	bool pll(u32 n) { return r[n ? 0x46060 : 0x46040] & kOn; }
	bool clock(int s) { return s > 0 && (sel(s) < 3 || ((sel(s) == 4 || sel(s) == 5) && pll(sel(s) - 4))); }
	bool lit(int p) { return runs[p] && r[0x64000 + 0x100 * (u32)port[p]] & kOn; }
	bool shows(int p) { const u32 o = (u32)p * 0x1000; return lit(p) && clock(port[p]) && r[0x60400 + o] & kOn && r[0x70180 + o] & kOn; }
	int count() { return runs[0] + runs[1] + runs[2]; }
	bool lp() { return (r[0x45108] | r[0x4510C] | r[0x45110]) & kOn; }
	void tick(double d)
	{
		us += d;
		for (int p = 0; p < 3; p++) {
			if (runs[p] && !clock(port[p])) { say("pipe %d runs without a clock", p); runs[p] = false; stops[p]++; }
			if (runs[p] && !(r[0x70008 + (u32)p * 0x1000] & kOn) && !neverStops[p]) { runs[p] = false; stops[p]++; }
			if (runs[p]) frames[p] += d / 16667;
		}
		if (count() < 2) secondAt = -1;
		if (count() > 1 && lp()) { say("low power watermarks with %d pipes", count()); r[0x45108] = r[0x4510C] = r[0x45110] = 0; }
	}
	u32 ofPipe(u32 p, u32 a)                   // the bits of a register that belong to this pipe's output
	{
		const u32 s = (u32)port[p], n = sel((int)s), o = p * 0x1000;
		if ((a >= 0x60000 + o && a < 0x60450 + o) || (a >= 0x70000 + o && a < 0x70400 + o) || (a >= 0x68000 + 0x800 * p && a < 0x68100 + 0x800 * p) ||
		    a == 0x45270 + 4 * p || a == 0x46140 + 4 * p || a == 0x46100 + 4 * s || a == kWmPipe[p] || (a >= 0x64000 + 0x100 * s && a < 0x64100 + 0x100 * s) ||
		    (a >= 0x64E00 + 0x60 * s && a < 0x64E60 + 0x60 * s) || (n == 4 && a == 0x46040) || (n == 5 && a == 0x46060) || a == 0x130040) return ~0u;
		return a == 0x45404 ? kOn : 0;
	}
	void aux(int s)
	{
		const u32 c = 0xE4010 + 0x100 * (u32)s;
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
			static const u32 want[3] = {20, 10, 6};
			const bool ok = clock(s) && r[0x64000 + 0x100 * (u32)s] & kOn && sel(s) < 3 && m[0x100] == want[sel(s)];
			m[0x202] = m[0x203] = ok ? 0x77 : 0;
			m[0x204] = ok;
			for (u32 i = 0; i < len; i++) out[1 + i] = m[ad + i];
			n = 1 + len;
		}
		for (u32 i = 0; i < 20; i += 4) r[c + 4 + i] = (u32)out[i] << 24 | (u32)out[i + 1] << 16 | (u32)out[i + 2] << 8 | out[i + 3];
		r[c] = (r[c] & ~(kOn | 0x1fu << 20)) | 1u << 30 | n << 20;
	}
	u32 waits() { return r[0x44008]; }
	void pch()                                 // an edge of the other chip's interrupt stays in DEIIR
	{
		const bool now = r[0xC4008] & r[0xC400C];
		if (now && !pchWas) r[0x44008] |= 1u << 28 & ~r[0x44004];
		pchWas = now;
	}
	void vblank(u32 p) { r[0x44008] |= 1u << (5 * p) & ~r[0x44004]; }
	uint8_t *ddc()                             // pins 5, 4, 6 are ports B, C, D
	{
		static const int s[7] = {0, 0, 0, 0, 2, 1, 3};
		const int k = s[r[0xC5100] % 7];
		return k && edid[k][1] && !dp[k] && (r[0xC5104] >> 1 & 0x7f) == 0x50 ? edid[k] : nullptr;
	}
	u32 rd(u32 a)
	{
		reads++;
		for (u32 p = 0; p < 3; p++) {              // timings and plane of a pipe that is on without a clock: may hang a real machine
			const u32 o = a - p * 0x1000;
			if (((o >= 0x60000 && o < 0x60060) || (o >= 0x70040 && o < 0x70300)) && r[0x70008 + p * 0x1000] & kOn && !clock((int)(r[0x60400 + p * 0x1000] >> 28 & 7))) dry++;
		}
		tick(1);
		if (goneAt && reads >= goneAt) return ~0u;
		u32 v = r.count(a) ? r[a] : 0;
		if (a == 0x45404) v = v & kOn ? 0xC0000000 : 0x40000000;
		if (a == 0xC4000) { v = 0; for (int i = 1; i < 4; i++) if (edid[i][1] && r[0xC4030] & 0x10u << (8 * (i - 1))) v |= 1u << (20 + i); }
		if (a == 0xC5108) v = ddc() ? 1u << 11 : 1u << 10;
		if (a == 0xC510C && ddc()) { memcpy(&v, ddc() + at % 128, 4); at += 4; }
		if (a == 0x44008) v = waits();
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
		if (goneAt && reads >= goneAt) return;
		const u32 was = r.count(a) ? r[a] : 0;
		{ char b[40]; snprintf(b, sizeof b, "%06x=%08x", a, v); wrote.push_back(b); }
		for (u32 p = 0; p < 3; p++) if (guard & 1u << p && (v ^ was) & ofPipe(p, a)) say("pipe %u's register %05x: %08x -> %08x", p, a, was, v);
		if (a == 0x46040 || a == 0x46060) for (int s = 0; s < 5; s++) if (sel(s) == (a == 0x46040 ? 4u : 5u) && (v != was || r[0x64000 + 0x100 * (u32)s] & kOn)) say("PLL %05x written while port %c points to it", a, 'A' + s);
		for (u32 s = 1; s < 4; s++) if (a == 0x46100 + 4 * s && v != was && r[0x64000 + 0x100 * s] & kOn) say("port %u's clock changed while it is on", s);
		if (a == 0x44040) { r[a] = was & ~v; return; }
		for (u32 i = 0; i < 3; i++) if (a == 0x45108 + 4 * i) {
			if (was & kOn && !(v & kOn)) { lpOffAt = us; for (u32 j = i + 1; j < 3; j++) if (r[0x45108 + 4 * j] & kOn) say("LP%u off before LP%u", i + 1, j + 1); }
		}
		if ((a == 0x46040 && stuck[0]) || (a == 0x46060 && stuck[1])) return;
		r[a] = v;
		if (a == 0xC5104) at = 0;
		if (a == 0x44008 || a == 0xC4008) r[a] = was & ~v;
		if (a == 0xC4030) r[a] = v & ~0x030303u;
		if (a == 0xC4008 || a == 0xC400C) pch();
		for (u32 p = 0; p < 3; p++) {
			const u32 o = p * 0x1000;
			if (a == 0x46140 + 4 * p && v) port[p] = (int)(v >> 29) - 1;
			if (a == 0x70008 + o && v & kOn && !(was & kOn)) {
				if (!clock(port[p])) say("pipe %u on without a clock", p);
				for (u32 q = 0; q < 3; q++) if (q != p && runs[q] && port[q] == port[p]) say("two pipes on port %d", port[p]);
				if (r[0x70180 + o] & kOn) say("pipe %u on with its plane", p);
				if (count() == 1) {
					first = runs[0] ? 0 : runs[1] ? 1 : 2;
					secondAt = us;
					firstFrames = frames[first];
					if (us - lpOffAt < 16667) say("the second pipe on %.0f us after the low power watermarks went off", us - lpOffAt);
				}
				runs[p] = true;
			}
			if (a == 0x64100 + 0x100 * p && v & kOn && !(was & kOn) && secondAt >= 0 && first >= 0) firstFrames = frames[first];
			if (a == 0x70180 + o && v & kOn && !(was & kOn) && secondAt >= 0 && (int)p != first && count() == 2 && (u32)frames[first] - (u32)firstFrames < 2)
				say("pipe %u's plane %u blanks after the pipe", p, (u32)frames[first] - (u32)firstFrames);
		}
		for (int s = 1; s < 4; s++) if (a == 0xE4010 + 0x100 * (u32)s) { r[a] = v & ~(1u << 30 | 1u << 28 | 1u << 25); if (v & kOn) aux(s); }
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

struct Outs {
	Chip c;
	IDisp o[3];
	int outs;
	Outs(const Outs &) = delete;
	void begin()
	{
		memset(&o, 0x5a, sizeof o);
		o[0] = IDisp{};
		o[0].io = {&c, ioRd, ioWr, ioDelay, ioLog};
		o[0].gen = kIDHaswell;
		o[0].ddi = -1;
	}
	void join()
	{
		for (int i = 1; i < outs; i++) {
			CHECK(idJoin(&o[i], &o[0]), "join %d", i);
			IDChip junk;                       // what a further one has of the chip's own part is never used
			memset(&junk, 0xa5, sizeof junk);
			junk.io = o[0].io; junk.gen = o[0].gen; junk.ultULX = false;
			(IDChip &)o[i] = junk;
		}
	}
	explicit Outs(int outputs = 3) : outs(outputs)
	{
		begin();
		CHECK(!idProbe(&o[0]) && idColdStart(&o[0]), "cold start\n%s", c.log.c_str());
		join();
	}
	// beside the firmware's picture: what `was` left on the chip
	Outs(const Chip &was, int outputs) : c(was), outs(outputs)
	{
		c.bad.clear(); c.log.clear(); c.wrote.clear();
		begin();
		CHECK(idProbe(&o[0]), "the firmware's picture");
	}
	void rules(const char *what) { CHECK(c.bad.empty(), "%s: %s (%zu)\n%s", what, c.bad[0].c_str(), c.bad.size(), c.log.c_str()); }
	u32 others(int n) { u32 m = 0; for (int i = 0; i < outs; i++) if (i != n && o[i].on) m |= 1u << o[i].pipe; return m; }
	bool find(int n)
	{
		IDisp now = o[n];                      // as the kext does it, on a copy
		if (!idFindMonitor(&now, idPlugged(&o[n]))) return false;
		idTake(&o[n], &now);
		return true;
	}
	bool set(int n, const FBMode &m)
	{
		IDState s;
		if (!idCompute(&o[n], m, IDSurface{(u32)(n + 1) << 25, (u32)m.srcW * 4}, &s)) return false;
		c.guard = others(n);
		const bool r = idSetMode(&o[n], &s);
		c.guard = 0;
		return r;
	}
	static FBMode hd(u32 kHz, u32 w = 1920, u32 h = 1080)
	{
		FBMode m = {};
		m.hActive = m.srcW = (uint16_t)w; m.vActive = m.srcH = (uint16_t)h;
		m.hBlank = 160; m.hSyncOff = 48; m.hSyncW = 32; m.vBlank = 62; m.vSyncOff = 3; m.vSyncW = 5;
		m.pclkKHz = kHz;
		return m;
	}
	bool mode(int n, u32 kHz = 148500) { return set(n, hd(kHz)); }
	bool big(int n, u32 kHz) { return set(n, hd(kHz, 3840, 2160)); }
	bool power(int n, bool on)
	{
		c.guard = others(n);
		const bool r = idSetPower(&o[n], on);
		c.guard = 0;
		return r;
	}
	bool alive(int n) { const int p = o[n].pipe; const double f = c.frames[p]; c.tick(100000); return o[n].on && c.shows(p) && c.frames[p] > f + 4; }
	bool all() { for (int i = 0; i < outs; i++) if (!alive(i)) return false; return true; }
	size_t said(const char *what) { size_t n = 0; for (size_t at = 0; (at = c.log.find(what, at)) != std::string::npos; at++) n++; return n; }
	void plug(int dp)                          // a bit for each socket with DisplayPort
	{
		for (int i = 0; i < outs; i++) { const Edid e = monitor((u32)i + 1); c.plug(i + 1, e.b, dp >> i & 1); }
		for (int i = 0; i < outs; i++) if (!o[i].on) CHECK(find(i), "output %d\n%s", i, c.log.c_str());
	}
};

// HDMI takes the PLLs, DisplayPort none; low power watermarks only for one alone; the others go on whatever one does
static void together()
{
	for (int outs = 2; outs < 4; outs++) for (int dp = 0; dp < 1 << outs; dp++) {
		Outs p(outs);
		p.plug(dp);
		for (int i = 0; i < outs; i++) CHECK(p.mode(i) && p.c.lp() == (i == 0), "output %d, low power %d\n%s", i, p.c.lp(), p.c.log.c_str());
		CHECK(p.all(), "all\n%s", p.c.log.c_str());
		for (int s = 1; s <= outs; s++) CHECK((p.c.sel(s) < 3) == (dp >> (s - 1) & 1), "port %d: clock %u", s, p.c.sel(s));
		for (int n = 0; n < outs; n++) {
			int was[3];
			memcpy(was, p.c.stops, sizeof was);
			for (u32 k : {119000u, 154000u, 148500u}) {
				// with three on HDMI a third rate has no PLL: only the one that both others share leaves room
				CHECK(p.mode(n, k) && p.alive(n), "output %d at %u\n%s", n, k, p.c.log.c_str());
			}
			CHECK(p.power(n, false) && !p.o[n].on && p.c.lp() == (outs == 2), "output %d off, low power %d", n, p.c.lp());
			for (int i = 0; i < outs; i++) if (i != n) CHECK(p.alive(i), "%d goes on", i);
			CHECK(p.power(n, true) && p.all() && !p.c.lp(), "output %d on\n%s", n, p.c.log.c_str());
			for (int i = 0; i < outs; i++) if (i != n) CHECK(p.c.stops[p.o[i].pipe] == was[p.o[i].pipe], "%d stopped", i);
		}
		for (int i = 0; i < outs; i++) for (int j = 0; j < outs; j++) {
			for (int k = 0; k < outs; k++) CHECK(p.power((i + k) % outs, false), "off");
			CHECK(!p.c.lp() && !p.c.count() && !((p.c.r[0x46040] | p.c.r[0x46060]) & kOn), "all off: PLLs %x %x", p.c.r[0x46040], p.c.r[0x46060]);
			for (int k = 0; k < outs; k++) CHECK(p.power((j + k) % outs, true) && p.c.lp() == (k == 0), "on\n%s", p.c.log.c_str());
			CHECK(p.all(), "all on again");
		}
		p.rules("together");
	}
}

// three rates on HDMI: two PLLs
static void plls()
{
	Outs p;
	p.plug(0);
	CHECK(p.mode(0, 148500) && p.mode(1, 154000) && p.c.sel(1) == 4 && p.c.sel(2) == 5, "two rates");
	const auto before = p.c.r;
	for (int i = 0; i < 3; i++) CHECK(!p.mode(2, 119000) && !p.o[2].on, "a third rate");
	CHECK(p.c.r == before && p.said("PLLs run at other rates") == 1 && p.alive(0) && p.alive(1), "refused\n%s", p.c.log.c_str());
	CHECK(p.mode(2, 154000) && p.c.sel(3) == 5 && p.all(), "one that runs already\n%s", p.c.log.c_str());
	CHECK(p.power(1, false) && p.alive(2) && p.c.pll(1), "the shared PLL stays");
	CHECK(p.power(1, true) && p.power(2, false) && p.all() == false && p.alive(1) && p.alive(0), "either way");
	CHECK(p.mode(0, 119000) && p.c.sel(1) == 4 && p.mode(1, 148500) && p.c.sel(2) == 5, "new rates");
	CHECK(!p.power(2, true) && !p.o[2].on, "its rate is gone\n%s", p.c.log.c_str());
	const Edid e = monitor(9);
	p.c.plug(3, e.b, true);
	CHECK(p.find(2) && p.mode(2, 154000) && p.all() && p.c.sel(3) < 3, "DisplayPort needs none\n%s", p.c.log.c_str());
	p.rules("PLLs");
}

static void memory()
{
	Outs p;
	p.plug(7);
	CHECK(p.big(0, 297000) && p.big(1, 297000) && p.big(2, 297000) && p.all() && !p.said("stays as it is"), "three at 4K30\n%s", p.c.log.c_str());
	CHECK(p.big(0, 533000) && p.big(1, 330000) && p.all(), "1160 MHz\n%s", p.c.log.c_str());
	CHECK(p.big(2, 325000) && p.all() && !p.said("stays as it is"), "1188 MHz, the most\n%s", p.c.log.c_str());
	const auto before = p.c.r;
	for (int i = 0; i < 3; i++) CHECK(!p.big(2, 330000), "1193 MHz");
	CHECK(p.c.r == before && p.said("memory is sure") == 1 && p.all(), "the mode before stays\n%s", p.c.log.c_str());
	CHECK(p.power(2, false) && p.big(1, 533000) && !p.power(2, true) && !p.o[2].on && p.alive(0) && p.alive(1), "no way back");
	CHECK(p.mode(1) && p.power(2, true) && p.all(), "until there is room\n%s", p.c.log.c_str());
	p.rules("memory");
	Outs l;                                    // memory that answers after 6 us: 533 MHz needs a watermark of 202 there, 127 is the most
	l.plug(7);
	l.o[0].memLat[0] = 60;
	CHECK(l.big(0, 533000) && l.mode(0) && l.mode(1), "alone every mode goes\n%s", l.c.log.c_str());
	CHECK(!l.big(1, 533000) && l.said("memory is sure") == 1 && l.alive(0) && l.alive(1), "slow memory\n%s", l.c.log.c_str());
	l.rules("slow memory");
	Outs q;                                    // a picture made smaller reads more
	q.plug(7);
	CHECK(q.big(0, 533000) && q.mode(1), "two");
	FBMode m = Outs::hd(200000);
	m.srcW = 3840; m.srcH = 2160; m.scaled = 1;
	IDState s;
	if (idCompute(&q.o[2], m, IDSurface{3u << 25, 3840 * 4}, &s)) CHECK(!q.set(2, m) && q.alive(0) && q.alive(1), "scaled down: 800 MHz\n%s", q.c.log.c_str());
	q.rules("scaled");
}

// the firmware's picture on any pipe: the others come beside it, and it can come back
static void beside()
{
	for (int fw = 0; fw < 3; fw++) for (int dp = 0; dp < 8; dp++) {
		Outs a;
		a.plug(dp);
		CHECK(a.mode(fw, 119000) && a.alive(fw), "the firmware's");
		Outs p(a.c, 3);
		CHECK(p.o[0].pipe == fw && p.o[0].on && idReadSink(&p.o[0]) && idCanSetModes(&p.o[0]), "pipe %d", p.o[0].pipe);
		p.join();
		CHECK(p.o[1].pipe != fw && p.o[2].pipe != fw && p.o[1].pipe != p.o[2].pipe, "pipes %d %d %d", p.o[0].pipe, p.o[1].pipe, p.o[2].pipe);
		CHECK(p.find(1) && p.find(2), "monitors\n%s", p.c.log.c_str());
		CHECK(p.mode(1) && p.alive(0) && p.mode(0) && p.mode(2) && p.all(), "beside it\n%s", p.c.log.c_str());
		p.c.guard = p.others(0);
		CHECK(idRestoreFirmware(&p.o[0]), "back\n%s", p.c.log.c_str());
		p.c.guard = 0;
		CHECK(p.all() && !p.c.lp(), "the firmware's beside the others");
		CHECK(p.power(1, false) && p.power(2, false) && p.alive(0) && p.c.lp(), "alone again");
		p.rules("beside");
	}
}

// the firmware lit two
static void firmwareTwo()
{
	for (int dp = 0; dp < 4; dp++) for (int silent = 0; silent < 2; silent++) {
		Outs a;
		a.plug(dp);
		CHECK(a.mode(0) && a.mode(1, 119000), "the firmware's");
		if (silent) a.c.plug(2, nullptr, dp >> 1 & 1);
		Outs p(a.c, 3);
		IDisp work;
		CHECK(!idFwOnly(&p.o[0], &work), "without an EDID");
		CHECK(idReadSink(&p.o[0]) && !idCanSetModes(&p.o[0]), "two");
		// a laptop panel (its transcoder, port A) or VGA (port E, SPLL) runs too: nothing is touched
		for (u32 at : {0x7F008u, 0x64000u, 0x64400u, 0x46020u}) {
			const u32 was = p.c.r[at];
			const size_t n = p.c.wrote.size();
			p.c.r[at] = was | kOn;
			CHECK(!idFwOnly(&p.o[0], &work) && p.c.wrote.size() == n && !idCanSetModes(&p.o[0]) && p.c.shows(0) && p.c.shows(1), "%05x on\n%s", at, p.c.log.c_str());
			p.c.r[at] = was;
		}
		if (!silent) {                             // the other one has no clock: nothing of it is asked, nothing changes
			Outs q(p.c, 3);
			CHECK(idReadSink(&q.o[0]), "monitor");
			q.c.r[0x46108] = 7u << 29;
			const size_t n = q.c.wrote.size();
			q.c.dry = 0;
			CHECK(!idFwOnly(&q.o[0], &work) && !q.c.dry && q.c.wrote.size() == n && q.c.shows(0), "%d registers of a dead pipe", q.c.dry);
		}
		CHECK(idFwOnly(&p.o[0], &work) == !silent && idCanSetModes(&p.o[0]) == !silent, "ours\n%s", p.c.log.c_str());
		CHECK(p.c.shows(0) && p.c.shows(1) == !!silent, "the other one");
		if (silent) { IDisp x; CHECK(!idJoin(&x, &p.o[0]), "no further one"); continue; }
		p.join();
		CHECK(p.find(1) && p.find(2) && p.mode(0) && p.mode(1) && p.mode(2) && p.all(), "three\n%s", p.c.log.c_str());
		p.rules("firmware's two");
	}
}

static void failing()
{
	for (int n = 0; n < 3; n++) {
		Outs p;
		p.plug(1 << ((n + 1) % 3));
		const int x = (n + 1) % 3, y = (n + 2) % 3;
		CHECK(p.mode(x) && p.mode(y, 154000), "two");
		const u32 mine = p.c.sel(y + 1) == 4 ? 1 : 0;
		p.c.stuck[mine] = true;
		CHECK(!p.mode(n, 119000) && !p.o[n].on && p.alive(x) && p.alive(y), "no lock\n%s", p.c.log.c_str());
		p.c.stuck[mine] = false;
		CHECK(p.mode(n, 119000) && p.all(), "lock again\n%s", p.c.log.c_str());
		p.rules("failing");
	}
}

static void blanks()
{
	Outs p;
	Chip &c = p.c;
	p.plug(2);
	for (int i = 0; i < 3; i++) CHECK(p.mode(i), "three");
	IDisp *a = &p.o[0];
	for (auto &o : p.o) idIrqEnable(&o, true, true);
	for (u32 m = 1; m < 8; m++) {
		u32 want = 0;
		for (u32 i = 0; i < 3; i++) if (m >> i & 1) { c.vblank(i); want |= idEvVblank(i); }
		CHECK(c.waits() && idIrq(a, 1000) == want && !c.waits() && c.r[0x4400C] & kOn, "vblanks %u", m);
	}
	for (int n = 0; n < 3; n++) {
		c.vblank((u32)(n + 1) % 3);
		CHECK(p.mode(n, n == 1 ? 119000 : 148500) && p.power(n, false) && p.power(n, true), "mode, off, on");
		CHECK((c.r[0x4400C] & 0x10000421) == 0x10000421 && !(c.r[0x44004] & 0x10000421), "all vblanks %08x %08x", c.r[0x4400C], c.r[0x44004]);
		CHECK(idIrq(a, 1000) == idEvVblank((u32)(n + 1) % 3), "the one that waited");
	}
	const Edid e = monitor(7);
	c.plug(3, e.b);
	idIrqEnable(&p.o[1], true, true);
	CHECK(idIrq(a, 1000) & kIDEvHotplug, "the socket's event isn't lost by another's call");
	CHECK(!idIrqCheck(a), "nothing lost");
	c.r[0x4400C] &= ~kOn;
	CHECK(idIrqCheck(a) && c.r[0x4400C] & kOn, "the check");
	idIrqDisable(&p.o[2]);
	c.vblank(2);
	c.vblank(0);
	CHECK(idIrq(a, 1000) == idEvVblank(0), "the third one's off");
	idIrqDisable(&p.o[0]);
	CHECK(c.r[0x4400C] >> 28 & 1, "hot plug for the second one");
	idIrqDisable(&p.o[1]);
	CHECK(!c.r[0x4400C] && !c.r[0xC400C], "none");
	p.rules("vblanks");
}

// further outputs without a monitor change nothing at all
static void alone()
{
	std::vector<std::string> w[2];
	std::string l[2];
	for (int more = 0; more < 2; more++) for (int dp = 0; dp < 2; dp++) {
		Outs p(more ? 3 : 1);
		const Edid e = monitor(1);
		p.c.plug(1, e.b, dp);
		CHECK(p.find(0) && p.mode(0) && p.alive(0), "alone");
		if (more) for (int i = 1; i < 3; i++) idIrqEnable(&p.o[i], false, false);
		p.c.wrote.clear();
		idIrqEnable(&p.o[0], true, true);
		CHECK(p.mode(0, 119000) && p.power(0, false) && p.power(0, true) && p.mode(0), "alone");
		idIrqEnable(&p.o[0], false, true);
		CHECK(idRestoreFirmware(&p.o[0]) == false && p.mode(0), "again");
		for (auto &s : p.c.wrote) w[more].push_back(s);
		l[more] += p.c.log;
		p.rules("alone");
	}
	CHECK(w[0] == w[1] && l[0] == l[1] && w[0].size() > 500, "%zu writes, %zu with outputs that have no monitor", w[0].size(), w[1].size());
}

// one wrong answer anywhere in the third's start, or the chip gone: the running two aren't touched
static void odd()
{
	u32 total = 0, runs = 0;
	for (u32 kind = 0; kind < 4; kind++) for (u32 at = 0;; at += kStep) {
		Outs p;
		p.plug(2);
		CHECK(p.mode(0) && p.mode(1), "two");
		const u32 from = p.c.reads;
		int was[3];
		memcpy(was, p.c.stops, sizeof was);
		if (at) { p.c.oddRead = from + at; p.c.oddKind = kind; }
		(void)p.mode(2, 154000);
		if (!at) total = p.c.reads - from;
		CHECK(p.alive(0) && p.alive(1) && p.c.stops[0] == was[0] && p.c.stops[1] == was[1], "read %u, kind %u\n%s", at, kind, p.c.log.c_str());
		for (auto &b : p.c.bad) CHECK(b.find("pipe 0's") && b.find("pipe 1's"), "read %u, kind %u: %s", at, kind, b.c_str());
		runs++;
		if (at > total) break;
	}
	for (u32 at = 1; at < total; at += kStep) {
		Outs p;
		p.plug(2);
		CHECK(p.mode(0) && p.mode(1), "two");
		p.c.goneAt = p.c.reads + at;
		(void)p.mode(2, 154000);                 // may say yes if the chip goes right at the last look at the frame counter
		CHECK(!p.mode(2, 119000) && !p.power(2, true), "a chip that is gone at read %u of %u\n%s", at, total, p.c.log.c_str());
	}
	printf("odd answers: %u runs, %u reads each\n", runs, total);
}

int main()
{
	alone();
	together();
	plls();
	memory();
	beside();
	firmwareTwo();
	failing();
	blanks();
	odd();
	printf("idisp_hsw_two: ok (simulated chip)\n");
}
