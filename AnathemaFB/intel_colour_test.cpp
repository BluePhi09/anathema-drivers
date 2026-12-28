// host test of intel_colour.h on a fake pipe that keeps the manual's rules: what a white, grey and black pixel looks like on the screen
// while tables come and go, the output is set up anew, turned off, changes the pipe, or the chip answers nonsense
#include "intel_colour.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Chip {
	std::map<uint32_t, uint32_t> r;
	uint32_t pal[3][1024], ext[3][3];
	struct { uint32_t plane, cur, mode; } live[3];          // what the last blank took
	bool armed[3], armedCur[3];
	bool runs = true, gone = false, deaf = false;           // deaf: the table keeps nothing
	int pipe, dieAfter = -1, ops = 0, blanks = 0;
	explicit Chip(int p, uint32_t ctl = 0x98000000) : pipe(p)
	{
		memset(pal, 0xa5, sizeof pal); memset(ext, 0, sizeof ext); memset(live, 0, sizeof live); memset(armed, 0, sizeof armed); memset(armedCur, 0, sizeof armedCur);
		r[0x70180 + p * 0x1000] = ctl; r[0x7019C + p * 0x1000] = 0x1234000; r[0x70080 + p * 0x1000] = 0x27; armed[p] = armedCur[p] = true; blank();
	}
	void blank()
	{
		blanks++;
		for (int p = 0; p < 3; p++) {
			live[p].mode = r[0x4A480 + p * 0x800];
			if (armed[p]) live[p].plane = r[0x70180 + p * 0x1000];
			if (armedCur[p]) live[p].cur = r[0x70080 + p * 0x1000];
			armed[p] = armedCur[p] = false;
		}
	}
	void setUp() { r[0x70180 + pipe * 0x1000] = 0x98000000; r[0x70080 + pipe * 0x1000] = 0; armed[pipe] = armedCur[pipe] = true; memset(pal[pipe], 0, sizeof pal[pipe]); r[0x4A480 + pipe * 0x800] = 0; blank(); }
	uint32_t rd(uint32_t a)
	{
		if (gone) return ~0u;
		for (int p = 0; p < 3; p++) if (a == 0x4A404u + p * 0x800) { const uint32_t i = r[a - 4]; CHECK(i < 1024); return deaf ? 0 : pal[p][i]; }
		return r[a];
	}
	void wr(uint32_t a, uint32_t v)
	{
		if (gone) return;
		const int p = a < 0x70000 ? (int)((a - 0x4A400) / 0x800) : (int)((a - 0x70000) / 0x1000);
		CHECK(p == pipe && !(a & 3));                       // never another pipe's
		const uint32_t w = a - (a < 0x70000 ? p * 0x800 : p * 0x1000);
		if (w == 0x4A400) CHECK(v < 1024);                  // no split, no index that counts by itself
		else if (w == 0x4A404) { CHECK(!(v >> 30) && live[p].mode == 1); pal[p][r[a - 4]] = v; return; }
		else if (w >= 0x4A420 && w < 0x4A42C) { CHECK(v <= 0x10000); ext[p][(w - 0x4A420) / 4] = v; return; }
		else if (w == 0x4A480) CHECK(v < 4);
		else if (w == 0x7019C) { CHECK(v == 0x1234000); armed[p] = true; }
		else if (w == 0x70084) armedCur[p] = true;
		else CHECK(w == 0x70180 || w == 0x70080);
		r[a] = v;
	}
	// a pixel of eight bits a colour, on the screen in ten
	uint32_t seen(uint32_t byte, bool cursor = false)
	{
		const uint32_t in = byte << 2 | byte >> 6, on = cursor ? live[pipe].cur & 1u << 26 : live[pipe].plane & 1u << 30;
		return !on ? in * 0x100401 : live[pipe].mode == 1 ? pal[pipe][in] : 0xdeadbeef;
	}
};
static bool run(void *c, ICOp *op, uint32_t n)
{
	Chip &k = *(Chip *)c;
	if (k.dieAfter >= 0 && k.ops++ >= k.dieAfter) k.runs = false;
	if (!k.runs) return false;
	for (; n--; op++) {
		if (op->what == ICOp::kWrite) { k.wr(op->reg, op->val); continue; }
		const uint32_t v = k.rd(op->reg);
		if (op->what == ICOp::kRead) { op->val = v; continue; }
		if (v == ~0u) return false;
		if (op->what == ICOp::kSetCursor && !(v & 0x3f)) continue;
		k.wr(op->reg, op->what == ICOp::kClear ? v & ~op->val : v | op->val);
	}
	return true;
}
static void wait_(void *c, uint32_t ms) { CHECK(ms >= 17); ((Chip *)c)->blank(); }

