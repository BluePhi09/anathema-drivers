// SPDX-License-Identifier: MIT
// host test of idisp against i915's recorded registers and a simulated Haswell output:
// ./test.sh, or c++ -std=gnu++17 -Wall -Wextra -Werror idisp_test.cpp idisp.cpp idisp_edid.cpp -o /tmp/t && /tmp/t
#include "idisp.h"
#include "idisp_gen9.h"
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#define CHECK(c, ...) do { if (!(c)) { printf("FAILED %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

static const uint8_t kEdid[128] = {
	0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x10, 0xac, 0x06, 0xf0, 0x00, 0x00, 0x00, 0x00,
	0x07, 0x12, 0x01, 0x03, 0x80, 0x29, 0x1a, 0x78, 0xee, 0xc1, 0x25, 0xa3, 0x56, 0x4b, 0x99, 0x27,
	0x11, 0x50, 0x54, 0xbf, 0xef, 0x80, 0x95, 0x00, 0x71, 0x4f, 0x81, 0x80, 0x95, 0x0f, 0x01, 0x01,
	0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x9a, 0x29, 0xa0, 0xd0, 0x51, 0x84, 0x22, 0x30, 0x50, 0x98,
	0x36, 0x00, 0x98, 0xff, 0x10, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x38, 0x4b, 0x1e,
	0x53, 0x0e, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xff, 0x00, 0x30,
	0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfc,
	0x00, 0x44, 0x45, 0x4c, 0x4c, 0x20, 0x45, 0x31, 0x39, 0x38, 0x57, 0x46, 0x50, 0x0a, 0x00, 0x87,
};
// i915 on a Dell XPS 8700 (HD 4600, DVI monitor on port B): 1440x900 at 60 Hz, 1024x768 at 60, 1440x900 at 75
static const struct { const char *name; uint32_t reg, val[3]; } kI915[] = {
	{"WRPLL_CTL1", 0x046040, {0xb01e0813, 0xb0200e13, 0xb0260619}},
	{"WM_PIPE_A", 0x045100, {0x00100000, 0x000b0000, 0x00140000}},
	{"WM_LP1", 0x045108, {0x82301000, 0x82300b00, 0x82301400}},
	{"WM_LP2", 0x04510c, {0x86611000, 0x8650b900, 0x86716a00}},
	{"WM_LP3", 0x045110, {0x8881c400, 0x88710200, 0x88921e00}},
	{"LINETIME_A", 0x045270, {0x0000008f, 0x000000a6, 0x00000071}},
	{"HTOTAL_A", 0x060000, {0x076f059f, 0x053f03ff, 0x078f059f}},
	{"HBLANK_A", 0x060004, {0x076f059f, 0x053f03ff, 0x078f059f}},
	{"HSYNC_A", 0x060008, {0x068705ef, 0x049f0417, 0x069705ff}},
	{"VTOTAL_A", 0x06000c, {0x03a50383, 0x032502ff, 0x03ad0383}},
	{"VBLANK_A", 0x060010, {0x03a50383, 0x032502ff, 0x03ad0383}},
	{"VSYNC_A", 0x060014, {0x038c0386, 0x03080302, 0x038c0386}},
	{"PIPESRC_A", 0x06001c, {0x059f0383, 0x03ff02ff, 0x059f0383}},
	{"MULT_A", 0x06002c, {0x00000000, 0x00000000, 0x00000000}},
	{"DDI_FUNC_CTL_A", 0x060400, {0x91020000, 0x91000000, 0x91020000}},
	{"PIPECONF_A", 0x070008, {0xc0000000, 0xc0000000, 0xc0000000}},
	{"DSPCNTR_A", 0x070180, {0x98000000, 0x98000000, 0x98000000}},
	{"DSPSTRIDE_A", 0x070188, {0x00001680, 0x00001000, 0x00001680}},
	{"PORT_CLK_SEL_B", 0x046104, {0x80000000, 0x80000000, 0x80000000}},
	{"TRANS_CLK_SEL_A", 0x046140, {0x40000000, 0x40000000, 0x40000000}},
	{"DDI_BUF_CTL_B", 0x064100, {0x80000000, 0x80000000, 0x80000000}},
	{"DDI_BUF_TRANS_B[18]", 0x064ea8, {0x00ffffff, 0x00ffffff, 0x00ffffff}},
	{"DDI_BUF_TRANS_B[19]", 0x064eac, {0x00040006, 0x00040006, 0x00040006}},
	{"PF_CTL_A", 0x068080, {0x00000000, 0x00000000, 0x00000000}},
	{"DIP_CTL_A", 0x060200, {0x00000000, 0x00000000, 0x00000000}},
};

// WRPLL_CTL for common pixel clocks: output of i915's hsw_ddi_calculate_wrpll()
static const uint32_t kPll[][2] = {
	{25175, 0xb0281a21}, {27000, 0xb0151e0e}, {28320, 0xb01e1a16}, {31500, 0xb01c1e10}, {36000, 0xb01a1a0f}, {40000,
	0xb0201812}, {49500, 0xb016100f}, {50000, 0xb019120f}, {65000, 0xb0200e13}, {74250, 0xb0160a10}, {75000,
	0xb0190c0f}, {78750, 0xb01c0c10}, {83500, 0xb0220a16}, {85500, 0xb013080f}, {88750, 0xb0170a0e}, {106500,
	0xb01e0813}, {108000, 0xb018080f}, {119000, 0xb01e0811}, {135000, 0xb015060e}, {136750, 0xb0260619}, {138500,
	0xb028061a}, {146250, 0xb01a0610}, {148500, 0xb0210614}, {154000, 0xb035061f}, {157500, 0xb01c0610}, {162000,
	0xb012040f}, {187250, 0xb02b041f}, {193250, 0xb0350425}, {205250, 0xb0230417}, {234000, 0xb01a040f}, {241500,
	0xb0110213}, {268500, 0xb05e025f}, {297000, 0xb0160214},
};

