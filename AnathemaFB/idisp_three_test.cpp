// SPDX-License-Identifier: MIT
// Three outputs of one Gen9 chip, on the simulated chip of idisp_two_test.cpp: it reports any register, clock or part of the data
// buffer of a running output that another one's mode set, off or on touches.
#define THREE
#include "idisp_two_test.cpp"

struct Three : Pair {
	explicit Three(int dp = 0) : Pair(true, 3)           // dp: a bit for each output with DisplayPort
	{
		for (int i = 0; i < 3; i++) { const Edid e = serial((u32)i + 1); c.plug(i + 1, e.b, dp >> i & 1); }
		for (int i = 0; i < 3; i++) CHECK(find(i) && o[i].ddi == i + 1, "output %d: socket %d\n%s", i, o[i].ddi, c.log.c_str());
	}
	bool all() { return alive(0) && alive(1) && alive(2); }
	bool light() { return mode(0) && mode(1) && mode(2) && all(); }
	bool big(int n, u32 kHz)                             // a mode of 3840x2160 at this pixel clock
	{
		FBMode m = {};
		m.hActive = m.srcW = 3840; m.vActive = m.srcH = 2160;
		m.hBlank = 160; m.hSyncOff = 48; m.hSyncW = 32; m.vBlank = 62; m.vSyncOff = 3; m.vSyncW = 5;
		m.pclkKHz = kHz;
		IDState s;
		if (!idCompute(&o[n], m, IDSurface{(u32)(n + 1) << 26, 3840 * 4}, &s)) return false;
		c.guard = others(n);
		const bool r = idSetMode(&o[n], &s);
		c.guard = 0;
		return r;
	}
	size_t said(const char *what) { size_t n = 0; for (size_t at = 0; (at = c.log.find(what, at)) != std::string::npos; at++) n++; return n; }
};