int main()
{
	std::vector<uint16_t> t(768);
	static AnaRamp inv, warm;
	for (int i = 0; i < 768; i++) t[i] = (uint16_t)(65535 - i % 256 * 257);
	CHECK(inv.set(3, 256, 16, t.data()));
	for (int i = 0; i < 768; i++) t[i] = (uint16_t)(i % 256 * 257 / (1 + i / 256));
	CHECK(warm.set(3, 256, 16, t.data()));
	const uint32_t W = 0x3fffffff;
	enum { T = IntelColour::kTaken, L = IntelColour::kLater, N = IntelColour::kNever };
	for (int p = 0; p < 3; p++) {
		Chip c(p); IntelColour ic; ic.init(); const ICIO io = {&c, run, wait_};
		CHECK(ic.load(io, p, nullptr, true) == T && c.blanks == 1);                  // nothing asked for: the chip isn't touched
		CHECK(c.seen(255) == W && c.seen(0) == 0);
		CHECK(ic.load(io, p, &inv, true) == T); c.blank();
		CHECK(c.seen(255) == 0 && c.seen(0) == W && c.seen(255, true) == 0 && ic.cursorBits() == 1u << 26);
		for (uint32_t i = 0; i < 256; i++) CHECK(abs((int)(c.seen(i) & 1023) - (int)(1023 - (i << 2 | i >> 6))) <= 1);
		CHECK(c.ext[p][0] == 0);
		CHECK(ic.load(io, p, &warm, true) == T); c.blank();
		CHECK(c.seen(255) == (1023u << 20 | 511u << 10 | 341u) && c.ext[p][0] == 0x10000 && c.ext[p][1] == 32767);     // red, green and blue at their places
		{ const uint32_t at[3] = {0, 512, 1023}; uint32_t v[3]; bool th; CHECK(ic.back(io, p, at, v, &th) && th && !v[0] && v[1] == IntelColour::entry(warm, 512) && v[2] == IntelColour::entry(warm, 1023) && !ic.back(io, 3, at, v, &th)); }
		int n = c.blanks; CHECK(ic.load(io, p, &warm, false) == T && c.blanks == n);
		c.setUp(); CHECK(c.seen(255) == W);                                          // a new mode: plain until the next look, then ours again
		CHECK(ic.load(io, p, &warm, false) == T); c.blank(); CHECK(c.seen(255) == (1023u << 20 | 511u << 10 | 341u));
		CHECK((c.r[0x70080 + p * 0x1000] & 1u << 26) == 0);                          // no cursor there: none is switched on
		c.pal[p][682] ^= 4; CHECK(ic.load(io, p, &warm, false) == T && c.pal[p][682] == IntelColour::entry(warm, 682));       // somebody else wrote
		c.runs = false; CHECK(ic.load(io, p, &inv, true) == L); c.runs = true; CHECK(ic.load(io, p, &inv, true) == T); c.blank(); CHECK(c.seen(0) == W);
		CHECK(ic.load(io, p, nullptr, true) == T); c.blank(); CHECK(c.seen(255) == W && c.seen(0) == 0 && c.live[p].mode == 0 && !ic.cursorBits());
		CHECK(c.r[0x70180 + p * 0x1000] == 0x98000000);
		c.runs = false; CHECK(ic.load(io, p, nullptr, true) == T);
	}
	{   // the firmware's picture went through a table of its own: the plain picture is one that changes nothing
		Chip c(0, 0xD8000000); IntelColour ic; ic.init(); const ICIO io = {&c, run, wait_};
		CHECK(ic.load(io, 0, &inv, true) == T); c.blank(); CHECK(c.seen(255) == 0);
		CHECK(ic.load(io, 0, nullptr, true) == T); c.blank(); CHECK(c.seen(255) == W && c.seen(0) == 0 && (c.seen(128) & 1023) == 514 && c.ext[0][2] == 0x10000);
	}
	{   // the monitor went to another pipe: that one gets it, the old one is left alone
		Chip c(0); IntelColour ic; ic.init(); const ICIO io = {&c, run, wait_};
		CHECK(ic.load(io, 0, &inv, true) == T); Chip d(1); const ICIO jo = {&d, run, wait_};
		CHECK(ic.load(jo, 1, &inv, false) == T); d.blank(); CHECK(d.seen(255) == 0);
		CHECK(ic.load(jo, 2, nullptr, true) == T && ic.load(jo, -1, &inv, true) == L && ic.load(jo, 3, &inv, true) == L);
	}
	{   // a table that keeps nothing: said so, and the picture is plain; a card that is gone: later, for ever
		Chip c(0); IntelColour ic; ic.init(); const ICIO io = {&c, run, wait_}; c.deaf = true;
		CHECK(ic.load(io, 0, &inv, true) == N); c.blank(); CHECK(c.seen(255) == W && !ic.cursorBits());
		c.deaf = false; CHECK(ic.load(io, 0, &inv, true) == T); c.gone = true;
		CHECK(ic.load(io, 0, &inv, true) == L && ic.load(io, 0, &inv, false) == L && ic.load(io, 0, nullptr, true) == T);
		ic.init(); CHECK(ic.load(io, 0, &inv, true) == L && ic.pipe == -1);
	}
	{   // it was shown, then the chip keeps nothing any more: plain, not whatever is left in the table; a plane that lost its bit gets it back
		Chip c(0); IntelColour ic; ic.init(); const ICIO io = {&c, run, wait_};
		CHECK(ic.load(io, 0, &inv, true) == T); c.blank(); CHECK(c.seen(255) == 0);
		c.r[0x70180] &= ~(1u << 30); c.armed[0] = true; c.blank(); CHECK(c.seen(255) == W);
		CHECK(ic.load(io, 0, &inv, false) == T); c.blank(); CHECK(c.seen(255) == 0);
		c.deaf = true; CHECK(ic.load(io, 0, &inv, true) == N); c.blank(); CHECK(c.seen(255) == W && c.seen(255, true) == W && !ic.cursorBits());
	}
	for (int k = 0; k < 40; k++) {   // the output goes off after every step: never half a table for a black screen when it's back
		Chip c(0); IntelColour ic; ic.init(); const ICIO io = {&c, run, wait_}; c.dieAfter = k;
		const int a = ic.load(io, 0, &inv, true); CHECK(a == (k > 37 ? T : L));
		c.dieAfter = -1; c.runs = true; c.setUp(); CHECK(c.seen(255) == W);
		CHECK(ic.load(io, 0, &inv, false) == T); c.blank(); CHECK(c.seen(0) == W && c.seen(255) == 0);
	}
	puts("intel colour: ok");
}
