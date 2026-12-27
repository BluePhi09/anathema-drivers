// SPDX-License-Identifier: MIT
// Host test of the modes idisp offers and sets: monitors with up to 4 EDID blocks behind a played GMBUS and AUX channel, whole and
// broken; the limits of chip, port and cable; 59.94 beside 60 Hz on the PLL and over DisplayPort. With file names: those EDIDs' lists.
#include "idisp.h"
#include "../shared/edid_modes.h"
#include "../shared/tests/edid_build.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <map>
#include <numeric>

#define CHECK(c, ...) do { if (!(c)) { printf("line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

// a monitor on the wire. Its segment pointer is forgotten when a transfer stops, as E-DDC says
struct Wire {
	std::map<uint32_t, uint32_t> r;
	const uint8_t *e = nullptr;
	uint32_t len = 0, seg = 0, at = 0, addr = 0;
	bool oldOne = false;                   // knows no segment pointer
	uint32_t spoil = 99, spoilTimes = 0;   // this block comes with a wrong byte so often
	uint32_t reads[9] = {};
	bool nak = false, open = false;
	double us = 0;
	uint8_t dpcd[16] = {0x12, 0x14, 0xc4};

	uint8_t byte()
	{
		const uint32_t p = seg * 256 + at % 256, b = p / 128;
		if (p % 128 == 0 && b < 9) reads[b]++;
		at++;
		uint8_t v = p < len ? e[p] : 0xff;
		if (b == spoil && p % 128 == 77 && spoilTimes) { spoilTimes--; v ^= 0x10; }
		return v;
	}
	void stop() { seg = 0; open = false; }
	uint32_t rd(uint32_t a)
	{
		if (a == 0xC5108) return nak ? 1u << 10 : open ? 1u << 14 | 1u << 11 : 0;
		if (a == 0xC510C) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)byte() << (8 * i); return v; }
		return r.count(a) ? r[a] : 0;
	}
	void wr(uint32_t a, uint32_t v)
	{
		r[a] = v;
		if (a == 0xC5104) {
			if (v >> 31) { nak = false; stop(); }                                  // reset
			else if (v & 1u << 27) stop();
			else if (v & 1u << 30) {
				const uint32_t to = v >> 1 & 0x7f;
				nak = r[0xC5100] != 5 || !(to == 0x50 || (to == 0x30 && !oldOne));
				open = !nak;
				if (nak) return;
				if (to == 0x30) { CHECK((v >> 16 & 0x1ff) == 1 && !(v & 1) && v & 1u << 25, "segment write %x", v); seg = r[0xC510C] & 0xff; }
				else at = v >> 8 & 0xff;
			}
		}
		if (a == 0xE4110 && v >> 31) aux();
	}
	void aux()
	{
		uint8_t b[20], out[20] = {};
		for (int i = 0; i < 20; i++) b[i] = (uint8_t)(r[0xE4114 + (uint32_t)(i & ~3)] >> (24 - 8 * (i & 3)));
		const uint32_t cmd = b[0] >> 4, to = (b[0] & 15u) << 16 | b[1] << 8 | b[2], n = b[3] + 1u;
		uint32_t got = 1;
		if (cmd == 9) { for (uint32_t i = 0; i < n; i++) out[1 + i] = to + i < 16 ? dpcd[to + i] : 0; got = n + 1; }
		else if (cmd < 8 && !(to == 0x50 || (to == 0x30 && !oldOne))) out[0] = 0x40;
		else if (cmd < 8 && !(cmd & 1)) (to == 0x30 ? seg : at) = b[4];
		else if (cmd < 8) { for (uint32_t i = 0; i < n; i++) out[1 + i] = byte(); got = n + 1; }
		if (cmd < 8 && !(cmd & 4)) stop();
		for (uint32_t i = 0; i < 20; i += 4) r[0xE4114 + i] = (uint32_t)out[i] << 24 | out[i + 1] << 16 | out[i + 2] << 8 | out[i + 3];
		r[0xE4110] = (r[0xE4110] & ~(1u << 31 | 0x1fu << 20 | 1u << 28 | 1u << 25)) | 1u << 30 | got << 20;
	}
};