// ---- a Haswell output with DDI B: registers, a clock, and frames that only count while the whole chain is right
struct Sim {
	uint32_t live = 1u << 21;            // SDEISR: port B has a monitor
	std::map<uint32_t, uint32_t> r;
	double us = 0, frames = 0;
	uint32_t deadPll = 0;                  // a PLL setting that never locks
	uint32_t maxRate = 540000, dpFailRate = 0;
	uint8_t dpcd[0x700] = {};
	std::string log;
	int badOrder = 0, hung = 0;
	bool deaf = false;                     // a DisplayPort receiver whose equalization never succeeds
	bool gone = false;                     // every register reads as ones
	double lcpllAt = 0;                    // the display PLL locks only at this time
	bool pllStuck = false;                 // the PLLs don't take a new value
	int unclocked = 0;                     // pipe, transcoder or port switched on without a clock: hangs a real machine
	bool selStuck = false;                 // port B's clock select loses what is written
	int dry = 0;                           // timings, plane or cursor of a pipe that is on, touched without a clock: may hang a real machine
	void touch(uint32_t a)
	{
		if (!((a >= 0x60000 && a < 0x60060) || (a >= 0x70040 && a < 0x70300)) || !(get(0x70008) >> 31)) return;
		const uint32_t cs = get(0x46104) >> 29;
		if (cs == 7 || !clock()) dry++;
	}
	uint32_t edidPin = 0, edidAt = 0;      // the DDC pins the monitor answers on, 0: none
	uint32_t otherPin = 0;                 // a second monitor, 1024x768
	uint8_t other[128];

	uint32_t get(uint32_t a) { auto i = r.find(a); return i == r.end() ? 0 : i->second; }
	uint32_t mode() { return (get(0x60400) >> 24) & 7; }
	bool clock()
	{
		uint32_t sel = get(0x46104) >> 29;
		if (sel == 4 || sel == 5) { uint32_t p = get(sel == 4 ? 0x46040 : 0x46060); return p >> 31 && p != deadPll; }
		return sel <= 2;
	}
	bool runs()
	{
		return get(0x70008) >> 31 && get(0x60400) >> 31 && get(0x46140) == 2u << 29 && clock() && get(0x64100) >> 31 &&
		       (mode() < 2 || (get(0x64140) & 0x80000700) == 0x80000300);
	}
	double hz()
	{
		uint32_t sel = get(0x46104) >> 29, p = get(sel == 5 ? 0x46060 : 0x46040);
		double k = 2700000.0 * 2 * ((p >> 16) & 0xff) / (((p >> 8) & 0x3f) * (p & 0xff) * 10.0) * 10;
		if (mode() == 2) k = (sel == 0 ? 540000.0 : sel == 1 ? 270000.0 : 162000.0) * get(0x60040) / get(0x60044) * 10;
		return k * 100 / (((get(0x60000) >> 16) + 1.0) * ((get(0x6000C) >> 16) + 1.0));
	}
	uint32_t rd(uint32_t a)
	{
		if (gone) return ~0u;
		touch(a);
		// a pipe that is on without its PLL: reading its registers may hang the machine
		uint32_t cs = get(0x46104) >> 29;
		if (a >= 0x60000 && a < 0x74000 && !(a >= 0x64000 && a < 0x65000) && get(0x70008) >> 31 && (cs == 4 || cs == 5) &&
		    !(get(cs == 4 ? 0x46040 : 0x46060) >> 31)) hung++;
		switch (a) {
		case 0x130040: return us < lcpllAt ? get(a) & ~(1u << 30) : get(a);
		case 0x45404: return get(a) >> 31 ? 0xC0000000 : 0x40000000;
		case 0x70008: return (get(a) & ~(1u << 30)) | (get(a) >> 31 << 30);
		case 0x64100: return (get(a) & ~0x80u) | (get(a) >> 31 ? 0 : 0x80);
		case 0x64144: return (get(0x64140) & 0x700) == 0x200 ? 1u << 25 : 0;
		case 0x70040: return (uint32_t)frames;
		case 0x70048: return (uint32_t)(us - (frames - (uint32_t)frames) * 1e6 / (hz() > 0 ? hz() : 60));
		case 0xC4000: return live;
		case 0xC5108: return get(0xC5100) && (get(0xC5100) == edidPin || get(0xC5100) == otherPin) && ((get(0xC5104) >> 1) & 0x7f) == 0x50 ? 1u << 11 : 1u << 10;
		case 0xC510C: { uint32_t v; memcpy(&v, (get(0xC5100) == otherPin ? other : kEdid) + edidAt % 128, 4); edidAt += 4; return v; }
		}
		return get(a);
	}
	void aux()
	{
		uint8_t b[20];
		for (int i = 0; i < 20; i++) b[i] = (uint8_t)(get(0xE4114 + (i & ~3)) >> (24 - 8 * (i & 3)));
		uint32_t cmd = b[0] >> 4, addr = (b[0] & 15u) << 16 | b[1] << 8 | b[2], len = b[3] + 1u;
		uint8_t out[20] = {};
		uint32_t n = 1;
		if (cmd == 8) for (uint32_t i = 0; i < len; i++) dpcd[addr + i] = b[4 + i];
		if (cmd == 9) {
			// lanes lock once the port drives with swing 1; equalization needs pattern 2 or 3
			bool lane = (get(0x64100) >> 24 & 15) >= 4 && dpcd[0x100] * 27000u != dpFailRate, eq = lane && !deaf && (dpcd[0x102] & 3) >= 2;
			for (int i = 0; i < 2; i++) dpcd[0x202 + i] = eq ? 0x77 : lane ? 0x11 : 0;
			dpcd[0x204] = eq;
			dpcd[0x206] = dpcd[0x207] = 0x11;
			for (uint32_t i = 0; i < len; i++) out[1 + i] = dpcd[addr + i];
			n = 1 + len;
		}
		for (int i = 0; i < 20; i += 4) r[0xE4114 + i] = (uint32_t)out[i] << 24 | out[i + 1] << 16 | out[i + 2] << 8 | out[i + 3];
		r[0xE4110] = (r[0xE4110] & ~(1u << 31 | 1u << 28 | 1u << 25 | 0x1fu << 20)) | 1u << 30 | n << 20;
	}
	void wr(uint32_t a, uint32_t v)
	{
		uint32_t sel = get(0x46104) >> 29;
		touch(a);
		if (selStuck && a == 0x46104) return;
		// the PLL and its timings must not change under a running pipe, and the port clock not under a running port
		if (a == (sel == 5 ? 0x46060u : 0x46040u) && (sel == 4 || sel == 5) && v != get(a)) badOrder++;
		if ((a >= 0x60000 && a <= 0x60014) && get(0x70008) >> 31) badOrder++;
		if (a == 0x46104 && get(0x64100) >> 31) badOrder++;
		if (a == 0x60400 && !(v >> 31) && get(0x70008) >> 31) badOrder++;
		if (a == 0x44008 || a == 0xC4008 || a == 0x44040) { r[a] = get(a) & ~v; return; }
		if (a == 0xC4030) { r[a] = (v & ~0x030303u) | (get(a) & 0x030303 & ~v); return; }
		if (a == 0xC5104) edidAt = 0;
		if (pllStuck && (a == 0x46040 || a == 0x46060)) return;
		uint32_t cs = get(0x46104) >> 29;
		if ((a == 0x70008 || a == 0x60400 || a == 0x64100) && v >> 31 && (cs == 7 || ((cs == 4 || cs == 5) && !(get(cs == 4 ? 0x46040 : 0x46060) >> 31)))) unclocked++;
		r[a] = v;
		if (a == 0xE4110 && v >> 31) aux();
	}
};

