// host test of svga_core.h on a small strict card: it refuses a ring it was not told about, broken pointers, unknown commands and
// rectangles outside the picture, and shows on its "screen" only what was announced
#include "edid_make.h"
#include "svga_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <vector>
#define CHECK(c) do { if (!(c)) { printf("svga_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)

struct Card {
	uint32_t reg[128] = {};
	std::vector<uint32_t> ring, vram, screen, cur;
	volatile uint32_t *fifo; uint32_t fifoBytes, pad = 0, lock = 0, cmds = 0, syncs = 0, hot[2] = {};
	bool stuck = false, lazy = false, stubborn = false, traces = true;
	explicit Card(uint32_t kb = 64) : ring(kb * 256), vram(4 << 20), screen(4 << 20)
	{
		fifo = ring.data(); fifoBytes = kb * 1024;
		reg[kSvgaRegID] = 0x90000000; reg[kSvgaRegMaxWidth] = 2560; reg[kSvgaRegMaxHeight] = 1600; reg[kSvgaRegVramSize] = 16 << 20;
		reg[kSvgaRegCaps] = 0x200 | 0x8000 | 0x20000 | 0x200000; reg[kSvgaRegMemSize] = fifoBytes; reg[kSvgaRegMemRegs] = 293;
	}
	uint32_t waits = 0; bool gone = false;
	void barrier() {} void wait() { waits++; }
	uint32_t rd(uint32_t r) { CHECK(r < 128); if (gone) return ~0u; if (r == 12) return lock ? lock : (reg[kSvgaRegWidth] + pad) * 4; return reg[r]; }
	void wr(uint32_t r, uint32_t v)
	{
		CHECK(r < 128);
		if (r == 32) { CHECK(reg[kSvgaRegCaps] & 0x20000); lock = v; }
		if (r == 45) CHECK(reg[kSvgaRegCaps] & 0x200000);
		if (r == kSvgaRegID && v != kSvgaID2) return;
		if (r == kSvgaRegWidth || r == kSvgaRegHeight) CHECK(!reg[kSvgaRegConfigDone]);
		if (r == kSvgaRegConfigDone && v) {
			CHECK(reg[kSvgaRegEnable] && ring[0] >= 293 * 4 && ring[1] <= fifoBytes && ring[0] < ring[1] && ring[2] == ring[0] && ring[3] == ring[0]);
		}
		if (r == kSvgaRegTraces) traces = v;
		if (r == kSvgaRegSync) { syncs++; reg[kSvgaRegBusy] = stuck; if (!stuck && !lazy) run(); return; }
		if (stubborn && r == 2) return;
		reg[r] = v;
	}
	uint32_t take() { CHECK(ring[3] != ring[2]); uint32_t v = ring[ring[3] / 4]; ring[3] += 4; if (ring[3] == ring[1]) ring[3] = ring[0]; return v; }
	void run()
	{
		if (!reg[kSvgaRegConfigDone]) return;
		CHECK(ring[2] >= ring[0] && ring[2] < ring[1] && !(ring[2] & 3));
		while (ring[3] != ring[2]) {
			const uint32_t c = take(); cmds++;
			if (c == kSvgaCmdUpdate) {
				uint32_t x = take(), y = take(), w = take(), h = take(), W = reg[kSvgaRegWidth];
				CHECK(w && h && x + w <= W && y + h <= reg[kSvgaRegHeight]);
				for (uint32_t r = y; r < y + h; r++) memcpy(&screen[r * W + x], &vram[r * W + x], w * 4);
			} else {
				CHECK(c == kSvgaCmdAlphaCursor && take() == 0);
				hot[0] = take(); hot[1] = take(); uint32_t w = take(), h = take();
				CHECK(w <= 64 && h <= 64); cur.clear(); for (uint32_t i = 0; i < w * h; i++) cur.push_back(take());
			}
		}
	}
};