static void quiet(void *, const char *, ...) {}

static IDisp chip(Wire *w, IDGen gen, IDLink link, uint32_t cdclk = 540000)
{
	IDisp d = {};
	d.io.ctx = w;
	d.io.rd = [](void *c, uint32_t a) { return ((Wire *)c)->rd(a); };
	d.io.wr = [](void *c, uint32_t a, uint32_t v) { ((Wire *)c)->wr(a, v); };
	d.io.delay = [](void *c, uint32_t us) { ((Wire *)c)->us += us; };
	d.io.log = quiet;
	d.gen = gen;
	d.link = link;
	d.ddi = 1;
	d.cdclkKHz = cdclk;
	return d;
}

static uint32_t list(const uint8_t *e, uint32_t len, FBMode *m)
{
	static IDEdidWork w;
	return idEdidModes(e, len, m, 128, &w);
}

static const FBMode *find(const FBMode *m, uint32_t n, uint32_t w, uint32_t h, uint32_t mHz)
{
	for (uint32_t i = 0; i < n; i++) {
		const int off = (int)m[i].refreshMilliHz() - (int)mHz;
		if (m[i].hActive == w && m[i].vActive == h && abs(off) <= 20) return &m[i];
	}
	return nullptr;
}

// what is set, from the chip's own numbers: the PLL's dividers (2700 MHz reference), or the link's M and N; over the totals
static double setHz(const IDState &s, bool dp)
{
	const double total = ((s.htotal >> 16) + 1.0) * ((s.vtotal >> 16) + 1.0);
	if (dp) return (double)s.linkM / s.linkN * s.rateKHz * 1000 / total;
	return 2700e6 * 2 * (s.pll >> 16 & 0xff) / ((s.pll >> 8 & 0x3f) * (double)(s.pll & 0xff)) / 10 / total;
}

// 3 extensions: TV codes, a DisplayID block with 1440p at 165, one with 1080p at 239.76
static void fourBlocks(EB *e)
{
	ebBase(e, 7);
	ebBaseDtd(e, 241500, 2560, 48, 32, 160, 1440, 3, 5, 41, 0x1a);
	const uint8_t cta[] = {0x43, 16, 63, 4, 0x67, 3, 12, 0, 0x10, 0, 0x80, 60};
	ebCta(e, cta, sizeof cta);
	uint8_t t[20];
	ebDidStart(e, 0x20);
	ebT7(t, 1, 645000, 2560, 48, 32, 160, 1440, 3, 5, 0x55, 0); t[3] = 0; ebDid(e, 0x22, 0, t, 20);
	ebDidEnd(e);
	ebDidStart(e, 0x20);
	ebT7(t, 1, 533250, 3840, 48, 32, 160, 2160, 3, 5, 62, 0); ebDid(e, 0x22, 0, t, 20);
	ebDidEnd(e);
	ebDone(e);
}