static void __attribute__((format(printf, 2, 3))) simLog(void *c, const char *f, ...)
{
	char b[256];
	va_list ap;
	va_start(ap, f);
	vsnprintf(b, sizeof b, f, ap);
	va_end(ap);
	((Sim *)c)->log += std::string(b) + "\n";
}

static IDIO simIO(Sim *s)
{
	IDIO io;
	io.ctx = s;
	io.rd = [](void *c, uint32_t a) { return ((Sim *)c)->rd(a); };
	io.wr = [](void *c, uint32_t a, uint32_t v) { ((Sim *)c)->wr(a, v); };
	io.delay = [](void *c, uint32_t us) { Sim *s = (Sim *)c; s->us += us; if (s->runs()) s->frames += us * s->hz() / 1e6; };
	io.log = simLog;
	return io;
}

// the firmware's 1024x768 on port B with PLL 2
static void firmware(Sim *s, bool dp)
{
	s->r[0x45404] = 0;
	s->r[0x130040] = 0x44000037; s->r[0x42014] = 0x24000002; s->r[0x145D10] = 0x05a2404f; s->r[0x145D14] = 0x140000a0;
	for (auto &e : kI915) s->r[e.reg] = e.val[1];
	s->r[0x46060] = 0xb0200e13; s->r[0x46040] = 0;
	for (int p = 0; p < 5; p++) s->r[0x46100 + 4 * p] = p == 1 ? 0xA0000000u : 0xE0000000u;
	s->r[0x7019C] = 0x40000;
	s->r[0x64100] = 0x80010000;            // lanes reversed on this board
	if (dp) {
		s->r[0x60400] = 0x92000002; s->r[0x46104] = 1u << 29; s->r[0x64140] = 0x80040300; s->r[0x64100] = 0x80000002;
		uint32_t m[4];
		IDDpLink l = {270000, 2};
		idDpMN(65000, l, &m[0], &m[1], &m[2], &m[3]);
		s->r[0x60030] = m[0]; s->r[0x60034] = m[1]; s->r[0x60040] = m[2]; s->r[0x60044] = m[3];
	}
}

static void setup(IDisp *d, Sim *s, bool dp)
{
	*d = IDisp{};
	d->io = simIO(s);
	d->gen = kIDHaswell;
	firmware(s, dp);
	CHECK(idProbe(d), "no output found");
	CHECK(d->pipe == 0 && d->ddi == 1 && idCanSetModes(d), "pipe %d ddi %d", d->pipe, d->ddi);
	CHECK(d->fwMode.hActive == 1024 && d->fwMode.vSyncW == 6 && (dp || d->fwMode.pclkKHz == 64962), "clock %u", d->fwMode.pclkKHz);
	memcpy(d->sink.edid, kEdid, 128);
	d->sink.edidLen = 128;
	idEdidSink(&d->sink);
}

static void testPll()
{
	for (auto &p : kPll) {
		IDPll o;
		CHECK(idHswWrpll(p[0] * 1000, &o) && o.ctl == p[1], "%u kHz: %08x, i915 %08x", p[0], o.ctl, p[1]);
		uint32_t diff = o.kHz > p[0] ? o.kHz - p[0] : p[0] - o.kHz;
		CHECK(diff * 1000ull <= p[0] * 6ull, "%u kHz: made %u", p[0], o.kHz);
	}
	IDPll o;
	CHECK(idHswWrpll(106500000, &o) && o.kHz == 106578, "i915 says 106578, not %u", o.kHz);
	o = IDPll{1, 1};
	CHECK(!idHswWrpll(400000000, &o) && !o.ctl && !o.kHz, "over the limit");
}

