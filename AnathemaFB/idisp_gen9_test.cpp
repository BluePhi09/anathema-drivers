// SPDX-License-Identifier: MIT
// Host test of idisp_gen9.cpp against a SIMULATED chip: an output off and on again, and started from nothing. The rules of order come
// from Intel's Skylake PRM (volumes 2c, 12), the start values from it by hand (chip()) or from a real HD 530 (realChip(), afterReset()).
// ./test.sh, or c++ -std=gnu++17 -Wall -Wextra -Werror idisp_gen9_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp -o /tmp/t && /tmp/t
#include "idisp.h"
#include "idisp_gen9.h"
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#define CHECK(c, ...) do { if (!(c)) { printf("FAILED %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

static const uint32_t kOn = 1u << 31;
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
	uint32_t goneAt = 0, zeroAt = 0;       // from this access on: ones, zeros,
	uint32_t backAt = ~0u;                 // up to this one
	uint32_t oddRead = 0, oddKind = 0;     // the n-th read alone answers wrongly
	uint32_t lostAt = 0;                   // its register
	uint32_t lostWrite = 0;                // the n-th write alone does nothing
	bool neverStops = false, neverIdle = false, deaf = false, silent = false, frozen = false;
	int deafFor = 0;                       // that many trainings fail
	uint32_t writesGone = 0;
	// state behind the registers
	bool pipeRuns = true, planeShown = true, chickenPulse = false;
	double planeOffAt = 0, bufOnAt = 0, bufOffAt = -1;
	uint32_t surfLive = 0;
	// started from nothing: every register written is looked at, and clocks, wells and monitor answer by themselves
	bool cold = false, mailTold = false, cdDirty = false;
	uint32_t letter = 99, cdSteps = 0;
	std::map<uint32_t, uint32_t> hi;       // beyond the register file: mailbox, hot plug, DDC
	uint32_t others = 0;                   // power wells somebody else asks for
	uint32_t plugged = 0, ddc = 0, edidAt = 0;                 // sockets with a monitor, its DDC pins
	double mailAt = 0;
	int mailLater = 0, mails = 0;          // so many answers are "not yet"
	enum { kNone, kWell1, kWell2, kWellIO, kFuses, kDisplayPll, kPortPll, kBuffer, kMailBusy, kMailNo, kStucks } stuck = kNone;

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
	uint32_t pllWord() { return at(0x6C058) >> (6 * (at(0x6C05C) >> (3 * port + 1) & 3)) & 0x3f; }      // of the PLL the port uses
	// MHz from what stands in the port's PLL or the DisplayPort link, 0: no sense
	double pixelMHz()
	{
		uint32_t f = pllWord(), a = at(0x6C040), b = at(0x6C044);
		if (!(f & 1)) return 0;
		if (dp) {
			static const double rate[8] = {540, 270, 162, 0, 0, 0, 0, 0};
			return f & 1u << 5 || !at(0x60044) ? 0 : rate[f >> 1 & 7] * at(0x60040) / at(0x60044);
		}
		static const int P[8] = {1, 2, 3, 0, 7, 0, 0, 0}, K[4] = {5, 2, 3, 1};
		if (!(f & 1u << 5) || !(a & kOn) || !P[b >> 2 & 7]) return 0;
		int q = b & 1u << 7 ? (int)(b >> 8 & 0xff) : 1;
		double dco = 24.0 * (a & 0x1ff) + 24.0 * (a >> 9 & 0x7fff) / 32768, mid = (b & 3) == 0 ? 9600 : (b & 3) == 1 ? 9000 : 8400;
		return q < 1 || dco > mid * 1.0101 || dco < mid * 0.9399 ? 0 : dco / (P[b >> 2 & 7] * q * K[b >> 5 & 3]) / 5;
	}
	double frameUs() { double m = cold ? pixelMHz() : 0; return !cold ? 16667 : m ? ((at(0x60000) >> 16) + 1.0) * ((at(0x6000C) >> 16) + 1.0) / m : 1e12; }
	// interrupts: IIR (with a second event behind it) & IER of the pipe and the ports -> MASTER_INT_CTL -> one message when that rises
	uint32_t behind = 0, messages = 0;
	bool told = false;
	uint32_t pi(uint32_t reg) const { return 0x44400 + 0x10 * (uint32_t)p + reg; }
	uint32_t waits() { return (at(pi(8)) & at(pi(12)) ? 1u << (16 + p) : 0) | (hi[0xC4008] & hi[0xC400C] ? 1u << 23 : 0) | (at(0x44308) & at(0x4430C) ? 1 : 0); }
	void job() { at(0x44308) |= 1; line(); }                          // the render engine has finished one
	void line() { const bool now = at(0x44200) & kOn && waits(); if (now && !told) messages++; told = now; }
	void vblank()
	{
		if (at(pi(4)) & 1) return;
		if (at(pi(8)) & 1) behind |= 1;
		at(pi(8)) |= 1;
		line();
	}
	void dry() { if (!(at(pi(4)) & kOn)) at(pi(8)) |= kOn; line(); }
	void plug(int socket, bool in)
	{
		plugged = in ? plugged | 1u << socket : plugged & ~(1u << socket);
		if (!(hi[0xC4030] & 0x10u << (8 * (socket - 1)))) return;      // no detection there
		hi[0xC4030] |= 2u << (8 * (socket - 1));
		if (!(hi[0xC4004] & 1u << (20 + socket))) hi[0xC4008] |= 1u << (20 + socket);
		line();
	}
	bool irqWr(uint32_t a, uint32_t v, uint32_t was)
	{
		if (a == pi(8)) { at(a) = (was & ~v) | (behind & v); behind &= ~v; }
		else if (a == 0xC4008) hi[a] = was & ~v;
		else if (a == 0xC4030) hi[a] = (v & ~0x030303u) | (was & 0x030303 & ~v);
		else if (a == 0xC4004) hi[a] = v & 0x03E20000;               // the other bits aren't there: a real HD 530 read 03020000 after ff1fffff
		else if (a != 0x44200 && a != pi(4) && a != pi(12) && a != 0xC400C) return false;
		line();
		return true;
	}
	uint32_t coldRd(uint32_t a, uint32_t v)
	{
		if (a == 0x138124) return stuck == kMailBusy || us - mailAt < 20 ? v : v & ~kOn;
		if (a == 0xC4000) { v = 0; for (int i = 1; i < 4; i++) if (plugged & 1u << i && hi[0xC4030] & 0x10u << (8 * (i - 1))) v |= 1u << (20 + i); }
		if (a == 0xC5108) return hi[0xC5100] && hi[0xC5100] == ddc && (hi[0xC5104] >> 1 & 0x7f) == 0x50 ? 1u << 11 : 1u << 10;
		if (a == 0xC510C) { memcpy(&v, kEdid + edidAt % 128, 4); edidAt += 4; }
		return v;
	}
	// true: dealt with
	bool coldWr(uint32_t a, uint32_t v, uint32_t was)
	{
		const uint32_t wells = at(0x45404), lc = at(0x46010);
		const bool one = wells & 1u << 28, two = wells & 1u << 30, second = at(0x46014) & kOn;
		if (a >= 0xB0000) {
			if (a == 0x138124) {
				if (v != 0x80000007 || hi[0x13812C]) say("mailbox: %08x", v);
				mailAt = us;
				mailTold = hi[0x138128] == 3;
				if (cdDirty) letter = hi[0x138128], cdDirty = false;      // the first letter behind the new rate names its voltage
				mails++;
				hi[0x138128] = stuck != kMailNo && mailLater-- <= 0;
			} else if (a == 0xC5104) edidAt = 0;
			else if (a != 0x138128 && a != 0x13812C && a != 0xC4030 && a != 0xC5100) say("a register nobody may write: %05x = %08x", a, v);
			return true;
		}
		if (a >= 0x60000 && (!one || ((a & 0xF000) != 0 && a >= 0x60000 && a < 0x64000 && !two))) say("%05x written without its power well", a);
		switch (a) {
		case 0x46408: if (v != (was | 1u << 4)) say("reset handshake %08x -> %08x", was, v); return true;
		case 0x45404: {
			const uint32_t ask = (v & 0xAAAAAAAA) | others;
			if (was & 0xAAAAAAAA & ~v) say("a power well given back");
			if (v & kOn && !(was & 1u << 28)) say("well 2 before well 1");
			uint32_t is = ask >> 1;
			if (stuck == kWell1) is &= ~(1u << 28);
			if (stuck == kWell2) is &= ~(1u << 30);
			if (stuck == kWellIO) is &= ~(1u << 6);
			at(a) = (v & 0xAAAAAAAA) | is;
			if (stuck != kFuses) at(0x42000) |= (is >> 28 & 1) << 26 | (is >> 30 & 1) << 25;
			return true;
		}
		case 0x46000:
		{	// rate, rate with the override bit, the PLL, the bit alone, rate with it, rate (i915's skl_set_cdclk)
			static const uint32_t rates[4] = {3u << 26 | 0x544, 1u << 26 | 0x436, 0x382, 2u << 26 | 0x2A1};
			const uint32_t bare = v & ~(1u << 19);
			bool known = !bare && cdSteps == 2;
			for (uint32_t i = at(0x51000) >> 23 & 3; i < 4; i++) known = known || bare == rates[i];
			if (!known) say("display clock %08x", v);
			static const bool bit[5] = {false, true, true, true, false};
			if (!mailTold || cdSteps > 4 || bit[cdSteps] != (v >> 19 & 1) || !(lc & kOn) != (cdSteps < 2)) say("display clock out of order, step %u", cdSteps);
			cdSteps++;
			cdDirty = cdSteps == 5;
			return true;
		}
		case 0x46010:
			if (!(v & kOn)) say("the display clock turned off");
			if (!one || !(at(0x6C058) & 1) || cdSteps != 2) say("display clock's PLL on too early");
			at(a) = v | (stuck != kDisplayPll ? 1u << 30 : 0);
			if (stuck != kDisplayPll) at(0x6C060) |= 1;
			return true;
		case 0x46014: {
			if (pipeRuns) say("the port's PLL switched under the pipe");
			if (!(v & kOn) && !(at(0x6C05C) & 1u << (15 + port)) && at(0x64000 + D()) & kOn) say("the PLL off under the port");
			bool good = v & kOn && lc >> 30 == 3 && at(0x6C058) & 1u << 6 && stuck != kPortPll && (dp || at(0x6C040) & kOn);
			at(0x6C060) = (at(0x6C060) & ~0x100u) | (good ? 0x100u : 0);
			return true;
		}
		case 0x6C058:
			if ((v ^ was) & 0x3f && lc & kOn) say("DPLL_CTRL1: the display clock's PLL changed while it runs");
			if ((v ^ was) & 0xfc0 && second) say("DPLL_CTRL1: a running PLL changed");
			if ((v ^ was) & ~0xfffu) say("DPLL_CTRL1: another PLL's bits changed");
			return true;
		case 0x6C040: case 0x6C044: if (second) say("a running PLL's dividers changed"); return true;
		case 0x6C05C:
			if ((v ^ was) & ~(0xfff | 7u << 16)) say("DPLL_CTRL2 %08x -> %08x: bits nobody knows", was, v);
			for (int i = 1; i < 4; i++)
				if (v & 1u << (15 + i) && at(0x64000 + 0x100 * (uint32_t)i) & kOn) say("port %c's clock off under it", 'A' + i);
			if (v & 1u << (15 + port) && pipeRuns) say("the port's clock off under the pipe");
			return true;
		case 0x45008:
			if (v != (was | kOn) || lc >> 30 != 3) say("data buffer %08x -> %08x", was, v);
			if (stuck != kBuffer) at(a) |= 1u << 30;
			return true;
		case 0x41000: if (v != (was | kOn) || !two) say("VGA plane %08x -> %08x", was, v); return true;
		case 0x6C00C: if ((v ^ was) & 0xf00000ff || v & 0x1fu << 23 || (v ^ was) & 0x7fff00 & ~(7u << (8 + 3 * port))) say("I_boost %08x -> %08x", was, v); return true;
		}
		// the other outputs are only turned off
		if ((a >= 0x61000 && a < 0x64000) || (a >= 0x71000 && a < 0x73400) || (a >= 0x68960 && a < 0x69300) || a == 0x46144 || a == 0x46148) {
			if (v) say("another pipe's register %05x = %08x", a, v);
			return true;
		}
		if (a >= 0x64100 && a < 0x64400 && (a & 0xF00) != D()) {
			uint32_t o = a & 0xff;
			if (o == 0x10) at(a) = v & kOn ? (v & ~kOn) | 1u << 28 : v & ~(1u << 28);      // nobody there
			else if (!(o >= 0x14 && o < 0x28) && v & kOn) say("another port's register %05x = %08x", a, v);
			else if (!o) at(a) |= 1u << 7;
			return true;
		}
		return false;
	}
	void tick(double d)
	{
		us += d;
		if (pipeRuns && !clock()) say("the pipe runs without a clock: a real machine may hang");
		if (pipeRuns && !frozen && at(0x46140 + 4 * p) && at(0x60400 + T()) & kOn) frames += d / frameUs();
		if (pipeRuns && !(at(0x70008 + T()) & kOn) && !neverStops) pipeRuns = false;
	}
	void aux()
	{
		uint32_t c = 0x64010 + D();
		uint8_t b[20] = {}, out[20] = {};
		for (int i = 0; i < 20; i++) b[i] = (uint8_t)(at(c + 4 + (i & ~3)) >> (24 - 8 * (i & 3)));
		us += 300;
		if (silent || (cold && !(dp && plugged)) || !(at(0x45404) & 1u << (2 + 2 * port))) { at(c) = (at(c) & ~kOn) | 1u << 28; return; }
		uint32_t cmd = b[0] >> 4, addr = (b[0] & 15u) << 16 | b[1] << 8 | b[2], len = b[3] + 1u, n = 1;
		if (cmd == 8) for (uint32_t i = 0; i < len; i++) dpcd[addr + i] = b[4 + i];
		if (cmd == 4 && addr == 0x50) edidAt = b[4];
		if ((cmd == 5 || cmd == 1) && addr == 0x50) { for (uint32_t i = 0; i < len; i++) out[1 + i] = kEdid[edidAt++ % 128]; n = 1 + len; }
		if (cmd == 9) {
			// it sees the port only if clock, lanes and pattern are right; wants voltage step 1, then equalization in its own pattern
			uint32_t buf = at(0x64000 + D()), tp = at(0x64040 + D()), pat = tp >> 8 & 7;
			bool link = clock() && buf & kOn && tp & kOn && us - bufOnAt >= 518 && dpcd[0x100] == (!cold ? 10 : (pllWord() >> 1 & 7) == 0 ? 20 : (pllWord() >> 1 & 7) == 1 ? 10 : 6) && (dpcd[0x101] & 0x1f) == (buf >> 1 & 7) + 1 && dpcd[0x600] == 1;
			bool cr = link && !deaf && !deafFor && (buf >> 24 & 15) >= 4, eq = cr && (pat == 3 ? dpcd[0x204] : (dpcd[0x102] & 3) == (pat == 1 ? 2 : pat == 4 ? 3 : 9));      // 3: the picture, asked meanwhile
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
		if (goneAt && reads + writes >= goneAt && reads + writes < backAt) return ~0u;
		if (zeroAt && reads + writes >= zeroAt && reads + writes < backAt) return 0;
		uint32_t v = a >= 0xB0000 ? hi[a] : at(a);
		if (cold) v = coldRd(a, v);
		if (a == 0x44200) v = (v & kOn) | waits();
		if (a == 0x70008 + T()) v = (v & ~(1u << 30)) | (pipeRuns ? 1u << 30 : 0);
		if (a == 0x70040 + T()) v = (uint32_t)frames;
		if (a == 0x70048 + T()) v = (uint32_t)((uint32_t)frames * frameUs());
		if (a == 0x64000 + D()) v = (v & ~(1u << 7)) | (!neverIdle && !(v & kOn) && us - bufOffAt > 8 ? 1u << 7 : 0);
		if (a == 0x64044 + D()) v = (at(0x64040 + D()) >> 8 & 7) == 2 ? 1u << 25 : 0;
		if (oddRead == reads) return oddKind == 0 ? ~0u : oddKind == 1 ? 0 : oddKind == 2 ? v ^ kOn : v ^ 0x00010101;
		return v;
	}
	void wr(uint32_t a, uint32_t v)
	{
		writes++;
		us += 1;
		if (goneAt && reads + writes >= goneAt && reads + writes < backAt) { writesGone++; return; }
		if (zeroAt && reads + writes >= zeroAt && reads + writes < backAt) return;
		if (lostWrite == writes) { lostAt = a; return; }
		const bool far = a >= 0xB0000;
		uint32_t was = far ? hi[a] : at(a), t = T(), buf = at(0x64000 + D()), conf = at(0x70008 + t), func = at(0x60400 + t);
		bool planes = false;
		for (uint32_t i = 1; i < 4; i++) planes = planes || at(0x70080 + t + 0x100 * i) & kOn;
		(far ? hi[a] : at(a)) = v;
		if (irqWr(a, v, was) || (cold && coldWr(a, v, was))) return;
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
				if (dp && !silent && !cold && dpcd[0x600] != 2) say("the monitor wasn't told to sleep");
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

enum Kind : int { kHDMI = 0, kDVI = 1, kDP = 2 };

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

// what the firmware of an OptiPlex 3040 (HD 530, 8086:1912 rev 6) leaves on screen: DVI, 1440x900, pipe A, port C. Read 2026-12-27
static Chip realChip()
{
	Chip c;
	c.p = 0;
	c.port = 2;
	c.dp = false;
	static const uint32_t v[][2] = {
		{0x42000, 0x8e000000}, {0x46408, 0x30}, {0x46000, 0x0c000544}, {0x46010, 0xc0000000}, {0x46014, 0x80000000}, {0x46040, 0x00202418}, {0x46060, 0x00202418},
		{0x6C058, 0x845}, {0x6C05C, 0x00ad00c0}, {0x6C060, 0x1111}, {0x6C040, 0x8060018f}, {0x6C044, 0x3a8}, {0x6C00C, 0x4000},
		{0x45404, 0x50000041}, {0x45008, 0xc000000a}, {0x41000, 0x80002900}, {0x60400, 0xa1020000}, {0x70008, 0xc0000000},
		{0x60000, 0x076f059f}, {0x60004, 0x076f059f}, {0x60008, 0x068705ef}, {0x6000C, 0x03a50383}, {0x60010, 0x03a50383}, {0x60014, 0x038c0386},
		{0x6001C, 0x059f0383}, {0x45270, 0x90}, {0x46140, 0x60000000}, {0x64200, 0x80000000},
		{0x68180, 0x90800000}, {0x68174, 0x05a00384}, {0x70180, 0x84000000}, {0x70188, 0x5a}, {0x70190, 0x0383059f}, {0x7027C, 0x01bd0000}, {0x70240, 0x80004003},
	};
	for (auto &e : v) c.r[e[0]] = e[1];
	for (uint32_t i = 0; i < 10; i++) { c.r[0x64EC0 + 8 * i] = i < 9 ? 0x18 : 0x80003015; c.r[0x64EC4 + 8 * i] = i < 9 ? 0 : 0x87; }
	for (uint32_t i = 1; i < 8; i++) c.r[0x70240 + 4 * i] = 0x4007;
	for (uint32_t i = 0; i < 8; i++) c.r[0x70140 + 4 * i] = 0x4007;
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
				const uint32_t wrote = c.writes;
				CHECK(!d.dead || (!idSetPower(&d, false) && all == c.reads + c.writes && !idSetPower(&d, true) && d.dead && c.writes == wrote && c.reads + c.writes < all + 9), "ones: still touched");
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

static void real()
{
	Chip c = realChip();
	const Regs was = left(c);
	IDisp d = open(c);
	CHECK(d.link == kIDDVI && idGen9Arm(&d), "%s", c.log.c_str());
	for (int i = 0; i < 3; i++) {
		CHECK(idSetPower(&d, false) && c.dark(), "off\n%s", c.log.c_str());
		c.chickenPulse = false;
		CHECK(idSetPower(&d, true) && c.shows(), "on\n%s", c.log.c_str());
		same(was, c, "the real one");
		rules(c, "the real one");
	}
}

// ---- from nothing
enum Start { kReset, kNever, kHalf, kPicture };
static const char *const kStart[] = {"after a reset", "never set up", "half on", "with the firmware's picture"};

static Chip nothing(Start s, int port, bool dp)
{
	Chip c;
	if (s == kReset || s == kPicture || s == kHalf) c = realChip();
	if (s == kReset || s == kHalf) {           // what a function reset of the real chip left. "Half": all else as it was
		static const uint32_t gone[] = {0x46014, 0x46140, 0x70180, 0x70188, 0x70190, 0x7027C, 0x70240, 0x68180, 0x68174, 0x6001C, 0x45270, 0x60000, 0x60004,
			0x60008, 0x6000C, 0x60010, 0x60014, 0x70008};
		for (uint32_t a : gone) if (s == kReset || a == 0x70008) c.r[a] = 0;
		c.pipeRuns = c.planeShown = false;
		c.r[0x60400] = s == kReset ? 0x00030000 : 0xa1020000;
		if (s == kReset) { c.r[0x64200] = 0x80; c.r[0x45008] = 0xa; c.r[0x6C060] = 0x1011; }
	}
	if (s == kNever) { c.r[0x42000] = 0x88000000; c.r[0x46000] = 0; c.pipeRuns = c.planeShown = false; }
	else c.others = 0xA0000082;
	c.p = 0;
	c.port = port;
	c.dp = dp;
	c.cold = true;
	c.plugged = 1u << port;
	c.ddc = dp ? 0 : port == 1 ? 5 : port == 2 ? 4 : 6;
	c.dpcd[0] = 0x12; c.dpcd[1] = 10; c.dpcd[2] = 0xc4;
	return c;
}
static IDisp driver(Chip &c)
{
	IDisp d = {};
	d.io = IDIO{&c, ioRd, ioWr, ioDelay, ioLog};
	d.gen = kIDGen9;
	return d;
}
static bool mode(IDisp *d, const FBMode &m)
{
	IDState s;
	return idModeOK(d, m) && idCompute(d, m, IDSurface{0x8000000, (m.srcW * 4u + 63) & ~63u}, &s) && idSetMode(d, &s);
}
static uint32_t milli(const FBMode &m) { return (uint32_t)(m.pclkKHz * 1000000ull / ((m.hActive + m.hBlank) * (uint32_t)(m.vActive + m.vBlank))); }

static void cold()
{
	FBMode list[16];
	const uint32_t n = idEdidModes(kEdid, 128, list, 16);
	CHECK(n > 3 && list[0].hActive == 1440, "%u modes", n);
	IDGen9Pll pll;
	CHECK(idGen9Wrpll(106500, &pll) && pll.cfgcr1 == 0x8060018f && pll.cfgcr2 == 0x3a8, "the firmware's own dividers: %08x %08x", pll.cfgcr1, pll.cfgcr2);
	for (int st = kReset; st <= kPicture; st++)
		for (int port = 1; port < 4; port++)
			for (Kind k : {kHDMI, kDVI, kDP}) {
				if (st == kPicture && port != 2) continue;     // the picture was on that port
				Chip c = nothing((Start)st, port, k == kDP);
				IDisp d = driver(c);
				double t = c.us;
				CHECK(idColdStart(&d) && c.dark(), "%s, port %d: %s", kStart[st], port, c.log.c_str());
				rules(c, "cold start");
				CHECK(d.ddi == port && d.link == (k == kDP ? kIDDP : kIDDVI) && d.sink.edidLen == 128 && idCanSetModes(&d) && !d.on, "monitor\n%s", c.log.c_str());
				CHECK(d.cdclkKHz == 675000 && (st != kNever || c.letter == 3), "%u kHz, voltage %u", d.cdclkKHz, c.letter);
				CHECK(idConnected(&d) && idPlugged(&d) == 1u << port, "plugged");
				d.sink.hdmi = k == kHDMI;
				for (uint32_t i = 0; i < n; i++) {
					c.chickenPulse = false;
					CHECK(mode(&d, list[i]) && d.on && c.shows(), "%s, %d%d, %ux%u: %s", kStart[st], port, k, list[i].hActive, list[i].vActive, c.log.c_str());
					uint32_t mHz = 0, want = milli(list[i]);
					CHECK(idRunning(&d, &mHz) && mHz + 60 > want && mHz < want + 60, "%u mHz for %u", mHz, want);
					CHECK(c.at(0x70188) == list[i].srcW * 4u / 64 && c.at(0x70190) == ((list[i].srcH - 1u) << 16 | (list[i].srcW - 1u)), "plane");
					CHECK(c.surfLive == 0x8000000 && c.at(0x64E00 + 0x60 * port + (k == kDP ? 0 : 72)), "surface, voltage");
					if (!i) CHECK(c.us - t < 700000, "%.0f us", c.us - t);
					rules(c, "a mode");
				}
				if (k == kDVI && port == 2 && st == kReset) {      // the firmware's registers, but for its scaler, buffer share and unlit bits
					CHECK(mode(&d, list[0]), "again");
					Chip f = realChip();
					for (uint32_t a : {0x60000, 0x60004, 0x60008, 0x6000C, 0x60010, 0x60014, 0x6001C, 0x45270, 0x46140, 0x64200, 0x6C040, 0x6C044, 0x6C05C, 0x6C00C, 0x70188, 0x70190, 0x64F08, 0x64F0C})
						CHECK(c.at(a) == f.at(a), "%05x is %08x, the firmware's %08x", a, c.at(a), f.at(a));
					CHECK(c.at(0x60400) == (f.at(0x60400) | 0) && (c.at(0x6C058) & 0xfff) == (f.at(0x6C058) & 0xfff), "%08x %08x", c.at(0x60400), c.at(0x6C058));
				}
				for (int i = 0; i < 3; i++) {
					Regs was = left(c);
					CHECK(idSetPower(&d, false) && !d.on && c.dark(), "off\n%s", c.log.c_str());
					uint32_t w = c.writes;
					CHECK(idSetPower(&d, false) && w == c.writes, "off twice");
					c.chickenPulse = false;
					CHECK(idSetPower(&d, true) && d.on && c.shows(), "on\n%s", c.log.c_str());
					same(was, c, "off and on");
				}
				CHECK(!idRestoreFirmware(&d) && c.dark(), "end");
				rules(c, "to the end");
			}
	{	// a mode that the monitor has to be scaled for
		Chip c = nothing(kReset, 2, false);
		IDisp d = driver(c);
		CHECK(idColdStart(&d), "start");
		FBMode m = list[0];
		m.srcW = 1024; m.srcH = 640; m.scaled = 1;
		CHECK(mode(&d, m) && c.shows() && c.at(0x68180) == kOn && c.at(0x68174) == (1440 << 16 | 900) && c.at(0x6001C) == (1023 << 16 | 639), "scaled\n%s", c.log.c_str());
		CHECK(mode(&d, list[0]) && !c.at(0x68180), "and not any more");
		rules(c, "scaled");
	}
	{	// nobody there; then a monitor comes, in the last socket; then it moves
		Chip c = nothing(kReset, 3, false);
		c.plugged = c.ddc = 0;
		IDisp d = driver(c);
		CHECK(idColdStart(&d) && !d.sink.edidLen && !d.on && idCanSetModes(&d), "nobody\n%s", c.log.c_str());
		CHECK(!idPlugged(&d), "sockets");
		c.plugged = 1u << 3; c.ddc = 6;
		IDisp f = d;
		CHECK(idFindMonitor(&f, idPlugged(&d)) && f.ddi == 3 && f.sink.edidLen == 128, "found");
		idTake(&d, &f);
		CHECK(mode(&d, list[0]) && c.shows(), "late monitor\n%s", c.log.c_str());
		CHECK(idSetPower(&d, false) && c.dark(), "off");
		c.port = 1; c.plugged = 1u << 1; c.ddc = 5;
		CHECK(!idConnected(&d), "it has gone");
		f = d;
		CHECK(idFindMonitor(&f, idPlugged(&d)) && f.ddi == 1, "found again");
		idTake(&d, &f);
		CHECK(mode(&d, list[0]) && c.shows() && c.at(0x6C05C) & 1u << 18, "moved\n%s", c.log.c_str());
		rules(c, "monitors");
	}
	{	// pins numbered the other way: taken if there is only one monitor
		Chip c = nothing(kReset, 3, false);
		c.ddc = 2;
		IDisp d = driver(c);
		CHECK(idColdStart(&d) && d.ddi == 3 && d.sink.edidLen == 128 && !d.sink.otherPin, "other pins");
		c = nothing(kReset, 3, false);
		c.ddc = 2; c.plugged |= 1u << 1;
		d = driver(c);
		CHECK(idColdStart(&d) && !d.sink.edidLen, "whose is it?");
	}
	for (int s = 1; s < Chip::kStucks; s++) {      // what doesn't answer
		Chip c = nothing(kNever, 2, false);
		c.stuck = (decltype(c.stuck))s;
		IDisp d = driver(c);
		double t = c.us;
		bool ok = idColdStart(&d);
		CHECK(ok == (s == Chip::kPortPll), "stuck %d", s);
		CHECK(!ok || !mode(&d, list[0]), "stuck %d: a mode", s);
		CHECK(c.lines >= 1 && c.lines < 8 && !d.on && !c.pipeRuns && c.us - t < 900000, "stuck %d: %d lines, %.0f us\n%s", s, c.lines, c.us - t, c.log.c_str());
		CHECK(c.bad.empty(), "stuck %d: %s", s, c.bad[0].c_str());
	}
	{	// a pipe that runs and doesn't stop: hands off
		Chip c = nothing(kPicture, 2, false);
		c.neverStops = true;
		IDisp d = driver(c);
		CHECK(!idColdStart(&d) && c.at(0x46014) & kOn && c.at(0x64200) & kOn, "stuck pipe");
		rules(c, "stuck pipe");
	}
	for (uint32_t a : {0x64000u, 0x64400u, 0x6F400u, 0x7F008u}) {
		Chip c = nothing(kPicture, 2, false);
		c.at(a) = kOn;
		IDisp d = driver(c);
		uint32_t was = c.at(0x70180);
		CHECK(!idColdStart(&d) && c.at(0x70180) == was && c.pipeRuns, "panel %05x", a);
	}
}

// What somebody else left behind on every pipe is gone after a cold start, and a mode sets all that a mode needs
static void leftovers()
{
	FBMode list[16];
	CHECK(idEdidModes(kEdid, 128, list, 16) > 3, "modes");
	static const uint32_t pipe[] = {0x70080, 0x70084, 0x60200, 0x60400, 0x70180, 0x70280, 0x7019C}, one[] = {0x43208, 0x650C0, 0x46014};
	for (Kind k : {kHDMI, kDP}) {
		Chip c = nothing(kReset, 2, k == kDP);
		for (uint32_t a : pipe) for (uint32_t p = 0; p < 3; p++) c.at(a + 0x1000 * p) = 0x1234;
		for (uint32_t a : one) c.at(a) = a == 0x46014 ? kOn : 0x1234;
		for (uint32_t p = 0; p < 3; p++) for (uint32_t i = 0; i < (p < 2 ? 2u : 1u); i++) for (uint32_t a : {0x68180u, 0x68170u, 0x68174u}) c.at(a + 0x100 * i + 0x800 * p) = 0x1234;
		c.at(0x45404) |= 1u << 3 | 1u << 2;            // the well of ports A and E, asked for by the firmware in our place
		c.at(0x46408) = 0;
		c.at(0x420C4) = 1u << 19;                      // port C's training override
		for (uint32_t i = 0; i < 20; i++) c.at(0x64E00 + 0xC0 + 4 * i) = 0;
		IDisp d = driver(c);
		memset(&d.g9, 0xA5, sizeof d.g9);
		CHECK(idColdStart(&d), "start\n%s", c.log.c_str());
		for (uint32_t a : pipe) for (uint32_t p = 0; p < 3; p++) CHECK(!c.at(a + 0x1000 * p), "%05x still %08x", a + 0x1000 * p, c.at(a + 0x1000 * p));
		for (uint32_t a : one) CHECK(!c.at(a), "%05x still %08x", a, c.at(a));
		for (uint32_t p = 0; p < 3; p++) for (uint32_t i = 0; i < (p < 2 ? 2u : 1u); i++) for (uint32_t a : {0x68180u, 0x68170u, 0x68174u})
			CHECK(!c.at(a + 0x100 * i + 0x800 * p), "scaler %05x", a + 0x100 * i + 0x800 * p);
		CHECK(c.at(0x46408) & 1u << 4, "reset handshake");
		CHECK(c.at(0x45404) & 1u << 3, "the firmware's well given back");
		d.sink.hdmi = k == kHDMI;
		CHECK(mode(&d, list[0]) && c.shows(), "mode\n%s", c.log.c_str());
		CHECK(k == kDP || !(c.at(0x420C4) & 1u << 19), "training override");
		CHECK(c.at(0x70240) == (kOn | 2u << 14 | 160) && c.at(0x7027C) == 859u << 16, "buffer share %08x %08x", c.at(0x70240), c.at(0x7027C));
		CHECK(c.at(0x6C00C) >> 14 & 7, "I_boost of port C: %08x", c.at(0x6C00C));
		if (k == kHDMI) CHECK(c.at(0x60200) == (kOn | 1u << 12) || c.at(0x60200), "infoframe off");
		if (k == kHDMI) CHECK((c.at(0x60220) & 0xffffff) == 0x0d0282 && c.at(0x60224), "infoframe %08x %08x", c.at(0x60220), c.at(0x60224));
		if (k == kDP) {
			static const uint32_t dp[9][2] = {{0x2016, 0xA0}, {0x5012, 0x9B}, {0x7011, 0x88}, {0x80009010, 0xC0}, {0x2016, 0x9B}, {0x5012, 0x88}, {0x80007011, 0xC0}, {0x2016, 0xDF}, {0x80005012, 0xC0}};
			for (uint32_t i = 0; i < 9; i++) CHECK(c.at(0x64EC0 + 8 * i) == dp[i][0] && c.at(0x64EC4 + 8 * i) == dp[i][1], "voltage step %u", i);
			CHECK(c.at(0x60410) & 1, "MSA %08x", c.at(0x60410));
			CHECK(c.at(0x64240) == (kOn | 1u << 18 | 3u << 8), "link %08x", c.at(0x64240));
			// the same socket gets an HDMI monitor: nothing of the link stays
			c.dp = false; c.ddc = 4;
			IDisp f = d;
			CHECK(idFindMonitor(&f, idPlugged(&d)) && f.link == kIDDVI, "another monitor");
			CHECK(idSetPower(&d, false), "off");
			idTake(&d, &f);
			CHECK(mode(&d, list[0]) && c.shows() && !(c.at(0x64240) & kOn), "from the link to HDMI %08x\n%s", c.at(0x64240), c.log.c_str());
		}
		rules(c, "leftovers");
		IDState s;
		CHECK(idCompute(&d, list[0], IDSurface{0x8040000, 5760}, &s) && !idCompute(&d, list[0], IDSurface{0x8001000, 5760}, &s), "a picture at 4 KB");
	}
	{	// the power controller says "not yet" a few times
		Chip c = nothing(kNever, 2, false);
		c.mailLater = 5;
		IDisp d = driver(c);
		CHECK(idColdStart(&d) && c.mails == 7 && d.cdclkKHz == 675000, "%d letters\n%s", c.mails, c.log.c_str());
		rules(c, "letters");
	}
	for (uint32_t fuse = 0; fuse < 4; fuse++) for (uint32_t seen = 0; seen < 5; seen++) {
		// a clock that is off: the rate it had before the sleep, never more than the fuse allows; and the voltage for it
		static const uint32_t kHz[5] = {675000, 540000, 450000, 337500, 0};
		Chip c = nothing(kNever, 2, false);
		c.at(0x51000) = fuse << 23;
		IDisp d = driver(c);
		d.cdclkSeen = kHz[seen];
		const uint32_t want = seen >= fuse && seen < 4 ? seen : fuse;
		CHECK(idColdStart(&d) && d.cdclkKHz == kHz[want] && c.letter == 3 - want && c.at(0x46000) >> 19 == (c.at(0x46000) >> 20 << 1), "fuse %u, before %u: %u kHz, voltage %u", fuse, seen, d.cdclkKHz, c.letter);
		rules(c, "display clock");
	}
	{	// a display clock that runs at a rate no Skylake has
		Chip c = nothing(kReset, 2, false);
		c.at(0x46000) = 3;
		IDisp d = driver(c);
		CHECK(!idColdStart(&d) && c.lines == 1, "rate\n%s", c.log.c_str());
	}
	{	// no power for the chip itself
		Chip c = nothing(kNever, 2, false);
		c.at(0x42000) = 0;
		IDisp d = driver(c);
		uint32_t w = c.writes;
		CHECK(!idColdStart(&d) && c.writes <= w + 1, "group 0: %u writes", c.writes - w);
	}
}

// One fault at each single access of a cold start and its first mode
// The chip silent for so many accesses (ones, as one asleep, or zeros; writes lost), then as before: whatever it interrupted, the
// next time someone wants a picture there is one, and no clock goes from a port that is seen to be on
static void windows()
{
	for (Kind k : {kHDMI, kDP})
		for (int zero = 0; zero < 2; zero++)
			for (uint32_t len : {2, 5, 30, 1000}) {
				int gaveUp = 0;
				for (uint32_t n = 1; n <= 360; n += kStep) {
					Chip c = chip(0, 1, k);
					IDisp d = open(c);
					idGen9Arm(&d);
					const uint32_t from = c.reads + c.writes + n;
					(zero ? c.zeroAt : c.goneAt) = from;
					c.backAt = from + len;
					for (int i = 0; i < 4; i++) idSetPower(&d, i & 1);
					while (c.reads + c.writes < c.backAt) c.rd(0x70008);
					gaveUp += d.dead;
					CHECK(idSetPower(&d, true) && d.on && !d.dead && c.shows(), "%s from %u, %u long: no picture\n%s", zero ? "zeros" : "ones", n, len, c.log.c_str());
					CHECK(idSetPower(&d, false) && c.dark() && idSetPower(&d, true) && c.shows(), "%s from %u, %u long: next time\n%s", zero ? "zeros" : "ones", n, len, c.log.c_str());
				}
				CHECK(zero ? !gaveUp : len < 1000 || gaveUp, "%d given up", gaveUp);
			}
}

static void coldSweeps()
{
	FBMode list[16];
	idEdidModes(kEdid, 128, list, 16);
	for (int st : {(int)kReset, (int)kNever, (int)kPicture})
		for (Kind k : {kDVI, kDP}) {
			if (st == kPicture && k == kDP) continue;
			Chip c0 = nothing((Start)st, 2, k == kDP);
			IDisp d0 = driver(c0);
			CHECK(idColdStart(&d0) && mode(&d0, list[0]), "plain");
			const uint32_t R = c0.reads, W = c0.writes;
			int refused = 0;
			for (int zero = 0; zero < 2; zero++)
				for (uint32_t n = 1; n <= R + W; n += kStep) {
					Chip c = nothing((Start)st, 2, k == kDP);
					(zero ? c.zeroAt : c.goneAt) = n;
					IDisp d = driver(c);
					double t = c.us;
					bool ok = idColdStart(&d) && mode(&d, list[0]);
					if (ok) idSetPower(&d, false);
					CHECK(c.us - t < 6000000 && c.lines < 40, "%s from %u: %.0f us, %d lines\n%s", zero ? "zeros" : "ones", n, c.us - t, c.lines, c.log.c_str());
					CHECK(!ok || n > R + W - 20, "%s from %u of %u: said to be on\n%s", zero ? "zeros" : "ones", n, R + W, c.log.c_str());
				}
			for (uint32_t kind = 0; kind < 4; kind++)
				for (uint32_t n = 1; n <= R; n += kStep) {
					Chip c = nothing((Start)st, 2, k == kDP);
					c.oddRead = n;
					c.oddKind = kind;
					IDisp d = driver(c);
					bool ok = idColdStart(&d) && d.sink.edidLen && mode(&d, list[0]);
					CHECK(!ok || c.shows(), "odd %u at %u\n%s", kind, n, c.log.c_str());
					refused += !ok;
					rules(c, "odd cold start");
					if (ok) continue;
					d = driver(c);
					CHECK(idColdStart(&d) && mode(&d, list[0]) && c.shows(), "odd %u at %u: not at the second try\n%s", kind, n, c.log.c_str());
				}
			for (uint32_t n = 1; n <= W; n++) {
				Chip c = nothing((Start)st, 2, k == kDP);
				c.lostWrite = n;
				IDisp d = driver(c);
				double t = c.us;
				if (idColdStart(&d) && d.sink.edidLen) mode(&d, list[0]);
				CHECK(c.us - t < 6000000, "lost write %u", n);
				d = driver(c);
				CHECK(idColdStart(&d) && mode(&d, list[0]) && c.shows(), "lost write %u: not at the second try\n%s", n, c.log.c_str());
			}
			printf("  cold start %s, %s: %u reads, %u writes; %d of the wrong answers cost a second try\n", kStart[st], k == kDP ? "DisplayPort" : "DVI", R, W, refused);
		}
}

// ---- the firmware's picture gives way to modes of our own, and comes back if nothing comes of them
static Chip shown(int port, Kind k)                      // k < 0: the real one, on port C
{
	Chip c = k < 0 ? realChip() : chip(0, port, k);
	c.r[0x42000] = 0x8e000000;                       // the fuses: the ones made up have none
	c.port = port;
	c.cold = true;
	c.others = 0xA0000082;
	c.plugged = 1u << port;
	c.ddc = c.dp ? 0 : port == 1 ? 5 : port == 2 ? 4 : 6;
	c.dpcd[0] = 0x12; c.dpcd[1] = 10; c.dpcd[2] = 0xc4;
	return c;
}
static std::vector<uint32_t> output(Chip &c)             // all that makes the picture
{
	std::vector<uint32_t> o;
	for (uint32_t a : {0x60000, 0x60004, 0x60008, 0x6000C, 0x60010, 0x60014, 0x6001C, 0x60400, 0x60200, 0x60030, 0x60034, 0x60040, 0x60044, 0x68180, 0x68174, 0x70180, 0x70188,
	                   0x70190, 0x7019C, 0x7027C, 0x70240, 0x45270, 0x46140, 0x650C0}) o.push_back(c.at(a));
	o.push_back(c.at(0x64000 + c.D()) & ~(15u << 24));
	o.push_back(c.pllWord());
	if (c.pllWord() & 1u << 5 && !c.dp) { o.push_back(c.at(0x6C040)); o.push_back(c.at(0x6C044)); }
	o.push_back((uint32_t)(c.pixelMHz() * 1000));
	return o;
}
enum End { kLooked, kAllOff, kMode, kModeOff, kNoLock, kNeverStops, kStopsLate, kEnds };
static const char *const kEnd[] = {"nothing done", "all off", "a mode of our own", "that mode, off", "no PLL lock", "a pipe that never stops", "one that stops late"};
static void upTo(Chip &c, IDisp *d, End e)               // our start, as far as it came
{
	FBMode list[16];
	idEdidModes(kEdid, 128, list, 16);
	if (e == kLooked) return;
	c.neverStops = e == kNeverStops || e == kStopsLate;
	const bool ok = idColdStart(d);
	CHECK(ok == !c.neverStops, "%s: cold start %d\n%s", kEnd[e], ok, c.log.c_str());
	if (e == kStopsLate) { c.neverStops = false; c.tick(1000); }
	if (!ok || e == kAllOff) return;
	if (e == kNoLock) c.stuck = Chip::kPortPll;
	CHECK(mode(d, list[2]) == (e != kNoLock), "%s: mode\n%s", kEnd[e], c.log.c_str());
	c.stuck = Chip::kNone;
	if (e == kModeOff) idSetPower(d, false);
}
static void givesWay()
{
	for (int k = -1; k <= kDP; k++)
		for (int port = 1; port < 4; port++) {
			if (k < 0 && port != 2) continue;
			for (int e = 0; e < kEnds; e++) {
				Chip c = shown(port, (Kind)k);
				const auto was = output(c);
				IDisp d = open(c), keep;
				const Regs regs = left(c);
				const bool may = idFwKeep(&d, &keep);
				CHECK(may && d.sink.edidLen && d.cdclkKHz && !d.cold && c.shows(), "%d on port %c: keep\n%s", k, 'A' + port, c.log.c_str());
				same(regs, c, "looked at");
				upTo(c, &d, (End)e);
				const double t = c.us;
				CHECK(idFwBack(&d, &keep) && d.on && !d.cold && c.shows(), "%d on port %c, %s: not back\n%s", k, 'A' + port, kEnd[e], c.log.c_str());
				CHECK(c.us - t < 500000, "%s: %.0f us", kEnd[e], c.us - t);
				CHECK(output(c) == was, "%d on port %c, %s: another picture\n%s", k, 'A' + port, kEnd[e], c.log.c_str());
				rules(c, kEnd[e]);
				// and it is the output today's driver keeps: it sleeps and wakes
				c.neverStops = false;
				c.tick(1000);
				CHECK(idGen9Arm(&d) && idSetPower(&d, false) && c.dark() && idSetPower(&d, true) && c.shows() && output(c) == was, "%s: off and on\n%s", kEnd[e], c.log.c_str());
				rules(c, "off and on");
			}
		}
	// refused, and nothing has changed
	struct { const char *what; uint32_t reg, value; } no[] = {{"a laptop panel", 0x64000, kOn}, {"port E", 0x64400, kOn}, {"a panel's pipe", 0x7F008, kOn}, {"an odd display clock", 0x46000, 0x7ff}};
	for (int i = 0; i < 7; i++) {
		Chip c = shown(2, (Kind)-1);
		if (i < 4) c.r[no[i].reg] = no[i].value;
		if (i == 4) c.ddc = 0;                                 // it doesn't say what it is
		IDisp d = open(c), keep;
		if (i == 5) d.cold = true;
		if (i == 6) c.goneAt = c.reads + c.writes + 1;
		const Regs regs = left(c);
		const IDisp before = d;
		CHECK(!idFwKeep(&d, &keep) && !memcmp(&d.sink, &before.sink, sizeof d.sink) && d.on == before.on && d.cdclkKHz == before.cdclkKHz, "refusal %d\n%s", i, c.log.c_str());
		if (i != 6) same(regs, c, "refused");
	}
	// one fault at every single access, of the look and of the way back
	for (int k : {-1, (int)kDP})
		for (int e : {(int)kLooked, (int)kMode, (int)kStopsLate}) {
			uint32_t R = 0, W = 0, dark = 0, n = 0;
			for (int pass = 0; pass < 7; pass++)                   // plain, four odd answers, a lost write, gone
				for (uint32_t at = 1; at <= (!pass ? 1 : pass == 5 ? W : pass == 6 ? R + W : R); at += pass && pass < 5 ? kStep : 1) {
					Chip c = shown(2, (Kind)k);
					const auto was = output(c);
					IDisp d = open(c), keep;
					CHECK(idFwKeep(&d, &keep), "keep");
					upTo(c, &d, (End)e);
					const uint32_t r = c.reads, w = c.writes;
					const double t = c.us;
					if (pass && pass < 5) c.oddRead = r + at, c.oddKind = (uint32_t)pass - 1;
					if (pass == 5) c.lostWrite = w + at;
					if (pass == 6) c.goneAt = r + w + at;
					const bool ok = idFwBack(&d, &keep);
					CHECK(ok == d.on && c.us - t < 3000000, "%s, fault %d at %u: %d, %.0f us\n%s", kEnd[e], pass, at, ok, c.us - t, c.log.c_str());
					if (!pass) { R = c.reads - r; W = c.writes - w; CHECK(ok, "plain"); }
					if (pass == 6) continue;
					if (pass == 5) {                               // as everywhere: right again with the next off and on
						idGen9Arm(&d);
						for (int i = 0; i < 4; i++) idSetPower(&d, i & 1);
						CHECK(d.on && c.shows() && output(c) == was, "%s, lost write %u (%05x): not even at the next try\n%s", kEnd[e], at, c.lostAt, c.log.c_str());
						n++; dark += !ok;
						continue;
					}
					CHECK(!ok || c.shows(), "%s, fault %d at %u: said to be back (write to %05x lost)\n%s", kEnd[e], pass, at, c.lostAt, c.log.c_str());
					if (ok) CHECK(output(c) == was, "%s, fault %d at %u: another picture\n%s", kEnd[e], pass, at, c.log.c_str());
					rules(c, "a fault on the way back");
					n++; dark += !ok;
				}
			printf("  way back, %s, from %s: %u reads, %u writes; dark after %u of %u single faults\n", k < 0 ? "DVI" : "DisplayPort", kEnd[e], R, W, dark, n - 1);
		}
	// one odd answer to the look
	for (int k : {-1, (int)kDP}) {
		uint32_t R = 0, refused = 0;
		for (int pass = 0; pass < 5; pass++)
			for (uint32_t at = 1; at <= (pass ? R : 1); at += pass ? kStep : 1) {
				Chip c = shown(2, (Kind)k);
				const auto was = output(c);
				IDisp d = open(c), keep;
				const uint32_t r = c.reads;
				if (pass) c.oddRead = r + at, c.oddKind = (uint32_t)pass - 1;
				const bool ok = idFwKeep(&d, &keep);
				if (!pass) { R = c.reads - r; CHECK(ok, "plain"); }
				CHECK(output(c) == was && c.shows(), "look, odd %d at %u", pass, at);
				rules(c, "odd look");
				if (!ok) { refused++; continue; }
				upTo(c, &d, kMode);
				CHECK(idFwBack(&d, &keep) && output(c) == was && c.shows(), "look, odd %d at %u: not back\n%s", pass, at, c.log.c_str());
			}
		printf("  look at the firmware's %s: %u reads; %u wrong answers leave the firmware's picture\n", k < 0 ? "DVI" : "DisplayPort", R, refused);
	}
}

// a system sleep: the chip comes back as the power-on left it, or reset by whoever hands it to a VM
static void systemSleep()
{
	FBMode list[16];
	CHECK(idEdidModes(kEdid, 128, list, 16) > 3, "modes");
	for (int st : {kNever, kReset})
		for (Kind k : {kDVI, kDP}) {
			Chip c = nothing(kReset, 2, k == kDP);
			IDisp d = driver(c);
			CHECK(idColdStart(&d) && mode(&d, list[0]) && c.shows(), "start\n%s", c.log.c_str());
			for (int round = 0; round < 3; round++) {
				idIrqEnable(&d, true, true);
				idIrqDisable(&d);
				CHECK(idSetPower(&d, false) && c.dark(), "off\n%s", c.log.c_str());
				c = nothing((Start)st, 2, k == kDP);
				CHECK(idResume(&d) && idSetPower(&d, true) && c.shows(), "%s, round %d: dark after the sleep\n%s", kStart[st], round, c.log.c_str());
				idIrqEnable(&d, true, true);
				c.vblank();
				c.plug(1, true);
				CHECK(idIrq(&d) == (kIDEvVblank | kIDEvHotplug), "interrupts after the sleep");
				rules(c, "a system sleep");
			}
			idIrqDisable(&d);
			idSetPower(&d, false);
			c = nothing(kNever, 2, k == kDP);
			c.stuck = Chip::kWell2;                              // it doesn't come back: an end, and no output switched
			CHECK(!idResume(&d) && !c.shows(), "a power well that stays off");
		}
}

static void interrupts()
{
	for (int p = 0; p < 3; p++) {                          // the firmware's picture: a vertical blank, no sockets
		Chip c = chip(p, 1 + p % 3, kDVI);
		IDisp d = open(c);
		CHECK(idGen9Arm(&d), "arm\n%s", c.log.c_str());
		idIrqDisable(&d);
		c.vblank();
		CHECK(!c.messages && idIrq(&d) == 0 && !idIrqCheck(&d), "before it is asked for");
		idIrqEnable(&d, true, true);
		CHECK(d.irqBits && !d.irqHpd && !c.hi[0xC400C] && !c.hi[0xC4030], "sockets nobody looks at");
		for (uint32_t i = 1; i < 20; i++) {
			c.vblank();
			CHECK(c.messages == i && idIrq(&d) == kIDEvVblank, "pipe %d: frame %u, %u messages", p, i, c.messages);
			CHECK(!idIrqCheck(&d), "nothing wrong");
		}
		c.messages = 0;
		c.vblank();
		c.vblank();                                          // the second waits behind the first: a new message, or it all stops
		CHECK(idIrq(&d) == kIDEvVblank && c.messages == 2 && idIrq(&d) == kIDEvVblank && !c.at(c.pi(8)), "two at once: %u messages", c.messages);
		CHECK(idSetPower(&d, false) && !d.on && idSetPower(&d, true) && d.on, "off and on\n%s", c.log.c_str());
		c.vblank();
		CHECK(idIrq(&d) == kIDEvVblank, "after the screen slept");
		// each register lost alone, and a message lost
		for (uint32_t a : {0x44200u, c.pi(4), c.pi(12)}) {
			const uint32_t good = c.at(a);
			c.at(a) = a == c.pi(4) ? ~0u : 0;
			CHECK(idIrqCheck(&d) && c.at(a) == good && !idIrqCheck(&d), "%05x: %08x", a, c.at(a));
		}
		c.vblank();
		c.messages = 0;
		CHECK(idIrqCheck(&d) && c.messages == 0, "an event that nobody served");
		c.vblank();
		CHECK(c.messages == 1 && idIrq(&d) == kIDEvVblank, "and on it goes");
		c.messages = 0;
		c.dry();
		CHECK(!c.messages && !d.dry, "an underrun makes no message of its own");
		c.vblank();
		CHECK(idIrq(&d) == kIDEvVblank && d.dry == 1 && !c.at(c.pi(8)), "underruns counted: %u", d.dry);
		c.vblank();
		CHECK(idIrq(&d) == kIDEvVblank && d.dry == 1 && !idIrqCheck(&d), "and only once: %u", d.dry);
		// looked at between a vblank and its handler: nothing had stopped, and the vblank isn't lost
		c.vblank();
		CHECK(idIrq(&d) == kIDEvVblank, "interrupts come");
		c.vblank();
		CHECK(!idIrqCheck(&d) && idIrq(&d) == kIDEvVblank, "a vblank on its way");
		c.vblank();
		CHECK(!idIrqCheck(&d) && idIrqCheck(&d) && !idIrqCheck(&d), "one whose message got lost: at the second look");
		// a cause that never clears
		uint32_t n = 0, ev = 0;
		while (n < 20000 && !(ev & kIDEvStorm)) { c.vblank(); ev = idIrq(&d, 5); n++; }
		CHECK(ev & kIDEvStorm && d.irqOff && !(c.at(0x44200) & kOn) && !c.at(c.pi(12)), "%u without an end", n);
		idIrqEnable(&d, true, true);
		CHECK(!(c.at(0x44200) & kOn), "off stays off");
	}
	// one register read wrong or one write lost, at each place: with the next look at the latest the frames are told again
	uint32_t healed = 0;
	for (int kind = -1; kind < 4; kind++)
		for (uint32_t n = 1;; n++) {
			Chip c = nothing(kReset, 2, false);
			IDisp d = driver(c);
			FBMode list[16];
			CHECK(idEdidModes(kEdid, 128, list, 16) > 3 && idColdStart(&d) && mode(&d, list[0]), "start");
			const uint32_t at0 = kind < 0 ? c.writes : c.reads;
			if (kind < 0) c.lostWrite = at0 + n;
			else { c.oddRead = at0 + n; c.oddKind = (uint32_t)kind; }
			idIrqEnable(&d, true, true);
			for (int i = 0; i < 3; i++) { c.vblank(); if (c.told) idIrq(&d); }
			c.plug(1, true);
			if (c.told) idIrq(&d);
			const bool over = (kind < 0 ? c.writes : c.reads) < at0 + n;
			for (int i = 0; i < 2; i++) { healed += idIrqCheck(&d); if (c.told) idIrq(&d); }
			c.vblank();
			CHECK(c.told && idIrq(&d) & kIDEvVblank && !c.told && !d.irqOff, "fault %d at %u: no frame is told any more", kind, n);
			c.plug(3, true);
			CHECK(c.told && idIrq(&d) & kIDEvHotplug && d.plugSeen & 8, "fault %d at %u: no monitor is told any more", kind, n);
			if (over) break;
		}
	CHECK(healed, "the look at the registers never had anything to do");
	{	// started from nothing: the sockets too
		Chip c = nothing(kReset, 2, false);
		IDisp d = driver(c);
		FBMode list[16];
		CHECK(idEdidModes(kEdid, 128, list, 16) > 3 && idColdStart(&d) && mode(&d, list[0]), "start\n%s", c.log.c_str());
		idIrqEnable(&d, true, true);
		c.plug(2, false);
		CHECK(c.messages == 1 && idIrq(&d) == kIDEvHotplug && d.plugSeen == 4 && !idPlugged(&d) && !c.hi[0xC4008], "pulled out: %u", c.messages);
		c.plug(2, true);
		c.vblank();
		CHECK(idIrq(&d) == (kIDEvHotplug | kIDEvVblank) && idPlugged(&d) == 4, "back, in the same moment as a frame");
		c.plug(1, true);
		CHECK(idIrq(&d) == kIDEvHotplug && d.plugSeen == 6, "another socket: %x", d.plugSeen);
		c.plug(1, false);
		idIrq(&d);
		CHECK(mode(&d, list[1]), "a mode\n%s", c.log.c_str());
		c.messages = 0;
		c.vblank();
		CHECK(c.messages == 1 && idIrq(&d) == kIDEvVblank, "after a mode set");
		CHECK(!idIrqCheck(&d) && c.hi[0xC4004] == 0x03020000, "nothing wrong with the sockets: %08x", c.hi[0xC4004]);
		c.hi[0xC400C] = 0;
		CHECK(idIrqCheck(&d) && c.hi[0xC400C] == 0xE00000, "the sockets' switch");
		for (uint32_t off : {0x03E20000u, 0x00200000u}) {
			c.hi[0xC4004] = 0x03020000 | off;
			CHECK(idIrqCheck(&d) && c.hi[0xC4004] == 0x03020000 && !idIrqCheck(&d), "the sockets' mask: %08x", c.hi[0xC4004]);
		}
		rules(c, "interrupts");
		// gone: ones everywhere are no events
		c.goneAt = c.reads + c.writes + 1;
		CHECK(idIrq(&d) == 0 && !idIrqCheck(&d), "events of a chip that is gone");
		c.goneAt = 0;
		idIrqCheck(&d);
		idIrqDisable(&d);
		c.messages = 0;
		c.vblank();
		c.plug(2, false);
		CHECK(!c.messages && !(c.at(0x44200) & kOn) && idIrq(&d) == 0, "off");
	}
}

// the 3D driver's share of the one interrupt
static Chip *gtChip;
static uint32_t gtCalls;
static bool gtServes, gtMasterOn;
static void gtDone(void *) { gtCalls++; gtMasterOn |= gtChip->at(0x44200) >> 31; if (gtServes) gtChip->at(0x44308) = 0; }
static void engineShare()
{
	Chip c = nothing(kReset, 2, false);
	IDisp d = driver(c);
	FBMode list[16];
	CHECK(idEdidModes(kEdid, 128, list, 16) > 3 && idColdStart(&d) && mode(&d, list[0]), "start");
	gtChip = &c; gtCalls = 0; gtServes = true; gtMasterOn = false;
	idIrqEnable(&d, true, true);
	c.at(0x4430C) = 1;
	idIrqGT(&d, gtDone, nullptr);
	c.messages = 0;
	c.job();
	CHECK(c.messages == 1 && idIrq(&d, 1) == 0 && gtCalls == 1 && !gtMasterOn && c.at(0x44200) == kOn, "a job: %u messages, %u calls", c.messages, gtCalls);
	c.vblank();
	CHECK(idIrq(&d, 1) == kIDEvVblank && gtCalls == 1, "a frame is none of the engine's");
	c.job(); c.vblank();
	CHECK(idIrq(&d, 1) == kIDEvVblank && gtCalls == 2 && !idIrqCheck(&d), "both at once");
	// the display's part off (a mode set, the screen or the PC asleep): jobs are told on, and the pipe's registers left alone
	for (int i = 0; i < 2; i++) {
		if (i) CHECK(idSetPower(&d, false), "screen off");
		else idIrqDisable(&d);
		gtCalls = 0; c.messages = 0;
		c.job();
		CHECK(c.messages == 1 && idIrq(&d, 1) == 0 && gtCalls == 1, "%d: %u messages, %u calls", i, c.messages, gtCalls);
		if (!i) { CHECK(!idIrqCheck(&d) && !idIrqCheck(&d), "nothing wrong with the display's part off"); idIrqEnable(&d, true, true); }
	}
	CHECK(idSetPower(&d, true) && mode(&d, list[1]), "on again");
	// the master bit lost, and a job's message lost
	c.at(0x44200) = 0;
	CHECK(idIrqCheck(&d) && c.at(0x44200) == kOn && !idIrqCheck(&d), "the master bit");
	c.at(0x44308) = 1; c.told = true;
	idIrqCheck(&d);
	c.messages = 0;
	CHECK(idIrqCheck(&d) && c.told && c.messages, "a job nobody was told of");
	idIrq(&d, 1);
	c.told = false;
	// many honest ones are no storm and never cost the display its frames
	for (uint32_t i = 0; i < 100000; i++) { c.job(); CHECK(idIrq(&d, 5000) == 0 && !d.irqOff, "job %u", i); }
	c.vblank();
	CHECK(idIrq(&d, 5000) == kIDEvVblank, "the frame after them");
	// one that doesn't clear: off, later on again, each time later; also if an engine reset switches it on in the pause
	gtServes = false;
	c.at(0x4430C) = 0x101;
	for (uint32_t t = 1, ms = 10000; t <= 128; t *= 2) {
		uint32_t n = 0;
		ms += 1000;
		c.job();
		while (n < 50000 && !(idIrq(&d, ms) & kIDEvGTStorm)) n++;
		CHECK(n == 20000 && !c.at(0x4430C) && c.at(0x44200) == kOn && !d.irqOff, "%u interrupts", n);
		c.vblank();
		CHECK(idIrq(&d, ms) == kIDEvVblank, "frames in the pause");
		uint32_t secs = 1;
		for (; secs < 100 && (idIrqCheck(&d), !c.at(0x4430C)); secs++) {}
		CHECK(secs == (t < 64 ? t : 64) && c.at(0x4430C) == 0x101, "%u s, not %u: %08x", secs, t, c.at(0x4430C));
	}
	uint32_t n = 0;
	while (n < 50000 && !(idIrq(&d, 900000) & kIDEvGTStorm)) n++;
	c.at(0x4430C) = 1;
	for (n = 0; n < 50000 && !(idIrq(&d, 901000) & kIDEvGTStorm); n++) {}
	CHECK(n == 20000 && !c.at(0x4430C), "switched on in the pause: %u", n);
	// the display's own storm leaves the engine its interrupts
	gtServes = true; c.at(0x44308) = 0; c.at(0x4430C) = 1;
	uint32_t ev = 0;
	for (n = 0; n < 20000 && !(ev & kIDEvStorm); n++) { c.vblank(); ev = idIrq(&d, 950000); }
	gtCalls = 0; c.messages = 0; c.told = false;
	c.job();
	CHECK(d.irqOff && c.messages == 1 && idIrq(&d, 960000) == 0 && gtCalls == 1, "after the display's storm: %u calls", gtCalls);
	c.goneAt = c.reads + c.writes + 1;
	CHECK(idIrq(&d, 960000) == 0 && gtCalls == 1 && !idIrqCheck(&d), "a chip that is gone has no jobs");
	c.goneAt = 0;
	idIrqGT(&d, nullptr, nullptr);
	c.told = false; c.messages = 0;
	c.job();
	CHECK(!c.messages && idIrq(&d, 960000) == 0 && gtCalls == 1 && !(c.at(0x44200) & kOn), "given back");
}

int main()
{
	engineShare();
	good();
	real();
	cold();
	leftovers();
	givesWay();
	coldSweeps();
	interrupts();
	systemSleep();
	unarmed();
	faults();
	sweeps();
	windows();
	puts("idisp_gen9: ok (simulated chip)");
}