static void testRead()
{
	EB e;
	fourBlocks(&e);
	for (IDLink link : {kIDHDMI, kIDDP}) {
		FBMode m[128];
		Wire w;
		w.e = e.b; w.len = 512;
		IDisp d = chip(&w, kIDHaswell, link);
		CHECK(idReadSink(&d) && d.sink.edidLen == 512 && !memcmp(d.sink.edid, e.b, 512), "link %d: %u bytes", link, d.sink.edidLen);
		CHECK(w.reads[0] == 1 && w.reads[1] == 1 && w.reads[2] == 1 && w.reads[3] == 1, "each block once");
		uint32_t n = list(d.sink.edid, d.sink.edidLen, m);
		CHECK(find(m, n, 3840, 2160, 59997) && find(m, n, 2560, 1440, 59951) && find(m, n, 1920, 1080, 120000) && find(m, n, 1920, 1080, 119880), "%u modes", n);
		CHECK(d.sink.hdmi && d.sink.maxTMDSkHz == 300000, "%u", d.sink.maxTMDSkHz);

		// a byte falls over twice, the third read is good
		w.spoil = 3; w.spoilTimes = 2;
		CHECK(idReadSink(&d) && d.sink.edidLen == 512 && !memcmp(d.sink.edid, e.b, 512), "%u", d.sink.edidLen);
		// for good: what is before it counts, and nothing of it stays
		w.spoil = 2; w.spoilTimes = 1000;
		CHECK(idReadSink(&d) && d.sink.edidLen == 256, "%u", d.sink.edidLen);
		for (int i = 256; i < 512; i++) CHECK(!d.sink.edid[i], "rubbish at %d", i);
		n = list(d.sink.edid, d.sink.edidLen, m);
		CHECK(!find(m, n, 3840, 2160, 59997) && find(m, n, 2560, 1440, 59951), "%u modes", n);
		w.spoil = 0;
		CHECK(!idReadSink(&d) && !d.sink.edidLen, "a base block that is never right");
		w.spoil = 99;
		// a monitor without a segment pointer
		w.oldOne = true;
		CHECK(idReadSink(&d) && d.sink.edidLen == 256, "%u", d.sink.edidLen);
		w.oldOne = false;
		// one that promises 255 more
		EB x = e;
		x.b[126] = 255; ebSum(x.b);
		w.e = x.b;
		w.us = 0;
		CHECK(idReadSink(&d) && d.sink.edidLen == 512 && w.us < 5e6, "%u bytes, %.0f us", d.sink.edidLen, w.us);
		// HDMI Forum's count: the base block says one more, the first extension says three
		x = e;
		x.b[126] = 1; ebSum(x.b);
		uint8_t *c = x.b + 128;
		memmove(c + 7, c + 4, 100); c[4] = 0xe2; c[5] = 0x78; c[6] = 3; c[2] = (uint8_t)(c[2] + 3); ebSum(c);
		CHECK(idReadSink(&d) && d.sink.edidLen == 512, "%u", d.sink.edidLen);
		n = list(d.sink.edid, d.sink.edidLen, m);
		CHECK(find(m, n, 3840, 2160, 59997), "%u modes", n);
	}
}