static void testEdid(FBMode *m, uint32_t *n)
{
	// the list i915 offers for this monitor, and 1280x1024, which it squeezes into its 1440x900
	static const uint16_t want[][3] = {
		{1440, 900, 60}, {1440, 900, 75}, {1152, 864, 75}, {1024, 768, 75}, {1024, 768, 70}, {1024, 768, 60}, {1280, 1024, 60}, {1280, 1024, 75},
		{800, 600, 75}, {800, 600, 72}, {800, 600, 60}, {800, 600, 56}, {640, 480, 75}, {640, 480, 73},
		{640, 480, 60}, {832, 624, 75}, {640, 480, 67}, {720, 400, 70},
	};
	*n = idEdidModes(kEdid, 128, m, FB_MAX_MODES);
	CHECK(*n == 18, "%u modes", *n);
	CHECK(m[0].hActive == 1440 && m[0].preferred && m[0].pclkKHz == 106500 && m[0].vSyncPos && !m[0].hSyncPos, "preferred");
	for (auto &w : want) {
		bool found = false;
		for (uint32_t i = 0; i < *n; i++)
			found = found || (m[i].hActive == w[0] && m[i].vActive == w[1] && (m[i].refreshMilliHz() + 500) / 1000 == w[2]);
		CHECK(found, "%ux%u@%u is missing", w[0], w[1], w[2]);
	}
	// an HDMI television: 1080p by code (native flag set), 720p, 4K30 over its panel
	uint8_t tv[256];
	memcpy(tv, kEdid, 128);
	const uint8_t dtd[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0, 0, 0, 0, 0, 0, 0x1e};
	memcpy(tv + 54, dtd, 18);
	memset(tv + 128, 0, 128);
	const uint8_t cta[] = {2, 3, 19, 0, 0x43, 0x90, 4, 95, 0x67, 3, 12, 0, 0x10, 0, 0x80, 45, 0xE2, 0, 0x40};
	memcpy(tv + 128, cta, sizeof cta);
	tv[126] = 1;
	for (int b = 0; b < 2; b++) { uint8_t sum = 0; for (int i = 0; i < 127; i++) sum = (uint8_t)(sum + tv[128 * b + i]); tv[128 * b + 127] = (uint8_t)-sum; }
	FBMode t[FB_MAX_MODES];
	uint32_t c = idEdidModes(tv, 256, t, FB_MAX_MODES);
	bool hd = false, uhd = false;
	for (uint32_t i = 0; i < c; i++) { hd = hd || t[i].vActive == 720; uhd = uhd || t[i].vActive == 2160; }
	CHECK(t[0].vActive == 1080 && hd && uhd && idVic(t[0]) == 16, "vic %u", idVic(t[0]));
	IDSink s = {};
	memcpy(s.edid, tv, 256);
	s.edidLen = 256;
	idEdidSink(&s);
	CHECK(s.hdmi && s.maxTMDSkHz == 225000 && s.fullRangeSel, "%u", s.maxTMDSkHz);
	uint32_t dw[8];
	idAviInfoframe(t[0], 16, true, dw);
	uint8_t sum = 0;
	for (int i = 0; i < 32; i++) sum = (uint8_t)(sum + (dw[i / 4] >> (8 * (i & 3))));
	CHECK(sum == 0 && (dw[0] & 0xffffff) == 0x0d0282, "infoframe");
}

static const FBMode &pick(const FBMode *m, uint32_t n, uint32_t w, uint32_t hz)
{
	for (uint32_t i = 0; i < n; i++)
		if (m[i].hActive == w && (m[i].refreshMilliHz() + 500) / 1000 == hz) return m[i];
	CHECK(false, "%u@%u", w, hz);
	return m[0];
}

static void testModes(const FBMode *m, uint32_t n)
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	d.wrpll = 0;                           // i915 took the first PLL
	const FBMode *w[3] = {&pick(m, n, 1440, 60), &pick(m, n, 1024, 60), &pick(m, n, 1440, 75)};
	for (int i = 0; i < 3; i++) {
		IDState st;
		CHECK(idCompute(&d, *w[i], IDSurface{0x8000000, w[i]->srcW * 4}, &st), "mode %d refused", i);
		IDPll i915;                        // it is content with 106.578 MHz for 106.5; idCompute wants the rate itself
		CHECK(idHswWrpll(w[i]->pclkKHz * 1000, &i915) && (i || st.pclkKHz == 106500), "%u kHz", st.pclkKHz);
		st.pll = i915.ctl;
		st.linetime = ((w[i]->hActive + w[i]->hBlank) * 8000u + i915.kHz / 2) / i915.kHz;
		CHECK(st.bufCtl == 0x10000, "the board's lane reversal is lost");
		st.bufCtl = 0;                     // the Dell has none
		CHECK(idSetMode(&d, &st), "mode %d: %s", i, s.log.c_str());
		for (auto &e : kI915) {
			uint32_t v = s.rd(e.reg);
			CHECK(v == e.val[i], "mode %d %s: %08x, i915 %08x", i, e.name, v, e.val[i]);
		}
		CHECK(s.get(0x7019C) == 0x8000000, "surface");
		CHECK(s.badOrder == 0, "mode %d: %d writes in the wrong order", i, s.badOrder);
	}
	CHECK(s.log.find("1440x900 at 59.9") != std::string::npos, "%s", s.log.c_str());
	// every mode of the monitor comes up
	for (uint32_t i = 0; i < n; i++) {
		IDState st;
		CHECK(idCompute(&d, m[i], IDSurface{0x8000000, (m[i].srcW * 4 + 63) & ~63u}, &st) && idSetMode(&d, &st), "mode %u", i);
	}
	// off and on again
	CHECK(idSetPower(&d, false) && !s.runs() && !(s.get(0x46040) >> 31), "still on");
	CHECK(idSetPower(&d, true) && s.runs(), "%s", s.log.c_str());
	CHECK(s.badOrder == 0, "%d writes in the wrong order", s.badOrder);
	// over the link's limit, or not a mode
	FBMode big = *w[0];
	big.pclkKHz = 170000;
	CHECK(!idModeOK(&d, big), "170 MHz on a single DVI link");
	big = *w[0];
	big.hSyncW = 500;
	CHECK(!idModeOK(&d, big), "sync outside the blanking");
}