// Every register read may be a random or an extreme number, and the ring's stop pointer jumps. The ring is guarded on both sides.
struct Liar {
	std::vector<uint32_t> mem; volatile uint32_t *fifo; uint32_t fifoBytes; uint32_t w = 0, h = 0, honest;
	explicit Liar(uint32_t words) : mem(words + 128, 0x5a5a5a5a), fifo(mem.data() + 64), fifoBytes(words * 4), honest(rand()) {}
	static uint32_t odd() { static const uint32_t v[] = {0, 1, 3, 4, 16, 4096, 65536, 0x7fffffff, 0x80000000, 0xfffffffc, 0xffffffff}; return rand() % 2 ? v[rand() % 11] : (uint32_t)rand() * 3; }
	void barrier() { if (!(rand() % 8)) fifo[3] = odd(); }
	void wait() {}
	void wr(uint32_t r, uint32_t v) { if (r == 2) w = v; if (r == 3) h = v; }
	uint32_t rd(uint32_t r)
	{
		if (r == 22) return rand() % 100 == 0;
		if (!(honest >> (r % 31) & 1) && rand() % 3 == 0) return odd();
		switch (r) { case 0: return kSvgaID2; case 2: return w; case 3: return h; case 4: case 5: return 4096; case 12: return w * 4; case 14: return 0;
		case 15: return 16 << 20; case 17: return 0x228200; case 19: return fifoBytes; case 30: return 293; } return 0;
	}
	static void run()
	{
		uint32_t took = 0, sent = 0;
		for (int i = 0; i < 20000; i++) {
			Liar c(rand() % 2 ? 16384 : 9400); SvgaCore<Liar> s(c);
			if (!s.probe()) continue;
			const uint64_t vram = s.vram = s.vram < 16u << 20 ? s.vram : 16u << 20;     // as the driver does: never more than the BAR
			if (!s.setMode(rand() % 4 ? 640 + rand() % 2000 : odd(), rand() % 4 ? 480 + rand() % 1200 : odd())) { CHECK(!s.up && !s.update({0, 0, 1, 1})); continue; }
			took++;
			CHECK(s.width >= 640 && s.width <= 16384 && s.height >= 480 && s.height <= 16384 && s.stride == s.width * 4 && (uint64_t)s.stride * s.height <= vram);
			CHECK(s.min >= 16 && s.max <= c.fifoBytes && s.min < s.max && !(s.min & 3) && !(s.max & 3));
			for (int k = 0; k < 200; k++) {
				SvgaRect q = {odd() % 3000, odd() % 3000, odd(), odd()}; if (rand() % 2) { q.w %= 900; q.h %= 900; }
				bool in = q.w && q.h && (uint64_t)q.x + q.w <= s.width && (uint64_t)q.y + q.h <= s.height, ok = s.update(q);
				CHECK(!ok || in); sent += ok;
				if (rand() % 3 == 0) c.fifo[3] = odd(); else if (rand() % 3) c.fifo[3] = c.fifo[2];
			}
			for (int k = 0; k < 64; k++) CHECK(c.mem[k] == 0x5a5a5a5a && c.mem[c.mem.size() - 1 - k] == 0x5a5a5a5a);
		}
		CHECK(took > 500 && sent > 5000);
		printf("svga: %u lying cards taken, %u commands, none outside\n", took, sent);
	}
};