// both rates of every pair are listed and set as what they are
static void testRates()
{
	EB e;
	ebBase(&e, 1);
	ebBaseDtd(&e, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, 0x1e);
	const uint8_t cta[] = {0x47, 16, 4, 32, 34, 63, 3, 95, 0x67, 3, 12, 0, 0x10, 0, 0x80, 60};
	ebCta(&e, cta, sizeof cta);
	ebDone(&e);
	FBMode m[128];
	const uint32_t n = list(e.b, 256, m);
	static const struct { uint32_t w, h; double hz; } want[] = {
		{1920, 1080, 60}, {1920, 1080, 60 / 1.001}, {1920, 1080, 24}, {1920, 1080, 24 / 1.001}, {1920, 1080, 30}, {1920, 1080, 30 / 1.001},
		{1920, 1080, 120}, {1920, 1080, 120 / 1.001}, {1280, 720, 60}, {1280, 720, 60 / 1.001}, {720, 480, 60 / 1.001}, {720, 480, 60},
		{3840, 2160, 30}, {3840, 2160, 30 / 1.001},
	};
	for (IDLink link : {kIDHDMI, kIDDP}) for (IDGen gen : {kIDHaswell, kIDGen9}) {
		Wire w;
		w.e = e.b; w.len = 256;
		IDisp d = chip(&w, kIDHaswell, link);
		CHECK(idReadSink(&d), "sink");
		d.gen = gen;
		d.lanesKeep = 0;
		d.pipes = 1;
		for (auto &x : want) {
			const FBMode *f = find(m, n, x.w, x.h, (uint32_t)(x.hz * 1000));
			CHECK(f && fabs(f->refreshMilliHz() / 1000.0 - x.hz) < 0.003, "%ux%u at %.3f isn't listed", x.w, x.h, x.hz);
			CHECK(idModeOK(&d, *f), "%ux%u at %.3f refused", x.w, x.h, x.hz);
			if (gen == kIDGen9) continue;                  // its dividers: idisp_gen9_test.cpp
			IDState st;
			CHECK(idCompute(&d, *f, IDSurface{0x8000000, (x.w * 4 + 63) & ~63u}, &st), "%ux%u at %.3f", x.w, x.h, x.hz);
			CHECK(fabs(setHz(st, link == kIDDP) - x.hz) < 0.02, "%ux%u at %.3f is set at %.3f", x.w, x.h, x.hz, setHz(st, link == kIDDP));
		}
	}
	// the clocks PC monitors use besides
	for (uint32_t k : {106500u, 119000u, 154000u, 193250u, 241500u, 241700u, 245250u, 262750u, 285500u}) {
		IDPll p, i915;
		CHECK(idHswWrpll(k * 1000, &p, 333) && idHswWrpll(k * 1000, &i915), "%u", k);
		CHECK(abs((int)p.kHz - (int)k) * 1000.0 / k <= 0.333, "%u becomes %u", k, p.kHz);
		Wire w;
		w.e = e.b; w.len = 256;
		IDisp d = chip(&w, kIDHaswell, kIDHDMI);
		CHECK(idReadSink(&d), "sink");
		FBMode f = *find(m, n, 1920, 1080, 60000);        // the same through a mode: its rate is what the budget comes from
		f.pclkKHz = k;
		IDState st;
		CHECK(idCompute(&d, f, IDSurface{0x8000000, 7680}, &st), "%u", k);
		const double hz = k * 1e3 / (f.hActive + f.hBlank) / (f.vActive + f.vBlank);
		CHECK(fabs(setHz(st, false) / hz - 1) < 340e-6, "%u: %.3f is set at %.3f", k, hz, setHz(st, false));
	}
	CHECK(idVic(*find(m, n, 1920, 1080, 59940)) == 16 && idVic(*find(m, n, 1920, 1080, 23976)) == 32 && idVic(*find(m, n, 1920, 1080, 120000)) == 63, "codes");
	CHECK(idVic(*find(m, n, 3840, 2160, 30000)) == 95, "%u", idVic(*find(m, n, 3840, 2160, 30000)));
}

static FBMode timing(uint32_t kHz, uint32_t h, uint32_t hb, uint32_t v, uint32_t vb)
{
	FBMode m = {};
	m.srcW = m.hActive = (uint16_t)h; m.srcH = m.vActive = (uint16_t)v;
	m.pclkKHz = kHz;
	m.hBlank = (uint16_t)hb; m.hSyncOff = 8; m.hSyncW = 16;
	m.vBlank = (uint16_t)vb; m.vSyncOff = 1; m.vSyncW = 3;
	return m;
}