static void testWatchdog(const FBMode *m, uint32_t n)
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	std::map<uint32_t, uint32_t> before = s.r;
	IDState st;
	CHECK(idCompute(&d, pick(m, n, 1440, 60), IDSurface{0x8000000, 5760}, &st), "refused");
	CHECK(st.clkSel == 0xA0000000, "the port's own PLL");
	s.deadPll = st.pll;               // this mode's PLL never locks: no vblank
	idIrqEnable(&d, true, true);
	CHECK(!idSetMode(&d, &st), "a dead mode was reported as set");
	CHECK(s.runs() && d.on, "the firmware's mode isn't back: %s", s.log.c_str());
	CHECK(d.irqBits, "interrupts lost");
	before[0x46040] = s.r[0x46040];
	for (auto &e : kI915) CHECK(s.rd(e.reg) == before[e.reg], "%s: %08x, before %08x", e.name, s.rd(e.reg), before[e.reg]);
	CHECK(s.r[0x7019C] == 0x40000 && s.r[0x46060] == before[0x46060] && s.r[0x64100] == before[0x64100], "firmware state");
	// a PLL that isn't on, or no clock chosen: nothing is ever switched on with it
	IDState off = st;
	off.pll &= ~(1u << 31);
	s.unclocked = 0;
	CHECK(!idSetMode(&d, &off) && s.runs() && d.on, "%s", s.log.c_str());
	off = st;
	off.clkSel = 7u << 29;
	CHECK(!idSetMode(&d, &off) && s.runs() && d.on, "%s", s.log.c_str());
	CHECK(s.unclocked == 0, "%d times a pipe or port was on without a clock", s.unclocked);
}

// the PLL goes off under the running pipe: it is switched on again, and if that fails nothing of the pipe is read
static void testClockLoss(const FBMode *m, uint32_t n)
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	IDState st;
	CHECK(idCompute(&d, pick(m, n, 1440, 60), IDSurface{0x8000000, 5760}, &st) && idSetMode(&d, &st), "refused");
	uint32_t pll = st.clkSel >> 29 == 4 ? 0x46040 : 0x46060;
	s.r[pll] &= ~(1u << 31);
	CHECK(!idClockOn(&d) && !idRunning(&d, nullptr) && !s.hung, "%d reads", s.hung);
	CHECK(idSetPower(&d, false) && !s.runs() && !(s.get(0x70008) >> 31) && !d.dead && !s.hung, "%d reads: %s", s.hung, s.log.c_str());
	CHECK(idSetPower(&d, true) && s.runs(), "%s", s.log.c_str());
	s.r[pll] &= ~(1u << 31);
	s.pllStuck = true;
	std::map<uint32_t, uint32_t> before = s.r;
	CHECK(!idSetPower(&d, false) && d.dead && !idSetMode(&d, &st) && !idSetPower(&d, true) && !idRestoreFirmware(&d), "went on");
	CHECK(!s.hung && s.r[0x70008] == before[0x70008] && s.r[0x64100] == before[0x64100], "%d reads", s.hung);
}

// after a system sleep the display PLL locks a little late: waited for. One that never locks: refused in bounded time
static void testLateDisplayPll(const FBMode *m, uint32_t n)
{
	for (int never = 0; never < 2; never++) {
		Sim s;
		IDisp d;
		setup(&d, &s, false);
		IDState st;
		CHECK(idCompute(&d, pick(m, n, 1440, 60), IDSurface{0x8000000, 5760}, &st) && idSetMode(&d, &st) && idSetPower(&d, false), "refused");
		double t = s.us;
		s.lcpllAt = never ? 1e18 : s.us + 3000;
		bool ok = idSetPower(&d, true);
		CHECK(ok == !never && s.runs() == !never && !s.unclocked && !s.hung && s.us - t < 400000, "%d, %.0f us: %s", ok, s.us - t, s.log.c_str());
		if (!never) CHECK(d.cur.pll == st.pll && d.cur.clkSel == st.clkSel, "another mode came back");
	}
}

static void testDP(const FBMode *m, uint32_t n)
{
	Sim s;
	IDisp d;
	setup(&d, &s, true);
	CHECK(d.fw.lanes == 2 && d.fw.rateKHz == 270000 && d.fw.enhanced, "firmware link");
	CHECK(d.fwMode.pclkKHz > 64990 && d.fwMode.pclkKHz <= 65000, "%u", d.fwMode.pclkKHz);
	const uint8_t caps[3] = {0x12, 0x14, 0xc4};
	memcpy(s.dpcd, caps, 3);
	memcpy(d.sink.dpcd, caps, 3);
	IDState st;
	const FBMode &w = pick(m, n, 1440, 60);
	CHECK(idCompute(&d, w, IDSurface{0x8000000, 5760}, &st) && st.lanes == 2 && st.rateKHz == 162000, "%u x %u", st.lanes, st.rateKHz);
	CHECK(idSetMode(&d, &st) && s.runs(), "%s", s.log.c_str());
	CHECK(s.dpcd[0x100] == 6 && s.dpcd[0x101] == 0x82 && s.dpcd[0x102] == 0 && s.dpcd[0x600] == 1, "receiver set-up");
	CHECK(s.badOrder == 0, "%d", s.badOrder);
	// a cable that doesn't take the slowest link: the next one is used
	s.dpFailRate = 162000;
	CHECK(idCompute(&d, w, IDSurface{0x8000000, 5760}, &st) && idSetMode(&d, &st), "%s", s.log.c_str());
	CHECK(st.rateKHz == 270000 && s.dpcd[0x100] == 10 && s.runs(), "%u", st.rateKHz);
	// a receiver that names a waiting time no receiver has (4 is the most) and never locks: IOFramebuffer's lock is held meanwhile
	d.sink.dpcd[14] = 0x7f;
	s.deaf = true;
	const double from = s.us;
	CHECK(!idSetMode(&d, &st) && s.us - from < 6e6, "%.1f s", (s.us - from) / 1e6);
	d.sink.dpcd[14] = 0;
	s.deaf = false;
	// data rate / link symbol rate and pixel rate / symbol rate (i915's intel_link_compute_m_n)
	uint32_t dm, dn, lm, ln;
	idDpMN(148500, IDDpLink{270000, 4}, &dm, &dn, &lm, &ln);
	CHECK((dm >> 25) == 63 && dn == 0x800000 && (dm & 0xffffff) == 0x34CCCC, "%x %x %x %x", dm, dn, lm, ln);
	CHECK((uint64_t)lm * 270000 / ln == 148499 || (uint64_t)lm * 270000 / ln == 148500, "%x/%x", lm, ln);
}