// The EDID made for a card that has none. The rule macOS applies: millimetres against pixels; 3840x2160 on what it takes for 508 mm = Retina, double size.
static void edidTest(const char *file)
{
	const uint16_t vmware[][2] = {{1440, 900}, {640, 480}, {1920, 1080}, {2560, 1600}, {3440, 1440}, {3840, 2160}};
	FBMode m[8];
	uint8_t e[128];
	for (int round = 0; round < 5000; round++) {
		uint32_t n = round ? 1 + rand() % 8 : 6, w = 0, h = 0;
		for (uint32_t i = 0; i < n; i++) {
			m[i] = FBMode{};
			FBMode &x = m[i];
			x.srcW = x.hActive = round ? 640 + rand() % (i ? 7000 : 3400) : vmware[i][0]; x.srcH = x.vActive = round ? 480 + rand() % (i ? 5000 : 2600) : vmware[i][1];
			x.hBlank = x.srcW / 5; x.hSyncOff = x.srcW / 40; x.hSyncW = x.srcW / 20; x.vBlank = x.srcH / 25 + 3; x.vSyncOff = 3; x.vSyncW = 5;
			x.pclkKHz = (uint64_t)(x.srcW + x.hBlank) * (x.srcH + x.vBlank) * 60 / 1000;
			if (x.srcW > w) w = x.srcW;
			if (x.srcH > h) h = x.srcH;
		}
		memset(e, 0xa5, sizeof(e));
		edidMake(e, m, n);
		if (!round && file) { FILE *f = fopen(file, "wb"); CHECK(f && fwrite(e, 1, 128, f) == 128); fclose(f); }
		uint8_t sum = 0;
		for (uint8_t b : e) sum += b;
		CHECK(!sum && e[0] == 0 && e[1] == 0xff && e[7] == 0 && !e[126]);
		const uint8_t *d = e + 54;
		const bool fits = m[0].pclkKHz / 10 <= 0xffff;
		CHECK(fits == ((d[0] | d[1]) != 0));
		// no mode of the list looks dense, by the size in cm (what macOS shows) and by the one of the timing in mm
		CHECK(w * 2.54 / e[21] < 100 && h * 2.54 / e[22] < 102 && w * 2.54 / e[21] > 80);
		if (!fits) { CHECK(d[3] == 0x10); continue; }
		CHECK(w * 25.4 / (d[12] | (d[14] >> 4) << 8) < 97 && h * 25.4 / (d[13] | (d[14] & 15) << 8) < 97);
		CHECK((d[2] | (d[4] >> 4) << 8) == (int)m[0].srcW && (d[5] | (d[7] >> 4) << 8) == (int)m[0].srcH && (uint32_t)(d[0] | d[1] << 8) == m[0].pclkKHz / 10);
		CHECK((d[3] | (d[4] & 15) << 8) == m[0].hBlank && (d[6] | (d[7] & 15) << 8) == m[0].vBlank && (d[8] | (d[11] >> 6) << 8) == m[0].hSyncOff && (d[9] | ((d[11] >> 4) & 3) << 8) == m[0].hSyncW);
		CHECK(((d[10] >> 4) | ((d[11] >> 2) & 3) << 4) == m[0].vSyncOff && ((d[10] & 15) | (d[11] & 3) << 4) == m[0].vSyncW);
	}
}