static void testLimits()
{
	Wire w;
	const FBMode uhd = timing(533250, 3840, 160, 2160, 62), uhd594 = timing(594000, 3840, 560, 2160, 90), uhd30 = timing(297000, 3840, 560, 2160, 90);
	for (IDGen gen : {kIDHaswell, kIDGen9}) {
		IDisp d = chip(&w, gen, kIDDP);
		d.sink.dpcd[1] = 0x14; d.sink.dpcd[2] = 0x84;            // 4 lanes at 5.4 GHz
		CHECK(idModeOK(&d, uhd), "4K60 over DisplayPort");
		CHECK(!idModeOK(&d, uhd594), "more than the display clock");
		d.cdclkKHz = 450000;
		CHECK(!idModeOK(&d, uhd) && idModeOK(&d, uhd30), "4K60 at 450 MHz");
		d.cdclkKHz = 675000;
		CHECK(idModeOK(&d, uhd594) , "594 MHz at 675");
		d.sink.dpcd[1] = 0x0a;                                 // 4 lanes at 2.7 GHz: 360 MHz
		CHECK(!idModeOK(&d, uhd) && idModeOK(&d, uhd30), "over the slow link");
		d.link = kIDHDMI;
		d.sink.hdmi = true;
		d.sink.maxTMDSkHz = 600000;
		CHECK(!idModeOK(&d, uhd) && !idModeOK(&d, uhd594) && idModeOK(&d, uhd30), "HDMI ends at 300 MHz on this chip");
		d.sink.maxTMDSkHz = 165000;
		CHECK(!idModeOK(&d, uhd30) && idModeOK(&d, timing(162000, 1600, 560, 1200, 50)) && !idModeOK(&d, timing(165010, 1600, 560, 1200, 50)), "a DVI cable");
		// sizes
		d.sink.maxTMDSkHz = 300000;
		CHECK(idModeOK(&d, timing(200000, 5120, 160, 1440, 41)) == (gen == kIDGen9), "5120 wide");
		CHECK(idModeOK(&d, timing(200000, 4096, 160, 1440, 41)) && !idModeOK(&d, timing(200000, 5128, 160, 1440, 41)), "wide");
		CHECK(idModeOK(&d, timing(200000, 1440, 160, 4096, 41)) && !idModeOK(&d, timing(200000, 1440, 160, 4097, 41)), "high");
		CHECK(!idModeOK(&d, timing(200000, 4096, 4100, 1440, 41)) && !idModeOK(&d, timing(200000, 1920, 24, 1080, 41)) && !idModeOK(&d, timing(200000, 1920, 160, 1080, 4)), "blanks");
		// scaled: 4096 pixels a line are the most, going in and coming out
		FBMode sc = uhd30;
		sc.srcW = 3360; sc.srcH = 1890;
		CHECK(idModeOK(&d, sc), "scaled up to 4K");
		sc = timing(200000, 4096, 160, 1440, 41);
		sc.srcW = 3584; sc.srcH = 1260;
		CHECK(idModeOK(&d, sc), "scaled up to 4096");
		sc = timing(200000, 5120, 160, 1440, 41);
		sc.srcW = 3840; sc.srcH = 1080;
		CHECK(!idModeOK(&d, sc), "scaled up to 5120");
		FBMode x = timing(148500, 1920, 280, 1080, 45);
		x.hSyncOff = 0;
		CHECK(!idModeOK(&d, x), "a sync pulse that begins with the blank");
	}
	// Haswell: the FIFO holds 4K60, with the Dell's latencies
	static const uint16_t lat[5] = {20, 25, 130, 240, 800};
	for (bool cursor : {false, true}) {
		IDWm wm;
		idHswWatermarks(533250, 4000, 3840, lat, cursor, &wm);
		CHECK(wm.pipe >> 16 <= 127 && (wm.pipe >> 16) * 64 >= 533250ull * 4 * 20 / 10000, "%x", wm.pipe);
	}
	// codes above 64 only to a monitor that knows them, HDMI 1.4's four 4K ones never here
	IDSink s = {};
	CHECK(idAviVic(s, 16) == 16 && idAviVic(s, 64) == 64 && !idAviVic(s, 97) && !idAviVic(s, 95) && !idAviVic(s, 98), "HDMI 1.4");
	s.hdmi2 = true;
	CHECK(idAviVic(s, 97) == 97 && !idAviVic(s, 95) && !idAviVic(s, 93) && idAviVic(s, 99) == 99, "HDMI 2.0");
}