// no firmware mode: the port is found, its mode comes up, and a dead one leaves the output off
static void testCold(const FBMode *m, uint32_t n)
{
	Sim s;
	IDisp d = {};
	d.io = simIO(&s);
	firmware(&s, false);
	s.r[0x70008] = s.r[0x60400] = s.r[0x70180] = s.r[0x64100] = 0;
	const uint8_t caps[3] = {0x12, 0x0a, 0x84};
	memcpy(s.dpcd, caps, 3);
	CHECK(!idProbe(&d) && idColdStart(&d) && !d.sink.edidLen && d.cdclkKHz == 540000 && d.memLat[4] == 800, "no EDID: no monitor yet, and the output can still be started");
	d.ddi = 1;
	d.link = kIDDVI;
	d.sink.maxTMDSkHz = 165000;
	IDState st;
	CHECK(idCompute(&d, pick(m, n, 1440, 60), IDSurface{0x8000000, 5760}, &st) && idSetMode(&d, &st) && s.runs(), "%s", s.log.c_str());
	s.deadPll = st.pll;
	CHECK(!idSetMode(&d, &st) && !(s.get(0x64100) >> 31) && !(s.get(0x70008) >> 31), "a dead mode is left on");
}

// which socket: the monitor is found where it is, also when the output ran in another one; a search that finds none changes nothing
static void testFind()
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	const IDSink was = d.sink;
	const int link = d.link;
	s.edidPin = 4;                                 // port C's
	s.live = 1u << 22;
	s.r[0x64200] = 1u << 16;                       // the board's lane reversal there
	CHECK(idPlugged(&d) == 4 && !idConnected(&d), "%x", idPlugged(&d));
	CHECK(!idFindMonitor(&d, 1u << 3) && d.ddi == 1 && d.link == link && !memcmp(&d.sink, &was, sizeof was), "port %d", d.ddi);
	IDisp f = d;
	CHECK(idFindMonitor(&f, idPlugged(&d)) && f.ddi == 2 && f.link == kIDDVI && f.sink.edidLen >= 128 && f.lanesKeep & 1u << 16, "port %d", f.ddi);
	CHECK(idSetPower(&d, false), "off");
	idTake(&d, &f);
	CHECK(d.ddi == 2 && d.cold && idConnected(&d) && idCanSetModes(&d) && !idRestoreFirmware(&d), "the old monitor's mode comes back");
	s.gone = true;
	CHECK(!idPlugged(&d), "sockets of a chip that is gone");
}

// a driver died in the middle of a mode set: the pipe runs, its plane doesn't. Nothing of that may be left on when the
// cold start begins, and no clock may go away under something that still runs
static void testHalfDead(const FBMode *m, uint32_t n)
{
	Sim s;
	IDisp d = {};
	d.io = simIO(&s);
	firmware(&s, false);
	s.edidPin = 5;
	s.r[0x70180] = 0;
	CHECK(!idProbe(&d), "a pipe without a picture isn't a firmware mode");
	CHECK(idColdStart(&d) && d.ddi == 1 && d.link == kIDDVI && d.sink.edidLen == 128 && !d.on, "%s", s.log.c_str());
	CHECK(!(s.get(0x70008) >> 31) && !(s.get(0x60400) >> 31) && !(s.get(0x64100) >> 31) && !(s.get(0x46060) >> 31) &&
	      s.get(0x46104) >> 29 == 7 && !s.get(0x46140), "something is left on");
	CHECK(s.badOrder == 0, "%d writes in the wrong order", s.badOrder);
	IDState st;
	CHECK(idCanSetModes(&d) && idCompute(&d, pick(m, n, 1440, 60), IDSurface{0x8000000, 5760}, &st) && idSetMode(&d, &st) && s.runs(),
	      "%s", s.log.c_str());
	CHECK(s.badOrder == 0, "%d writes in the wrong order", s.badOrder);
	// a laptop panel in that state isn't touched
	s.r[0x7F008] = 1u << 31;
	std::map<uint32_t, uint32_t> before = s.r;
	CHECK(!idColdStart(&d) && s.r[0x7F008] == before[0x7F008] && s.r[0x70008] == before[0x70008], "touched");
	s.r[0x7F008] = 0;
	s.r[0x130040] = 0x80000000;                    // the display clock's PLL is off
	CHECK(!idColdStart(&d) && s.r[0x70008] == before[0x70008], "started without a clock");
}