int main(int argc, char **argv)
{
	edidTest(argc > 1 ? argv[1] : nullptr);                    // a file name: the EDID for VMware's list goes there (edid-decode --check)
	{ Card c; SvgaCore<Card> s(c); CHECK(!s.update({0, 0, 1, 1})); CHECK(s.probe()); CHECK(!s.setMode(4096, 2160)); CHECK(!s.setMode(0, 0));
	  c.reg[kSvgaRegVramSize] = 4 << 20; CHECK(s.probe() && !s.setMode(1920, 1080)); }
	{ Card c; c.pad = -8u; c.reg[kSvgaRegCaps] &= ~0x20000u; SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }   // rows shorter than the picture
	{ Card c(16); SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }            // ring too small
	{ Card c; c.stuck = true; SvgaCore<Card> s(c); CHECK(s.probe() && s.setMode(800, 600)); bool ok = true; int n = 0;
	  while (ok && n < 100000) { ok = s.update({0, 0, 1, 1}); n++; } CHECK(!ok && n == (65536 - 4096) / 20 + 0 + ((65536 - 4096) % 20 != 0)); }   // a card that stands still: refused, no endless loop
	for (uint32_t next : {0u, 65536u, 0x7ffffffcu, 0xffffffffu, 293 * 4 + 1u}) {      // the ring's own write pointer comes from the card's memory
		Card c; SvgaCore<Card> s(c); CHECK(s.probe() && s.setMode(800, 600)); c.stuck = true;
		c.ring[2] = next; CHECK(!s.update({0, 0, 1, 1}) && c.ring[2] == next); }
	{ Card c; SvgaCore<Card> s(c); CHECK(s.probe() && s.setMode(800, 600)); c.gone = true;      // no card behind the ports: not busy for ever
	  CHECK(!s.drain() && !c.waits); }
	srand(1);
	for (uint32_t pad : {0u, 13u}) {
		Card c; c.pad = pad; SvgaCore<Card> s(c); CHECK(s.probe());
		for (auto m : {SvgaRect{0, 0, 800, 600}, SvgaRect{0, 0, 1366, 768}, SvgaRect{0, 0, 1920, 1080}, SvgaRect{0, 0, 800, 600}}) {
			CHECK(s.setMode(m.w, m.h) && !c.traces && s.stride == m.w * 4);
			std::vector<uint32_t> shadow(m.w * m.h, 0xdeadbeef); SvgaRect r[8]; uint64_t sent = 0;
			for (int f = 0; f < 400; f++) {
				for (int k = rand() % 12; k--;) {
					uint32_t x = rand() % m.w, y = rand() % m.h, w = 1 + rand() % 40, h = 1 + rand() % 40, v = rand();
					for (uint32_t j = y; j < y + h && j < m.h; j++) for (uint32_t i = x; i < x + w && i < m.w; i++) c.vram[j * m.w + i] = v + i;
				}
				uint32_t n = svgaChanged((uint8_t *)c.vram.data(), s.stride, shadow.data(), m.w, m.h, r, 8); CHECK(n <= 8);
				for (uint32_t i = 0; i < n; i++) { CHECK(s.update(r[i])); if (f) sent += r[i].w * r[i].h; }
				if (f % 50 == 7) { std::vector<uint32_t> p(64 * 64); for (auto &v : p) v = rand(); CHECK(s.cursor(p.data(), 64, 64, 3, 5)); s.kick(); CHECK(c.cur == p && c.hot[0] == 3 && c.hot[1] == 5); }
				if (f % 3 == 0) { s.kick(); for (uint32_t y = 0; y < m.h; y++) CHECK(!memcmp(&c.screen[y * m.w], &c.vram[y * m.w], m.w * 4)); }
			}
			CHECK(svgaChanged((uint8_t *)c.vram.data(), s.stride, shadow.data(), m.w, m.h, r, 8) == 0);
			CHECK(sent < 400ull * m.w * m.h / 2);
		}
		uint32_t px[1] = {1}; CHECK(!s.cursor(px, 65, 1, 0, 0) && !s.cursor(px, 1, 1, 1, 0) && !s.update({799, 0, 2, 1}));
		s.off(); CHECK(!s.update({0, 0, 1, 1}) && !c.reg[kSvgaRegEnable]);
	}
	{ Card c; SvgaCore<Card> s(c); CHECK(s.probe() && s.fits(2560, 480) && !s.fits(2561, 480) && !s.fits(640, 1601) && !s.fits(2560, 1639) && !s.fits(639, 480));
	  c.reg[kSvgaRegVramSize] = 4 << 20; CHECK(s.probe() && s.fits(1024, 1024) && !s.fits(1024, 1025));
	  c.reg[kSvgaRegVramSize] = 0xffffffff; c.reg[4] = c.reg[5] = 0xffffffff; CHECK(s.probe() && s.fits(16384, 480) && !s.fits(16385, 480) && !s.fits(640, 16385)); }
	{ std::vector<uint32_t> p(100, 7), q(p);                                       // one changed bit anywhere, any width
	  for (uint32_t w = 1; w < 90; w++) for (uint32_t i = 0; i < w + 3; i++) { q[i + 1] ^= 1u << (i % 32); CHECK(svgaSame(&p[1], &q[1], w) == (i >= w)); q[i + 1] = 7; } }
	{ Card c; c.reg[14] = 4096; SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }                 // a picture that starts elsewhere
	{ Card c; c.stubborn = true; c.reg[2] = 640; SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }  // a size not taken
	{ Card c; c.reg[30] = 0x40000001; SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }             // register words that wrap
	{ Card c; SvgaCore<Card> s(c); CHECK(s.probe() && s.setMode(800, 600)); for (uint32_t bad : {0u, 4092u, 65536u, 0xfffffffcu}) { c.ring[3] = bad; CHECK(!s.update({0, 0, 1, 1})); } }
	{ Card c; c.lazy = true; SvgaCore<Card> s(c); CHECK(s.probe() && s.setMode(800, 600)); int n = 0; alarm(20);
	  while (n < 100000 && s.update({0, 0, 1, 1})) n++;
	  CHECK(n < 4000); alarm(0); }                                // says "done" and takes nothing
	{ // QEMU's card: neither traces nor row length nor an extended ring; its firmware leaves it in VGA mode
	  Card c; c.reg[kSvgaRegCaps] = 0xe3; SvgaCore<Card> s(c);
	  CHECK(s.probe() && !c.reg[kSvgaRegEnable] && s.setMode(1234, 777) && c.reg[kSvgaRegEnable] && !s.watch(true));
	  uint32_t px[1] = {1}; CHECK(!s.cursor(px, 1, 1, 0, 0) && s.update({1233, 776, 1, 1}) && !s.update({1234, 0, 1, 1}) && !s.update({0, 777, 1, 1}));
	  CHECK(!s.update({1, 0, 0xffffffffu, 1}) && !s.update({0, 1, 1, 0xffffffffu}) && !s.update({0, 0, 0, 1})); }
	{ // macOS still draws while the picture is compared: what the card is told must be one picture, not strips of two
	  const uint32_t w = 320, h = 200; long quiet = 0;
	  for (int i = 0; i < 3000; i++) {
		std::vector<uint32_t> old(w * h, 5), next(old), fb, shadow, card;
		const uint32_t x = rand() % 200, y0 = rand() % 100, y1 = y0 + 40 + rand() % 60;       // a window that moved
		for (uint32_t y = y0; y < y1; y++) for (uint32_t c = 0; c < 100; c++) { old[y * w + x + c] = 100 + c; next[y * w + x + 8 + c] = 100 + c; }
		fb = card = shadow = old;
		uint32_t left = y1;                                                            // drawn from below, so each pass has seen the old rows above; 16 rows or more at a time
		auto draw = [&](uint32_t rows) { const uint32_t to = rows + 16 + y0 >= left ? y0 : left - rows; memcpy(&fb[to * w], &next[to * w], (left - to) * w * 4ull); left = to; };
		draw(16 + rand() % 40);
		uint32_t passes = 0, stages = 1 + rand() % 3; SvgaRect r[16];
		const uint32_t n = svgaLook((uint8_t *)fb.data(), w * 4, shadow.data(), w, h, r, 16, [&](uint32_t k) { CHECK(k == ++passes); if (k == stages) draw(h); else if (k < stages) draw(16); });
		for (uint32_t j = 0; j < n; j++) { CHECK(r[j].x + r[j].w <= w && r[j].y + r[j].h <= h); for (uint32_t y = r[j].y; y < r[j].y + r[j].h; y++) memcpy(&card[y * w + r[j].x], &fb[y * w + r[j].x], r[j].w * 4ull); }
		CHECK(left == y0 && shadow == fb && card == fb && passes <= 3);
		quiet += passes == 1;
		CHECK(svgaLook((uint8_t *)fb.data(), w * 4, shadow.data(), w, h, r, 16, [&](uint32_t) { CHECK(!"nothing new, looked at twice"); }) == 0);
	  }
	  CHECK(quiet > 100);
	  std::vector<uint32_t> fb(w * h), shadow(w * h, 1); SvgaRect r[4]; uint32_t passes = 0;       // a program that never stops
	  CHECK(svgaLook((uint8_t *)fb.data(), w * 4, shadow.data(), w, h, r, 4, [&](uint32_t) { passes++; for (auto &v : fb) v++; }) > 0 && passes == 3);
	  SvgaRect o[2]; uint32_t n = 0; for (uint32_t i = 0; i < 5; i++) n = svgaAdd(o, n, 2, { i * 10, i * 10, 2, 2 });   // no room left: the last one grows
	  CHECK(n == 2 && o[0].w == 2 && o[1].x == 10 && o[1].y == 10 && o[1].w == 32 && o[1].h == 32); }
	{ // a display pipe's frame: afterwards card, picture memory and shadow all hold it, and only what differs is written and announced
	  const uint32_t w = 333, h = 201, stride = 350;
	  std::vector<uint32_t> frame(w * h, 9), vram(stride * h, 9), shadow(w * h, 9), card(w * h, 9), band(w * 16);
	  for (int i = 0; i < 2000; i++) {
		const bool with = i % 3;                        // and without a shadow
		const uint32_t bad = i % 7 == 6 ? rand() % h : h, boxes = rand() % 40;
		for (uint32_t b = 0; b < boxes; b++) {
			const uint32_t x = rand() % w, y = rand() % h, bw = 1 + rand() % (w - x), bh = 1 + rand() % (b % 3 ? 3 : h - y);
			for (uint32_t r = y; r < y + bh && r < h; r++) for (uint32_t c = x; c < x + bw; c++) frame[r * w + c] = rand();
		}
		const std::vector<uint32_t> was(vram);
		SvgaRect r[16]; bool whole;
		const uint32_t n = svgaFrame([&](uint32_t y, uint32_t *to) { if (y == bad) return false; memcpy(to, &frame[y * w], w * 4); return true; },
		                             (uint8_t *)vram.data(), stride * 4, with ? shadow.data() : nullptr, w, h, band.data(), r, 16, &whole);
		CHECK(whole == (bad == h) && n <= 16);
		std::vector<bool> told(w * h);
		for (uint32_t j = 0; j < n; j++) { CHECK(r[j].w && r[j].h && r[j].x + r[j].w <= w && r[j].y + r[j].h <= h); for (uint32_t y = r[j].y; y < r[j].y + r[j].h; y++) for (uint32_t x = r[j].x; x < r[j].x + r[j].w; x++) { card[y * w + x] = vram[y * stride + x]; told[y * w + x] = true; } }
		for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < stride; x++) {
			if (x >= w) { CHECK(vram[y * stride + x] == 9); continue; }
			CHECK(vram[y * stride + x] == (y < bad ? frame : was)[y < bad ? y * w + x : y * stride + x] && card[y * w + x] == vram[y * stride + x]);
			if (vram[y * stride + x] != was[y * stride + x]) CHECK(told[y * w + x]);
			if (with) CHECK(shadow[y * w + x] == vram[y * stride + x]);
		}
		if (!with) for (uint32_t y = 0; y < h; y++) memcpy(&shadow[y * w], &vram[y * stride], w * 4);
		if (whole && with) CHECK(svgaFrame([&](uint32_t y, uint32_t *to) { memcpy(to, &frame[y * w], w * 4); return true; }, (uint8_t *)vram.data(), stride * 4, shadow.data(), w, h, band.data(), r, 16, &whole) == 0);
	  } }
	// a card that answers anything: whatever is accepted stays inside the picture memory and the ring
	Liar::run();
	printf("svga: ok\n");
}