static void testSink()
{
	static const struct { uint8_t d[24]; int n; uint32_t max; bool hdmi, hdmi2, range; } t[] = {
		{{0x41, 16}, 2, 165000, false, false, false},                                                      // not HDMI
		{{0x41, 16, 0x65, 3, 12, 0, 0x10, 0}, 8, 300000, true, false, false},                              // HDMI, no limit named
		{{0x41, 16, 0x67, 3, 12, 0, 0x10, 0, 0x80, 45}, 10, 225000, true, false, false},
		{{0x41, 16, 0x67, 3, 12, 0, 0x10, 0, 0x80, 60, 0x67, 0xd8, 0x5d, 0xc4, 1, 120, 0, 0}, 18, 600000, true, true, false},
		{{0x41, 16, 0xe2, 0, 0x40}, 5, 165000, false, false, true},
	};
	for (auto &x : t) for (int behind = 0; behind < 2; behind++) {          // the TV block first, or behind another
		EB e;
		ebBase(&e, 3);
		if (behind) { ebDidStart(&e, 0x20); ebDidEnd(&e); }
		ebCta(&e, x.d, x.n);
		ebDone(&e);
		IDSink s = {};
		s.edidLen = 128u * (uint32_t)e.blocks;
		memcpy(s.edid, e.b, s.edidLen);
		idEdidSink(&s);
		CHECK(s.maxTMDSkHz == x.max && s.hdmi == x.hdmi && s.hdmi2 == x.hdmi2 && s.fullRangeSel == x.range, "case %d: %u %d %d %d", (int)(&x - t), s.maxTMDSkHz, s.hdmi, s.hdmi2, s.fullRangeSel);
	}
	// a data block that says it is longer than the TV block: what is behind belongs to the next one
	{
		EB x;
		ebBase(&x, 5);
		uint8_t fill[122];
		int n = 0;
		while (n < 122) { const int k = 122 - n > 32 ? 32 : 122 - n; fill[n] = (uint8_t)(0x80 | (k - 1)); memset(fill + n + 1, 0, (size_t)k - 1); n += k; }
		ebCta(&x, fill, 122);
		uint8_t *b = x.b + 128;
		b[2] = 127;
		b[126] = 0xe2;
		for (int v = 0; v < 256; v++) { b[5] = (uint8_t)v; if (!(uint8_t)std::accumulate(b, b + 127, 0)) break; }   // its sum is 0
		b[127] = 0;
		IDSink s = {};
		s.edidLen = 384;
		memcpy(s.edid, x.b, 256);
		s.edid[256] = 0x40;
		idEdidSink(&s);
		CHECK(!s.fullRangeSel, "read past the block");
	}
	// 4:2:0 only: neither chip sends it
	EB e;
	ebBase(&e, 4);
	const uint8_t c[] = {0x41, 16, 0xe2, 14, 97, 0x67, 3, 12, 0, 0x10, 0, 0x80, 60};
	ebCta(&e, c, sizeof c);
	ebDone(&e);
	FBMode m[128];
	const uint32_t n = list(e.b, 256, m);
	CHECK(n && !find(m, n, 3840, 2160, 60000) && find(m, n, 1920, 1080, 60000), "%u", n);
}