// the same, and the clock is gone too: the pipe says that it is on, and nothing of it but that may be asked or written
static void testDeadClock(const FBMode *m, uint32_t n)
{
	for (int what = 0; what < 3; what++) {
		Sim s;
		IDisp d = {};
		d.io = simIO(&s);
		firmware(&s, false);
		s.edidPin = 5;
		if (what == 0) s.r[0x46060] &= ~(1u << 31);         // its PLL off
		if (what == 1) s.r[0x46104] = 7u << 29;             // the port on no clock
		if (what == 2) s.r[0x46104] = 3u << 29;             // the port on SPLL, which is off
		CHECK(!idProbe(&d) && !s.dry, "%d: %d registers of a dead pipe", what, s.dry);
		CHECK(idColdStart(&d) && !s.dry && !(s.get(0x70008) >> 31), "%d: %d registers of a dead pipe\n%s", what, s.dry, s.log.c_str());
		IDState st;
		CHECK(idCanSetModes(&d) && idCompute(&d, pick(m, n, 1440, 60), IDSurface{0x8000000, 5760}, &st) && idSetMode(&d, &st) && s.runs() && !s.dry, "%d: %s", what, s.log.c_str());
		// the port's clock doesn't take what is written: the pipe stays off, and nobody waits for its frames
		CHECK(idSetPower(&d, false) && !d.on, "off");
		s.selStuck = true;
		s.unclocked = 0;
		CHECK(!idSetPower(&d, true) && !d.on && !s.unclocked && !s.dry && !(s.get(0x70008) >> 31), "%d: %d on without a clock, %d touched\n%s", what, s.unclocked, s.dry, s.log.c_str());
		s.selStuck = false;
		CHECK(idSetPower(&d, true) && d.on && s.runs(), "%s", s.log.c_str());
	}
}

// what makes a mode set a guess keeps the firmware's timing
static void testKeepFirmware()
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	s.edidPin = 5;
	CHECK(idReadSink(&d) && !d.sink.otherPin && idCanSetModes(&d), "the usual pins");
	s.edidPin = 4;                                 // another port's pins answer: maybe another monitor
	CHECK(idReadSink(&d) && d.sink.edidLen == 128 && d.sink.otherPin && !idCanSetModes(&d), "%d", d.sink.otherPin);
	setup(&d, &s, false);
	s.r[0x61400] = 0xA1000000; s.r[0x71008] = 0xC0000000; s.r[0x71180] = 0x98000000;    // the firmware lit two monitors
	CHECK(idProbe(&d) && d.pipe == 0 && d.pipes == 2 && !idCanSetModes(&d), "%d pipes", d.pipes);
}

static void testIrq()
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	CHECK(idConnected(&d), "port B has a monitor");
	idIrqEnable(&d, true, true);
	CHECK(s.r[0x4400C] == 0x90000001 && s.r[0x44004] == ~0x10000001u && s.r[0xC4004] == ~0xE00000u && (s.r[0xC4030] & 0x101010) == 0x101010,
	      "%08x %08x", s.r[0x4400C], s.r[0xC4030]);
	CHECK(idIrq(&d) == 0, "nothing pending");
	s.r[0x44008] = 1;
	CHECK(idIrq(&d) == kIDEvVblank && s.r[0x44008] == 0 && s.r[0x4400C] >> 31, "vblank");
	s.r[0x44008] = 1u << 28; s.r[0xC4008] = 1u << 21; s.r[0xC4030] = 0x101012;
	CHECK(idIrq(&d) == kIDEvHotplug && !s.r[0xC4008] && s.r[0xC4030] == 0x101010 && s.r[0xC400C] == 0xE00000 && d.plugSeen == 2, "hot plug");
	s.r[0x44008] = 1u << 28; s.r[0xC4008] = 1u << 23; s.r[0xC4030] = 0x121010;
	CHECK(idIrq(&d) == kIDEvHotplug && d.plugSeen == 10 && !s.r[0xC4008], "hot plug in another socket");
	// the 3D driver's part: called with the master bit off, also when only it wants interrupts
	static uint32_t inGT, masterThen;
	static Sim *sim;
	sim = &s;
	s.r[0x44014] = ~0u;
	idIrqGT(&d, [](void *) { inGT++; masterThen = sim->r[0x4400C] >> 31; }, nullptr);
	CHECK(s.r[0x44014] == ~1u && s.r[0x4401C] == 1 && s.r[0x4400C] == 0x90000001, "%08x", s.r[0x4400C]);
	// any of its registers lost, or an event whose message got lost: seen and put right, and silent when all is well
	CHECK(!idIrqCheck(&d), "nothing wrong");
	const std::pair<uint32_t, uint32_t> lost[] = {{0x4400C, 0x10000001}, {0x4400C, 0}, {0x44004, ~0u}, {0xC4004, ~0u}, {0xC400C, 0}, {0x44014, ~0u}, {0x4401C, 0}};
	for (auto &l : lost) {
		const uint32_t good = s.r[l.first];
		s.r[l.first] = l.second;
		CHECK(idIrqCheck(&d) && s.r[l.first] == good && s.r[0x4400C] == 0x90000001 && !idIrqCheck(&d), "%05x: %08x", l.first, s.r[l.first]);
	}
	s.r[0xC4004] &= 0x03E20000;                    // a chip may not keep the bits it doesn't have (Gen9's doesn't)
	CHECK(!idIrqCheck(&d), "bits of the mask that aren't there");
	s.r[0x44008] = 1;
	CHECK(idIrqCheck(&d) && idIrq(&d) == kIDEvVblank && !idIrqCheck(&d), "a lost message");
	idIrq(&d);
	s.r[0x44008] = 1;
	CHECK(!idIrqCheck(&d) && idIrq(&d) == kIDEvVblank, "a vblank on its way: nothing had stopped");
	inGT = 0;
	s.gone = true;
	CHECK(!idIrqCheck(&d), "a chip that is gone");
	s.gone = false;
	// a chip that is gone reads as ones (the line may be another device's): no vblank, no hot plug, no 3D event
	const uint32_t was = inGT;
	s.gone = true;
	CHECK(idIrq(&d) == 0 && inGT == was, "events of a chip that is gone");
	s.gone = false;
	CHECK(s.r[0x4400C] == 0x90000001, "off for ever: %08x", s.r[0x4400C]);
	// a 3D cause that doesn't stop: off, the display's go on, and each new try comes later than the last
	for (uint32_t t = 1, ms = 10000; t <= 256; t *= 2) {
		uint32_t n = 0, e = 0;
		ms += 1000;
		while (n < 200000 && !((e = idIrq(&d, ms)) & kIDEvGTStorm)) n++;
		CHECK(n > 20000 && n < 40000 && s.r[0x44014] == ~0u && !s.r[0x4401C] && s.r[0x4400C] == 0x90000001, "%u interrupts", n);
		s.r[0x44008] = 1;
		CHECK(idIrq(&d, ms) == kIDEvVblank, "the display's interrupts went with the 3D ones");
		uint32_t secs = 1;
		for (; secs < 100 && (idIrqCheck(&d), s.r[0x44014] != ~1u); secs++) CHECK(!s.r[0x4401C], "on too early");
		CHECK(secs == (t < 64 ? t : 64) && s.r[0x4401C] == 1, "%u s, not %u", secs, t);
	}
	for (uint32_t ms = 900000; ms < 960000; ms += 1000) for (int i = 0; i < 20000; i++) CHECK(!(idIrq(&d, ms) & kIDEvGTStorm), "20000 a second aren't a storm");
	inGT = 0;
	idIrqDisable(&d);
	CHECK(s.r[0x4400C] == 1u << 31 && s.r[0x44004] == ~0u, "the 3D driver's interrupt went with the display's");
	CHECK(idIrq(&d) == 0 && inGT == 1 && !masterThen && s.r[0x4400C] == 1u << 31, "%u calls", inGT);
	idIrqGT(&d, nullptr, nullptr);
	CHECK(s.r[0x4400C] == 0 && s.r[0x4401C] == 0 && s.r[0x44014] == ~0u && idIrq(&d) == 0 && inGT == 1, "still on");
}

