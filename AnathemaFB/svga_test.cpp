// host test of svga_core.h on a small strict card: it refuses a ring it was not told about, broken pointers, unknown commands and
// rectangles outside the picture, and shows on its "screen" only what was announced
#include "svga_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#define CHECK(c) do { if (!(c)) { printf("svga_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)

struct Card {
	uint32_t reg[128] = {};
	std::vector<uint32_t> ring, vram, screen, cur;
	volatile uint32_t *fifo; uint32_t fifoBytes, pad = 0, cmds = 0, syncs = 0, hot[2] = {};
	bool stuck = false, traces = true;
	explicit Card(uint32_t kb = 64) : ring(kb * 256), vram(4 << 20), screen(4 << 20)
	{
		fifo = ring.data(); fifoBytes = kb * 1024;
		reg[kSvgaRegID] = 0x90000000; reg[kSvgaRegMaxWidth] = 2560; reg[kSvgaRegMaxHeight] = 1600; reg[kSvgaRegVramSize] = 16 << 20;
		reg[kSvgaRegCaps] = kSvgaCapAlphaCursor | kSvgaCapExtendedFifo | kSvgaCapTraces; reg[kSvgaRegMemSize] = fifoBytes; reg[kSvgaRegMemRegs] = 293;
	}
	void barrier() {} void wait() {}
	uint32_t rd(uint32_t r) { CHECK(r < 128); if (r == kSvgaRegStride) return (reg[kSvgaRegWidth] + pad) * 4; return reg[r]; }
	void wr(uint32_t r, uint32_t v)
	{
		CHECK(r < 128);
		if (r == kSvgaRegID && v != kSvgaID2) return;
		if (r == kSvgaRegWidth || r == kSvgaRegHeight) CHECK(!reg[kSvgaRegConfigDone]);
		if (r == kSvgaRegConfigDone && v) {
			CHECK(reg[kSvgaRegEnable] && ring[0] >= 293 * 4 && ring[1] <= fifoBytes && ring[0] < ring[1] && ring[2] == ring[0] && ring[3] == ring[0]);
		}
		if (r == kSvgaRegTraces) traces = v;
		if (r == kSvgaRegSync) { syncs++; reg[kSvgaRegBusy] = stuck; if (!stuck) run(); return; }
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
				for (uint32_t r = y; r < y + h; r++) memcpy(&screen[r * W + x], &vram[r * (W + pad) + x], w * 4);
			} else {
				CHECK(c == kSvgaCmdAlphaCursor && take() == 0);
				hot[0] = take(); hot[1] = take(); uint32_t w = take(), h = take();
				CHECK(w <= 64 && h <= 64); cur.clear(); for (uint32_t i = 0; i < w * h; i++) cur.push_back(take());
			}
		}
	}
};

int main()
{
	{ Card c; SvgaCore<Card> s(c); CHECK(!s.update({0, 0, 1, 1})); CHECK(s.probe()); CHECK(!s.setMode(4096, 2160)); CHECK(!s.setMode(0, 0));
	  c.reg[kSvgaRegVramSize] = 4 << 20; CHECK(s.probe() && !s.setMode(1920, 1080)); }
	{ Card c; c.pad = -8u; SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }   // rows shorter than the picture
	{ Card c(16); SvgaCore<Card> s(c); CHECK(s.probe() && !s.setMode(800, 600)); }            // ring too small
	{ Card c; c.stuck = true; SvgaCore<Card> s(c); CHECK(s.probe() && s.setMode(800, 600)); bool ok = true; int n = 0;
	  while (ok && n < 100000) { ok = s.update({0, 0, 1, 1}); n++; } CHECK(!ok && n == (65536 - 4096) / 20 + 0 + ((65536 - 4096) % 20 != 0)); }   // a card that stands still: refused, no endless loop
	srand(1);
	for (uint32_t pad : {0u, 13u}) {
		Card c; c.pad = pad; SvgaCore<Card> s(c); CHECK(s.probe());
		for (auto m : {SvgaRect{0, 0, 800, 600}, SvgaRect{0, 0, 1366, 768}, SvgaRect{0, 0, 1920, 1080}, SvgaRect{0, 0, 800, 600}}) {
			CHECK(s.setMode(m.w, m.h) && !c.traces && s.stride == (m.w + pad) * 4);
			std::vector<uint32_t> shadow(m.w * m.h, 0xdeadbeef); SvgaRect r[8]; uint64_t sent = 0;
			for (int f = 0; f < 400; f++) {
				for (int k = rand() % 12; k--;) {
					uint32_t x = rand() % m.w, y = rand() % m.h, w = 1 + rand() % 40, h = 1 + rand() % 40, v = rand();
					for (uint32_t j = y; j < y + h && j < m.h; j++) for (uint32_t i = x; i < x + w && i < m.w; i++) c.vram[j * (m.w + pad) + i] = v + i;
				}
				uint32_t n = svgaChanged((uint8_t *)c.vram.data(), s.stride, shadow.data(), m.w, m.h, r, 8); CHECK(n <= 8);
				for (uint32_t i = 0; i < n; i++) { CHECK(s.update(r[i])); if (f) sent += r[i].w * r[i].h; }
				if (f % 50 == 7) { std::vector<uint32_t> p(64 * 64); for (auto &v : p) v = rand(); CHECK(s.cursor(p.data(), 64, 64, 3, 5)); s.kick(); CHECK(c.cur == p && c.hot[0] == 3 && c.hot[1] == 5); }
				if (f % 3 == 0) { s.kick(); for (uint32_t y = 0; y < m.h; y++) CHECK(!memcmp(&c.screen[y * m.w], &c.vram[y * (m.w + pad)], m.w * 4)); }
			}
			CHECK(svgaChanged((uint8_t *)c.vram.data(), s.stride, shadow.data(), m.w, m.h, r, 8) == 0);
			CHECK(sent < 400ull * m.w * m.h / 2);
		}
		uint32_t px[1] = {1}; CHECK(!s.cursor(px, 65, 1, 0, 0) && !s.cursor(px, 1, 1, 1, 0) && !s.update({799, 0, 2, 1}));
		s.off(); CHECK(!s.update({0, 0, 1, 1}) && !c.reg[kSvgaRegEnable]);
	}
	printf("svga: ok\n");
}