// cut short, spoiled, absurd: no crash, no endless loop, and nothing out of the limits gets through to a register
static void testBroken()
{
	static uint8_t seed[2][512];
	EB e;
	fourBlocks(&e);
	memcpy(seed[0], e.b, 512);
	ebBase(&e, 1);
	const uint8_t c[] = {0x43, 97, 95, 16, 0x67, 3, 12, 0, 0x10, 0, 0x80, 60, 0xe2, 0, 0x40};
	ebCta(&e, c, sizeof c); ebCtaDtd(&e, 594000, 3840, 176, 88, 560, 2160, 8, 10, 90); ebDone(&e);
	memcpy(seed[1], e.b, 512);
	uint32_t taken = 0, rnd = 1;
	auto r = [&] { rnd = rnd * 1103515245 + 12345; return rnd >> 8; };
	for (int i = 0; i < 60000; i++) {
		uint8_t *b = (uint8_t *)malloc(512);                 // on the heap: the sanitizer sees a byte too far
		memcpy(b, seed[i & 1], 512);
		for (uint32_t k = r() % 6; k; k--) b[8 + r() % 504] = (uint8_t)r();
		if (i % 7) for (int k = 0; k < 4; k++) ebSum(b + 128 * k);
		const uint32_t len = i % 5 ? 512 : r() % 513;
		uint8_t *cut = (uint8_t *)malloc(len ? len : 1);
		memcpy(cut, b, len);
		FBMode m[128];
		uint32_t w, h;
		const uint32_t n = list(cut, len, m);
		CHECK(n <= 128, "%u", n);
		idEdidFirst(cut, len, &w, &h);
		if (len >= 128) {
			IDSink s = {};
			memcpy(s.edid, cut, len);
			s.edidLen = len / 128 * 128;
			idEdidSink(&s);
			CHECK(s.maxTMDSkHz >= 25000 || n, "%u", s.maxTMDSkHz);
			Wire wi;
			IDisp d = chip(&wi, i & 2 ? kIDHaswell : kIDGen9, i & 4 ? kIDDP : kIDHDMI);
			d.sink = s;
			d.sink.dpcd[1] = 0x14; d.sink.dpcd[2] = 4;
			for (uint32_t k = 0; k < n; k++) {
				if (!idModeOK(&d, m[k])) continue;
				taken++;
				idVic(m[k]);
				CHECK(m[k].pclkKHz <= (d.link == kIDDP ? 540000u : 300000u) && m[k].hActive + m[k].hBlank <= 8192 && m[k].refreshMilliHz() > 0, "%u", m[k].pclkKHz);
				IDState st;
				if (d.gen == kIDHaswell) CHECK(idCompute(&d, m[k], IDSurface{0x8000000, (m[k].srcW * 4u + 63) & ~63u}, &st), "%ux%u %u", m[k].hActive, m[k].vActive, m[k].pclkKHz);
			}
		}
		free(cut);
		free(b);
	}
	CHECK(taken > 10000, "%u", taken);
}

static void show(const char *name)
{
	uint8_t b[512] = {};
	FILE *f = fopen(name, "rb");
	CHECK(f, "%s", name);
	const uint32_t len = (uint32_t)fread(b, 1, sizeof b, f);
	fclose(f);
	FBMode m[128];
	const uint32_t n = list(b, len, m);
	IDSink s = {};
	memcpy(s.edid, b, len);
	s.edidLen = len;
	idEdidSink(&s);
	printf("%u bytes, %u modes, HDMI %d, %u kHz. h: Haswell, g: Gen9, at 540 MHz; first HDMI, then DisplayPort\n", len, n, s.hdmi, s.maxTMDSkHz);
	for (uint32_t i = 0; i < n; i++) {
		char ok[5] = "----";
		for (int k = 0; k < 4; k++) {
			Wire w;
			IDisp d = chip(&w, k & 1 ? kIDGen9 : kIDHaswell, k & 2 ? kIDDP : kIDHDMI);
			d.sink = s;
			d.sink.dpcd[1] = 0x14; d.sink.dpcd[2] = 4;
			if (idModeOK(&d, m[i])) ok[k] = k & 1 ? 'g' : 'h';
		}
		printf("%5ux%-5u %8.3f Hz %7u kHz  %s\n", m[i].hActive, m[i].vActive, m[i].refreshMilliHz() / 1000.0, m[i].pclkKHz, ok);
	}
}

int main(int argc, char **argv)
{
	if (argc > 1) { for (int i = 1; i < argc; i++) show(argv[i]); return 0; }
	(void)ebStd;                           // the builder this test has no use for
	testRead();
	testRates();
	testLimits();
	testSink();
	testBroken();
	puts("idisp modes: ok");
	return 0;
}
