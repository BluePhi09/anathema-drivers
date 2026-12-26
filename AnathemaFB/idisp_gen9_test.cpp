// SPDX-License-Identifier: MIT
// Host test of idisp_gen9.cpp: a Skylake output off and on again, against a SIMULATED chip. No Gen9 chip was recorded for it: the
// start values are made by hand from Intel's Skylake PRM (volumes 2c, 12), which also gives the rules of order the chip here checks.
// ./test.sh, or c++ -std=gnu++17 -Wall -Wextra -Werror idisp_gen9_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp -o /tmp/t && /tmp/t
#include "idisp.h"
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(c, ...) do { if (!(c)) { printf("FAILED %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

static const uint32_t kOn = 1u << 31;
typedef std::map<uint32_t, uint32_t> Regs;

// pipe, port (1 B .. 3 D), DisplayPort or not. The numbers are spelled out on purpose: the driver's own names would agree with themselves
struct File {                              // the register file, flat: the sweeps ask it some hundred million times
	std::vector<uint32_t> v = std::vector<uint32_t>(0x70000 / 4);
	uint32_t &operator[](uint32_t a) { CHECK(a >= 0x40000 && a < 0xB0000 && !(a & 3), "register %x", a); return v[(a - 0x40000) / 4]; }
};

struct Chip {
	File r;
	int p, port;
	bool dp;
	double us = 0, frames = 100;
	uint8_t dpcd[0x700] = {};
	std::vector<std::string> bad;          // broken rules of order
	std::string log;
	int lines = 0;
	uint32_t reads = 0, writes = 0;
	// faults
	uint32_t goneAt = 0, zeroAt = 0;       // from this access on: ones, zeros
	uint32_t oddRead = 0, oddKind = 0;     // the n-th read alone answers wrongly
	uint32_t lostWrite = 0;                // the n-th write alone does nothing
	bool neverStops = false, neverIdle = false, deaf = false, silent = false, frozen = false;
	int deafFor = 0;                       // that many trainings fail
	uint32_t writesGone = 0;
	// state behind the registers
	bool pipeRuns = true, planeShown = true, chickenPulse = false;
	double planeOffAt = 0, bufOnAt = 0, bufOffAt = -1;
	uint32_t surfLive = 0;

	uint32_t T() const { return (uint32_t)p * 0x1000; }
	uint32_t D() const { return (uint32_t)port * 0x100; }
	uint32_t &at(uint32_t a) { return r[a]; }
	void say(const char *f, ...) __attribute__((format(printf, 2, 3)))
	{
		char b[200];
		va_list a;
		va_start(a, f);
		vsnprintf(b, sizeof b, f, a);
		va_end(a);
		bad.push_back(b);
	}
	bool clock() { return !(at(0x6C05C) & 1u << (15 + port)) && at(0x6C060) >> (8 * (at(0x6C05C) >> (3 * port + 1) & 3)) & 1 && at(0x46010) >> 30 == 3; }
	void tick(double d)
	{
		us += d;
		if (pipeRuns && !clock()) say("the pipe runs without a clock: a real machine may hang");
		if (pipeRuns && !frozen && at(0x46140 + 4 * p) && at(0x60400 + T()) & kOn) frames += d / 16667;
		if (pipeRuns && !(at(0x70008 + T()) & kOn) && !neverStops) pipeRuns = false;
	}
	void aux()
	{
		uint32_t c = 0x64010 + D();
		uint8_t b[20] = {}, out[20] = {};
		for (int i = 0; i < 20; i++) b[i] = (uint8_t)(at(c + 4 + (i & ~3)) >> (24 - 8 * (i & 3)));
		us += 300;
		if (silent || !(at(0x45404) & 1u << (2 + 2 * port))) { at(c) = (at(c) & ~kOn) | 1u << 28; return; }
		uint32_t cmd = b[0] >> 4, addr = (b[0] & 15u) << 16 | b[1] << 8 | b[2], len = b[3] + 1u, n = 1;
		if (cmd == 8) for (uint32_t i = 0; i < len; i++) dpcd[addr + i] = b[4 + i];
		if (cmd == 9) {
			// it sees the port only if clock, lanes and pattern are right; wants voltage step 1, then equalization in its own pattern
			uint32_t buf = at(0x64000 + D()), tp = at(0x64040 + D()), pat = tp >> 8 & 7;
			bool link = clock() && buf & kOn && tp & kOn && us - bufOnAt >= 518 && dpcd[0x100] == 10 && (dpcd[0x101] & 0x1f) == (buf >> 1 & 7) + 1 && dpcd[0x600] == 1;
			bool cr = link && !deaf && !deafFor && (buf >> 24 & 15) >= 4, eq = cr && (dpcd[0x102] & 3) == (pat == 1 ? 2 : pat == 4 ? 3 : 9);
			for (int i = 0; i < 2; i++) dpcd[0x202 + i] = eq ? 0x77 : cr ? 0x11 : 0;
			dpcd[0x204] = eq;
			dpcd[0x206] = dpcd[0x207] = 0x11;
			for (uint32_t i = 0; i < len; i++) out[1 + i] = dpcd[addr + i];
			n = 1 + len;
		}
		for (int i = 0; i < 20; i += 4) at(c + 4 + i) = (uint32_t)out[i] << 24 | out[i + 1] << 16 | out[i + 2] << 8 | out[i + 3];
		at(c) = (at(c) & ~(kOn | 0x1fu << 20)) | 1u << 30 | n << 20;
	}
	uint32_t rd(uint32_t a)
	{
		reads++;
		us += 1;
		if (goneAt && reads + writes >= goneAt) return ~0u;
		if (zeroAt && reads + writes >= zeroAt) return 0;
		uint32_t v = at(a);
		if (a == 0x70008 + T()) v = (v & ~(1u << 30)) | (pipeRuns ? 1u << 30 : 0);
		if (a == 0x70040 + T()) v = (uint32_t)frames;
		if (a == 0x70048 + T()) v = (uint32_t)((uint32_t)frames * 16667.0);
		if (a == 0x64000 + D()) v = (v & ~(1u << 7)) | (!neverIdle && !(v & kOn) && us - bufOffAt > 8 ? 1u << 7 : 0);
		if (a == 0x64044 + D()) v = (at(0x64040 + D()) >> 8 & 7) == 2 ? 1u << 25 : 0;
		if (oddRead == reads) return oddKind == 0 ? ~0u : oddKind == 1 ? 0 : oddKind == 2 ? v ^ kOn : v ^ 0x00010101;
		return v;
	}
	void wr(uint32_t a, uint32_t v)
	{
		writes++;
		us += 1;
		if (goneAt && reads + writes >= goneAt) { writesGone++; return; }
		if (zeroAt && reads + writes >= zeroAt) return;
		if (lostWrite == writes) return;
		uint32_t was = at(a), t = T(), buf = at(0x64000 + D()), conf = at(0x70008 + t), func = at(0x60400 + t);
		bool planes = false;
		for (uint32_t i = 1; i < 4; i++) planes = planes || at(0x70080 + t + 0x100 * i) & kOn;
		at(a) = v;
		if (a == 0x64010 + D()) { at(a) = v & ~(1u << 30 | 1u << 28 | 1u << 25); if (v & kOn) aux(); return; }     // done and errors: cleared by ones
		if (a > 0x64010 + D() && a < 0x64028 + D()) return;
		if (a == 0x70008 + t) {
			if (v & kOn && !(conf & kOn)) {
				if (!clock()) say("pipe on without a clock");
				if (!(func & kOn)) say("pipe on before the transcoder");
				if (at(0x46140 + 4 * p) != (uint32_t)(port + 1) << 29) say("pipe on without the transcoder's clock");
				if (dp && (!(buf & kOn) || (at(0x64040 + D()) >> 8 & 7) != 3)) say("DisplayPort: pipe on before the link is trained");
				pipeRuns = true;
			}
			if (!(v & kOn) && conf & kOn) {
				if (planes || us - planeOffAt < 16667) say("pipe off while a plane may be on");
				if (at(0x650C0) & 4u << (4 * p)) say("pipe off with sound on");
			}
			return;
		}
		if (a == 0x60400 + t) { if ((v ^ func) & kOn && pipeRuns) say("transcoder switched under a running pipe"); return; }
		if (a == 0x46140 + 4u * p) {
			if (func & kOn && !v) say("transcoder clock off before the transcoder");
			if (v && !clock()) say("transcoder clock from a port without one");
			return;
		}
		if (a == 0x64000 + D()) {
			if (v & kOn && !(was & kOn)) {
				bufOnAt = us;
				if (!clock()) say("port on without a clock");
				if (dp && !(at(0x64040 + D()) & kOn)) say("DisplayPort: port on before DP_TP_CTL");
				if (!dp && !pipeRuns) say("HDMI: port on before the pipe");
				if (!dp && !chickenPulse) say("HDMI: no training override (#1143)");
			}
			if (!(v & kOn) && was & kOn) {
				bufOffAt = us;
				if (at(0x46140 + 4 * p)) say("port off before the transcoder's clock");
				if (func & kOn || pipeRuns) say("port off under the pipe");
				if (dp && !silent && dpcd[0x600] != 2) say("the monitor wasn't told to sleep");
			}
			return;
		}
		if (a == 0x64040 + D()) {
			if (!(v & kOn) && buf & kOn) say("DP_TP_CTL off before the port");
			if (deafFor && !(was >> 8 & 7) && !(v & kOn)) deafFor--;
			return;
		}
		if (a == 0x6C05C) {
			if ((v ^ was) & ~(1u << (15 + port))) say("DPLL_CTRL2: another port's bits changed");
			if (v & 1u << (15 + port)) {
				if (buf & kOn || !(us - bufOffAt > 8 || neverIdle)) say("the port's clock off before the port is idle");
				if (pipeRuns) say("the port's clock off under the pipe");
			}
			return;
		}
		if (a == 0x420C0 + 4u * (port - 1)) {
			if ((v & 3u << 18) == 3u << 18) chickenPulse = true;
			return;
		}
		if (a >= 0x64E00u + 0x60 * port && a < 0x64E50u + 0x60 * port) { if (buf & kOn) say("buffer table written under a running port"); return; }
		if ((a >= 0x60000 + t && a <= 0x60018 + t) || (a >= 0x6002C + t && a <= 0x60044 + t)) { if (pipeRuns) say("timing %05x written under a running pipe", a); return; }
		if (a == 0x6001C + t || a == 0x70030 + t || a == 0x60410 + t || a == 0x45270 + 4u * p) return;
		if (a == 0x60200 + t || (a >= 0x60220 + t && a < 0x60240 + t)) return;
		if (a >= 0x68160u + 0x800 * p && a <= 0x68294u + 0x800 * p) return;
		if (a >= 0x70080 + t && a < 0x70400 + t) {
			uint32_t o = (a - t) & 0xff, k = (a - t - 0x70080) >> 8;
			if (o == 0x9C && a - t >= 0x7019C) {
				bool on = at(0x70180 + t + 0x100 * (((a - t) >> 8) - 0x701)) & kOn;
				if (on && !pipeRuns) say("plane on without a pipe");
				if (!on) planeOffAt = us;
				if (a == 0x7019C + t) { planeShown = on; surfLive = v; }
			}
			(void)k;
			return;
		}
		if (a == 0x650C0) return;
		if (a == 0x43208) { if (v & kOn) say("frame buffer compression turned on"); return; }
		say("a register nobody may write: %05x = %08x", a, v);
	}
	// the picture as macOS left it, and the monitor hears it
	bool shows() { return pipeRuns && planeShown && clock() && at(0x64000 + D()) & kOn && at(0x60400 + T()) & kOn && at(0x70180 + T()) & kOn && at(0x46140 + 4 * p) && (!dp || (dpcd[0x204] && (at(0x64040 + D()) >> 8 & 7) == 3)); }
	bool dark() { return !pipeRuns && !(at(0x64000 + D()) & kOn) && at(0x6C05C) & 1u << (15 + port) && !(at(0x60400 + T()) & kOn) && !at(0x46140 + 4 * p) && !(at(0x70180 + T()) & kOn); }
};

static uint32_t ioRd(void *c, uint32_t r) { return ((Chip *)c)->rd(r); }
static void ioWr(void *c, uint32_t r, uint32_t v) { ((Chip *)c)->wr(r, v); }
static void ioDelay(void *c, uint32_t us) { ((Chip *)c)->tick(us); }
static void ioLog(void *c, const char *f, ...)
{
	char b[300];
	va_list a;
	va_start(a, f);
	vsnprintf(b, sizeof b, f, a);
	va_end(a);
	((Chip *)c)->log += std::string(b) + "\n";
	((Chip *)c)->lines++;
}

enum Kind { kHDMI = 0, kDVI = 1, kDP = 2 };

static Chip chip(int p, int port, Kind k, bool scaled = false)
{
	Chip c;
	c.p = p;
	c.port = port;
	c.dp = k == kDP;
	uint32_t t = (uint32_t)p * 0x1000, D = (uint32_t)port * 0x100, pll = k == kDP ? 0 : 1;
	c.r[0x46000] = 0x0000034e;                                       // 337.5 MHz
	c.r[0x46010] = 0xc0000000;
	c.r[0x46014] = pll ? 0xc0000000 : 0;
	c.r[0x6C058] = pll ? 1u << 0 | 1u << 1 | 1u << 6 | 1u << 11 : 1u << 0 | 1u << 1;      // DPLL0 2.7 GHz; DPLL1 HDMI mode
	c.r[0x6C05C] = (0x1fu << 15 & ~(1u << (15 + port))) | 1u << (3 * port) | pll << (3 * port + 1);
	c.r[0x6C060] = pll ? 0x101 : 1;
	if (pll) { c.r[0x6C040] = 0x80400173; c.r[0x6C044] = 0x000003a5; }
	c.r[0x45404] = 0xf0000003 | 3u << (2 + 2 * port);
	c.r[0x45008] = 0xc0000000;
	c.r[0x41000] = kOn;
	c.r[0x650C0] = k == kDVI ? 0 : 5u << (4 * p);
	c.r[0x60400 + t] = kOn | (uint32_t)port << 28 | (uint32_t)k << 24 | 3u << 16 | (k == kDP ? 3u << 1 : 0);
	c.r[0x70008 + t] = 0xc0000000;
	const uint32_t tm[] = {0x0897077f, 0x0897077f, 0x080307d7, 0x04640437, 0x04640437, 0x0440043b};
	for (int i = 0; i < 6; i++) c.r[0x60000 + t + 4 * i] = tm[i];
	if (k == kDP) {
		c.r[0x60030 + t] = 0x7e19999a; c.r[0x60034 + t] = 0x00800000; c.r[0x60040 + t] = 0x00046666; c.r[0x60044 + t] = 0x00080000;
		c.r[0x60410 + t] = 0x21;
		c.r[0x64040 + D] = kOn | 1u << 18 | 3u << 8;
	}
	if (k == kHDMI) { c.r[0x60200 + t] = kOn | 1u << 12; for (int i = 0; i < 8; i++) c.r[0x60220 + t + 4 * i] = 0x0d020000 + i; }
	c.r[0x6001C + t] = scaled ? 0x04ff02cf : 0x077f0437;
	c.r[0x70030 + t] = 0x10;
	c.r[0x45270 + 4 * p] = 0x77;
	c.r[0x46140 + 4 * p] = (uint32_t)(port + 1) << 29;
	c.r[0x64000 + D] = kOn | 1u << 16 | (k == kDP ? 3u << 1 | 4u << 24 : 0);
	for (uint32_t i = 0; i < 20; i++) c.r[0x64E00 + 0x60 * port + 4 * i] = i & 1 ? 0x000000a0 + i : 0x00002016 + i;
	c.r[0x420C0 + 4 * (port - 1)] = 0x1000;
	if (scaled) { c.r[0x68180 + 0x800 * p] = kOn; c.r[0x68174 + 0x800 * p] = 0x07800438; c.r[0x68188 + 0x800 * p] = 1; }
	c.r[0x70180 + t] = 0x84000000; c.r[0x70188 + t] = 0x78; c.r[0x70190 + t] = 0x0437077f; c.r[0x7019C + t] = 0x00040000;
	c.r[0x701A0 + t] = 0xff000000;
	for (int i = 0; i < 8; i++) c.r[0x70240 + t + 4 * i] = 0x80004010 + i;
	c.r[0x70268 + t] = 0x80004020; c.r[0x7027C + t] = 0x01f70000;
	c.dpcd[0] = 0x12; c.dpcd[1] = 10; c.dpcd[2] = 0xc4;
	c.dpcd[0x100] = 10; c.dpcd[0x101] = 0x84; c.dpcd[0x204] = 1; c.dpcd[0x600] = 1;
	c.surfLive = 0x40000;
	return c;
}

static IDisp open(Chip &c)
{
	IDisp d = {};
	d.io = IDIO{&c, ioRd, ioWr, ioDelay, ioLog};
	d.gen = kIDGen9;
	CHECK(idProbe(&d) && d.pipe == c.p && d.ddi == c.port && d.on, "probe");
	return d;
}

static Regs left(const Chip &c)            // without zeros and what the AUX channel holds
{
	Regs o;
	for (uint32_t i = 0; i < c.r.v.size(); i++) {
		std::pair<uint32_t, uint32_t> e{0x40000 + 4 * i, c.r.v[i]};
		if (e.second && !(e.first >= 0x64010u + 0x100 * c.port && e.first < 0x64028u + 0x100 * c.port)) {
			uint32_t v = e.second;
			if (e.first == 0x64000u + 0x100 * c.port) v &= ~(15u << 24);           // DisplayPort: training picks the voltage step
			if (e.first == 0x70008u + 0x1000 * c.p) v &= ~(1u << 30);              // only says that the pipe runs
			if (v) o[e.first] = v;
		}
	}
	return o;
}
static void same(const Regs &a, Chip &c, const char *what)
{
	Regs b = left(c);
	for (auto &e : a) CHECK(b[e.first] == e.second, "%s: %05x was %08x, is %08x\n%s", what, e.first, e.second, b[e.first], c.log.c_str());
	for (auto &e : b) CHECK(!e.second || a.count(e.first), "%s: %05x was 0, is %08x", what, e.first, e.second);
}
static void rules(Chip &c, const char *what) { CHECK(c.bad.empty(), "%s: %s (%zu)\n%s", what, c.bad[0].c_str(), c.bad.size(), c.log.c_str()); }

static void good()
{
	for (int p = 0; p < 3; p++)
		for (int port = 1; port < 4; port++)
			for (Kind k : {kHDMI, kDVI, kDP})
				for (bool scaled : {false, true}) {
					Chip c = chip(p, port, k, scaled);
					Regs was = left(c);
					IDisp d = open(c);
					uint32_t w = c.writes;
					CHECK(idGen9Arm(&d), "%d%d%d: %s", p, port, k, c.log.c_str());
					CHECK(c.writes == w, "arming writes");
					for (int i = 0; i < 3; i++) {
						double t0 = c.us;
						CHECK(idSetPower(&d, false) && !d.on && c.dark(), "off %d%d%d\n%s", p, port, k, c.log.c_str());
						CHECK(!c.dp || c.dpcd[0x600] == 2, "the monitor sleeps");
						CHECK(!(c.at(0x650C0)), "no sound");
						double t1 = c.us;
						w = c.writes;
						CHECK(idSetPower(&d, false) && c.writes == w, "off twice");
						if (i == 1) {
							// as if the output's registers had lost their values with the picture (clocks and wells still there)
							for (auto &e : was) {
								uint32_t a = e.first;
								if (a < 0x60000 || (a >= 0x6C000 && a < 0x6D000) || a == 0x650C0) continue;
								if (a >= 0x420C0 && a < 0x420CC) continue;
								c.at(a) = 0;
							}
							c.at(0x45270 + 4 * p) = 0;
						}
						c.chickenPulse = false;
						CHECK(idSetPower(&d, true) && d.on && c.shows(), "on %d%d%d (%d)\n%s", p, port, k, i, c.log.c_str());
						CHECK(t1 - t0 < 150000 && c.us - t1 < 250000, "off %.0f us, on %.0f us", t1 - t0, c.us - t1);
						if (!p && port == 1 && !scaled && !i) printf("  %s: off %.0f ms, on %.0f ms\n", k == kDP ? "DisplayPort" : k ? "DVI" : "HDMI", (t1 - t0) / 1000, (c.us - t1) / 1000);
						w = c.writes;
						CHECK(idSetPower(&d, true) && c.writes == w, "on twice");
						uint32_t mHz = 0;
						CHECK(idRunning(&d, &mHz) && mHz > 59000 && mHz < 61000, "%u mHz", mHz);
						same(was, c, "back");
						rules(c, "good");
					}
				}
}

static void unarmed()
{
	Chip c = chip(0, 1, kHDMI);
	IDisp d = open(c);
	CHECK(idSetPower(&d, false) && idSetPower(&d, true) && idRestoreFirmware(&d) && !c.writes && d.on && c.shows(), "without the flag nothing is written");
	struct { const char *what; uint32_t a, v; } no[] = {
		{"clock off", 0x6C05C, 0xf8008 | 2 << 3}, {"clock not fixed", 0x6C05C, 0xf0000 & ~(1u << 16)}, {"PLL not locked", 0x6C060, 1}, {"well 2", 0x45404, 0x30000033},
		{"port power", 0x45404, 0xf0000003}, {"data buffer", 0x45008, kOn}, {"VGA plane", 0x41000, 0}, {"other port", 0x46140, 3u << 29},
		{"port off", 0x64100, 0}, {"plane ones", 0x70190, ~0u}, {"no timing", 0x60000, 0}, {"pipe stopping", 0x70008, kOn & 0}, {"display clock", 0x46010, 0},
	};
	for (auto &n : no) {
		c = chip(0, 1, kHDMI);
		d = open(c);
		c.at(n.a) = n.v;
		CHECK(!idGen9Arm(&d) && !d.g9.armed && c.lines == 1, "%s: armed (%d lines)", n.what, c.lines);
		CHECK(idSetPower(&d, false) && !c.writes, "%s: written", n.what);
	}
	struct { const char *what; uint32_t a, v; } dpNo[] = {
		{"eDP rate", 0x6C058, 1 | 4 << 1}, {"HDMI mode", 0x6C058, 1 | 1 << 1 | 1 << 5}, {"width", 0x64100, kOn | 2 << 1}, {"port idle", 0x64140, 0},
		{"empty step", 0x64E00 + 0x60 + 8 * 8, 0},
	};
	for (auto &n : dpNo) {
		c = chip(0, 1, kDP);
		d = open(c);
		c.at(n.a) = n.v;
		if (n.a > 0x64E00) c.at(n.a + 4) = 0;
		CHECK(!idGen9Arm(&d) && c.lines == 1, "%s: armed", n.what);
	}
	c = chip(0, 1, kHDMI);
	d = open(c);
	d.pipes = 2;
	CHECK(!idGen9Arm(&d), "two pipes");
	// armed, then the firmware's state changed: off refuses, the picture stays
	c = chip(0, 1, kHDMI);
	d = open(c);
	CHECK(idGen9Arm(&d), "arm");
	c.at(0x41000) = 0;
	CHECK(!idSetPower(&d, false) && d.on && !c.writes && c.shows(), "off with a VGA plane");
}

static void faults()
{
	// the pipe doesn't stop: the picture is back, and after the second time nobody asks again
	for (Kind k : {kHDMI, kDP}) {
		Chip c = chip(0, 1, k);
		Regs was = left(c);
		IDisp d = open(c);
		CHECK(idGen9Arm(&d), "arm");
		c.neverStops = true;
		for (int i = 0; i < 2; i++) {
			double t = c.us;
			CHECK(!idSetPower(&d, false) && d.on && c.shows(), "stuck pipe\n%s", c.log.c_str());
			CHECK(c.us - t < 500000, "%.0f us", c.us - t);
			same(was, c, "stuck pipe");
		}
		uint32_t w = c.writes;
		CHECK(!idSetPower(&d, false) && c.writes == w && c.lines <= 4, "third time");
		rules(c, "stuck pipe");
	}
	{	// the port never says idle: said, but off and on work
		Chip c = chip(1, 2, kHDMI);
		IDisp d = open(c);
		idGen9Arm(&d);
		c.neverIdle = true;
		CHECK(idSetPower(&d, false) && c.dark() && idSetPower(&d, true) && c.shows(), "never idle\n%s", c.log.c_str());
		rules(c, "never idle");
	}
	{	// DisplayPort monitor switched off: quiet tries, then it is there
		Chip c = chip(0, 2, kDP);
		Regs was = left(c);
		IDisp d = open(c);
		idGen9Arm(&d);
		CHECK(idSetPower(&d, false), "off");
		c.silent = true;
		int lines = c.lines;
		for (int i = 0; i < 20; i++) {
			double t = c.us;
			CHECK(!idSetPower(&d, true) && !d.on && c.dark(), "silent");
			CHECK(c.us - t < 60000, "a try takes %.0f us", c.us - t);
		}
		CHECK(c.lines == lines + 1 && d.g9.onFails == 0, "%d lines", c.lines - lines);
		c.silent = false;
		CHECK(idSetPower(&d, true) && c.shows(), "answers again");
		same(was, c, "silent");
		// another one, with two lanes or a slower link
		CHECK(idSetPower(&d, false), "off");
		c.dpcd[2] = 2;
		CHECK(!idSetPower(&d, true) && !d.on && c.dark(), "two lanes");
		c.dpcd[2] = 0xc4;
		c.dpcd[1] = 6;
		CHECK(!idSetPower(&d, true) && !d.on && c.dark(), "slow link");
		c.dpcd[1] = 0x14;
		CHECK(idSetPower(&d, true) && c.shows(), "the right one\n%s", c.log.c_str());
		rules(c, "monitors");
	}
	{	// training: the first fails; all fail; and works later
		Chip c = chip(0, 1, kDP);
		IDisp d = open(c);
		idGen9Arm(&d);
		CHECK(idSetPower(&d, false), "off");
		c.deaf = true;
		double t = c.us;
		CHECK(!idSetPower(&d, true) && !d.on && c.dark() && d.g9.onFails == 1, "deaf\n%s", c.log.c_str());
		CHECK(c.us - t < 400000, "%.0f us", c.us - t);
		c.deaf = false;
		c.deafFor = 1;
		CHECK(idSetPower(&d, true) && c.shows() && !d.g9.onFails, "second training\n%s", c.log.c_str());
		rules(c, "training");
	}
	for (Kind k : {kHDMI, kDP}) {	// no frames after a start; clocks gone (a system sleep); then the picture
		Chip c = chip(0, 1, k);
		IDisp d = open(c);
		idGen9Arm(&d);
		CHECK(idSetPower(&d, false), "off");
		c.frozen = true;
		double t = c.us;
		CHECK(!idSetPower(&d, true) && !d.on && c.dark(), "frozen\n%s", c.log.c_str());
		CHECK(c.us - t < 1500000, "%.0f us", c.us - t);
		c.frozen = false;
		for (uint32_t a : {0x46010u, 0x6C060u, 0x45404u, 0x45008u}) {
			uint32_t v = c.at(a), w = c.writes;
			c.at(a) = 0;
			CHECK(!idSetPower(&d, true) && !d.on && c.writes == w, "%05x gone, but written", a);
			c.at(a) = v;
		}
		CHECK(idRestoreFirmware(&d) || true, "no effect");
		CHECK(idSetPower(&d, true) && c.shows(), "after all");
		rules(c, "frozen");
	}
}

#if !defined(__OPTIMIZE__) || defined(__SANITIZE_ADDRESS__)
static const uint32_t kStep = 7;           // slow builds take every seventh access, the others all
#else
static const uint32_t kStep = 1;
#endif

// One fault at each single access of off, on, off, on
static void sweeps()
{
	for (Kind k : {kHDMI, kDP}) {
		Chip c0 = chip(0, 1, k);
		const Regs was = left(c0);
		IDisp d0 = open(c0);
		idGen9Arm(&d0);
		uint32_t r0 = c0.reads, w0 = c0.writes;
		CHECK(idSetPower(&d0, false) && idSetPower(&d0, true), "plain");
		uint32_t R = c0.reads - r0, W = c0.writes - w0;
		int refused = 0, dark = 0;
		// the chip gone, or all zeros, from the n-th access on
		for (int zero = 0; zero < 2; zero++)
			for (uint32_t n = 1; n <= R + W; n += kStep) {
				Chip c = chip(0, 1, k);
				IDisp d = open(c);
				idGen9Arm(&d);
				(zero ? c.zeroAt : c.goneAt) = c.reads + c.writes + n;
				double t = c.us;
				int lines = c.lines;
				for (int i = 0; i < 6; i++) idSetPower(&d, i & 1);
				CHECK(c.us - t < 6000000, "%s from %u: %.0f us", zero ? "zeros" : "ones", n, c.us - t);
				CHECK(c.lines - lines <= (zero ? 24 : 7), "%s from %u: %d lines\n%s", zero ? "zeros" : "ones", n, c.lines - lines, c.log.c_str());
				if (zero) continue;
				CHECK(n > R + W - 5 || d.dead, "ones from %u: not noticed", n);
				uint32_t all = c.reads + c.writes;
				CHECK(!d.dead || (!idSetPower(&d, false) && !idSetPower(&d, true) && all == c.reads + c.writes), "ones: still touched");
			}
		// one wrong answer
		for (uint32_t kind = 0; kind < 4; kind++)
			for (uint32_t n = 1; n <= R; n += kStep) {
				Chip c = chip(0, 1, k);
				IDisp d = open(c);
				idGen9Arm(&d);
				c.oddRead = c.reads + n;
				c.oddKind = kind;
				bool off = idSetPower(&d, false);
				CHECK(off ? c.dark() : c.shows(), "odd %u at %u: off %d\n%s", kind, n, off, c.log.c_str());
				refused += !off;
				bool on = idSetPower(&d, true);
				CHECK(on == d.on && (on ? c.shows() : c.dark()), "odd %u at %u: on %d\n%s", kind, n, on, c.log.c_str());
				if (!on) { dark++; CHECK(idSetPower(&d, true) && c.shows(), "odd %u at %u: not even later\n%s", kind, n, c.log.c_str()); }
				same(was, c, "odd");
				rules(c, "odd");
				CHECK(idSetPower(&d, false) && c.dark() && idSetPower(&d, true) && c.shows(), "odd %u at %u: next time\n%s", kind, n, c.log.c_str());
				same(was, c, "odd, next time");
			}
		printf("  %s: %u reads, %u writes; one wrong answer at every %u. read: %d times not off, %d times on only at the next try\n", k == kDP ? "DisplayPort" : "HDMI", R, W, kStep, refused, dark);
		// one write lost: no hang, and the next round is right again
		for (uint32_t n = 1; n <= W; n++) {
			Chip c = chip(0, 1, k);
			IDisp d = open(c);
			idGen9Arm(&d);
			c.lostWrite = c.writes + n;
			double t = c.us;
			idSetPower(&d, false);
			idSetPower(&d, true);
			CHECK(c.us - t < 3000000, "lost write %u: %.0f us", n, c.us - t);
			for (int i = 0; i < 4; i++) idSetPower(&d, i & 1);
			CHECK(d.on && c.shows(), "lost write %u\n%s", n, c.log.c_str());
		}
	}
}

int main()
{
	good();
	unarmed();
	faults();
	sweeps();
	puts("idisp_gen9: ok (simulated chip)");
}