static void allThree()
{
	for (int dp = 0; dp < 8; dp++) {
		Three p(dp);
		CHECK(p.light() && !p.c.sagv, "three\n%s", p.c.log.c_str());
		for (int s = 1; s < 4; s++) CHECK(p.c.pllOf(s) == s, "port %d: PLL %d", s, p.c.pllOf(s));
		for (int n = 0; n < 3; n++) {
			const int x = (n + 1) % 3, y = (n + 2) % 3, sx = p.c.stops[x], sy = p.c.stops[y];
			for (u32 i = 1; i < 4; i++) CHECK(p.mode(n, i) && p.alive(n), "output %d mode %u\n%s", n, i, p.c.log.c_str());
			CHECK(p.power(n, false) && !p.c.runs[n] && !p.c.sagv && p.alive(x) && p.alive(y), "output %d off, two go on", n);
			CHECK(p.power(n, true) && p.all(), "output %d on\n%s", n, p.c.log.c_str());
			CHECK(p.c.stops[x] == sx && p.c.stops[y] == sy, "another one stopped");
		}
		static const int order[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
		for (auto &off : order) for (auto &on : order) {
			for (int k = 0; k < 3; k++) CHECK(p.power(off[k], false) && p.c.sagv == (k > 0), "off, %d still on: the memory's clock", 2 - k);
			for (int k = 0; k < 3; k++) CHECK(p.power(on[k], true), "on\n%s", p.c.log.c_str());
			CHECK(p.all(), "all on again");
		}
		p.rules("three");
	}
}

// what the memory can't feed: the new one stays dark, the others don't notice, and it is said once
static void memory()
{
	Three p(7);
	CHECK(p.big(0, 533250) && p.big(1, 533250) && p.big(2, 533250) && p.all() && !p.said("memory is sure"), "three at 4K60\n%s", p.c.log.c_str());
	Three q(7);
	CHECK(q.big(0, 540000) && q.big(1, 540000), "two\n%s", q.c.log.c_str());
	const auto before = q.c.r;
	for (int i = 0; i < 3; i++) CHECK(!q.big(2, 540000) && !q.o[2].on, "a third one too many");
	CHECK(q.c.r == before && q.said("memory is sure") == 1 && q.alive(0) && q.alive(1), "refused\n%s", q.c.log.c_str());
	CHECK(q.big(2, 300000) && q.all(), "a smaller mode\n%s", q.c.log.c_str());
	CHECK(!q.big(2, 540000) && q.all() && q.said("memory is sure") == 2, "a mode too many: the one before stays");
	// one goes dark, the third takes its place, and it can't come back beside it
	CHECK(q.power(0, false) && q.big(2, 540000) && !q.power(0, true) && !q.o[0].on && q.alive(1) && q.alive(2), "no way back\n%s", q.c.log.c_str());
	CHECK(q.big(2, 300000) && q.power(0, true) && q.all(), "until there is room\n%s", q.c.log.c_str());
	q.rules("memory");
	// a display clock below the third one's pixel clock
	Three r(7);
	CHECK(r.mode(0) && r.mode(1), "two");
	r.o[0].cdclkKHz = 450000;
	CHECK(!r.big(2, 533250) && r.big(2, 450000) && r.all(), "the display clock's limit");
	r.rules("display clock");
}

static void failingThird()
{
	for (int n = 0; n < 3; n++) {
		Three p(1 << n);
		CHECK(p.light(), "three");
		const int x = (n + 1) % 3, y = (n + 2) % 3;
		p.c.noLock[1 + n] = true;
		CHECK(!p.mode(n, 1) && !p.o[n].on && p.alive(x) && p.alive(y) && !p.c.sagv, "no lock");
		p.c.noLock[1 + n] = false;
		CHECK(p.mode(n, 1) && p.all(), "lock again\n%s", p.c.log.c_str());
		p.c.neverStops[n] = true;
		CHECK(!p.power(n, false) && p.alive(x) && p.alive(y), "a pipe that doesn't stop");
		p.c.neverStops[n] = false;
		CHECK(p.mode(n, 2) && p.all(), "stops again\n%s", p.c.log.c_str());
		p.rules("failing");
	}
}

static void asleep()
{
	for (int first = 0; first < 3; first++) {
		Three p(2);
		CHECK(p.light(), "three");
		for (int i = 0; i < 3; i++) (void)p.power(i, false);
		p.c.boot(false);
		for (int i = 0; i < 3; i++) {
			const int n = (first + i) % 3;
			p.c.guard = p.others(n);
			CHECK(idResume(&p.o[n]), "resume\n%s", p.c.log.c_str());
			p.c.guard = 0;
			CHECK(p.power(n, true) && p.alive(n), "on after the sleep\n%s", p.c.log.c_str());
		}
		CHECK(p.all(), "all after the sleep");
		p.rules("sleep");
	}
}

static void blanks()
{
	Three p;
	Chip &c = p.c;
	CHECK(p.light(), "three");
	IDisp *a = &p.o[0];
	CHECK(idEvVblank(2) == 64, "the third one's event");
	for (auto &o : p.o) idIrqEnable(&o, true, true);
	for (u32 m = 1; m < 8; m++) {
		u32 want = 0;
		for (u32 i = 0; i < 3; i++) if (m >> i & 1) { c.vblank(i); want |= idEvVblank(i); }
		CHECK(c.waits() && idIrq(a, 1000) == want && !c.waits() && c.r[0x44200] & kOn, "vblanks %u", m);
	}
	for (int n = 0; n < 3; n++) {
		CHECK(p.mode(n, 1) && p.power(n, false) && p.power(n, true), "mode, off, on");
		for (u32 i = 0; i < 3; i++) CHECK(c.r[0x4440C + 16 * i] == 1, "pipe %u's vblank", i);
	}
	CHECK(!idIrqCheck(a), "nothing lost");
	c.r[0x4442C] = 0;
	CHECK(idIrqCheck(a) && c.r[0x4442C] == 1 && !idIrqCheck(a), "the check sees the third pipe");
	idIrqDisable(&p.o[2]);
	c.vblank(2);
	c.vblank(0);
	CHECK(idIrq(a, 1000) == idEvVblank(0) && !c.waits(), "the third one's off");
	p.rules("vblanks");
}

int main()
{
	allThree();
	memory();
	failingThird();
	asleep();
	blanks();
	printf("idisp_three: ok (simulated chip)\n");
}