// Gen9's PLL maths only (i915's values; no hardware has run them), and that Gen9 is refused mode sets
static void testGen9()
{
	IDGen9Pll o;
	CHECK(idGen9Wrpll(148500, &o) && o.cfgcr1 == 0x80400173 && o.cfgcr2 == 0x3a5, "%08x %08x", o.cfgcr1, o.cfgcr2);
	o = IDGen9Pll{1, 1};
	CHECK(!idGen9Wrpll(1000, &o) && !o.cfgcr1 && !o.cfgcr2, "a clock no divider reaches");
	CHECK(kIDGen9HDMI[8][0] && kIDGen9HDMI[10][0], "buffer table");
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	d.gen = kIDGen9;
	IDState st = d.cur;
	CHECK(!idCanSetModes(&d) && !idSetMode(&d, &st), "Gen9 would set a mode");
	// two monitors, and newer PCHs number the pins differently: the one whose size is on screen, not the one on Haswell's pin
	memcpy(s.other, kEdid, 128);
	static const uint8_t t1024[8] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30};
	memcpy(s.other + 54, t1024, 8);
	s.other[127] = 0;
	uint8_t sum = 0;
	for (int i = 0; i < 127; i++) sum = (uint8_t)(sum + s.other[i]);
	s.other[127] = (uint8_t)-sum;
	s.edidPin = 5; s.otherPin = 4;
	CHECK(idProbe(&d) && idReadSink(&d) && !memcmp(d.sink.edid, s.other, 128), "the wrong monitor's EDID");
	s.edidPin = 1; s.otherPin = 0;                 // no such monitor: any that answers
	CHECK(idReadSink(&d) && !memcmp(d.sink.edid, kEdid, 128), "no EDID");
}

// a cause that doesn't clear: the interrupt comes again at once, for ever
static void testStorm()
{
	Sim s;
	IDisp d;
	setup(&d, &s, false);
	idIrqEnable(&d, true, true);
	for (uint32_t i = 0; i < 200000; i++) {        // 144 a second for a long time is none
		s.r[0x44008] = 1;
		CHECK(idIrq(&d, i * 7) == kIDEvVblank, "%u", i);
	}
	uint32_t n = 0, ev = 0;
	for (; n < 100000 && s.r[0x4400C] >> 31; n++) {
		s.r[0x44008] = 1;
		ev = idIrq(&d, 2000000 + n / 100);
	}
	CHECK(n > 1000 && n < 10000 && (ev & kIDEvStorm) && !s.r[0x4400C] && s.r[0x44004] == ~0u, "%u interrupts", n);
	idIrqEnable(&d, true, true);
	CHECK(!s.r[0x4400C], "on again");
}

// a function control register with values no chip has: eight lanes, port H
static void testOddFirmware()
{
	Sim s;
	IDisp d = {};
	d.io = simIO(&s);
	d.gen = kIDHaswell;
	firmware(&s, true);
	s.r[0x60400] |= 7u << 1;
	CHECK(idProbe(&d) && d.fw.lanes <= 4, "%u lanes", d.fw.lanes);
	d = IDisp{};
	d.io = simIO(&s);
	d.gen = kIDHaswell;
	s.r[0x60400] |= 7u << 28;
	CHECK(!idProbe(&d), "port %d", d.ddi);
}

int main()
{
	FBMode m[FB_MAX_MODES];
	uint32_t n;
	testPll();
	testEdid(m, &n);
	testModes(m, n);
	testWatchdog(m, n);
	testClockLoss(m, n);
	testLateDisplayPll(m, n);
	testDP(m, n);
	testCold(m, n);
	testFind();
	testHalfDead(m, n);
	testDeadClock(m, n);
	testKeepFirmware();
	testIrq();
	testOddFirmware();
	testStorm();
	testGen9();
	puts("idisp: ok");
	return 0;
}
