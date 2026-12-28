// host test of shared/colour_table.h: tables of every size and depth, and which of them counts through sleep, fades and programs that die
#include "../colour_table.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef std::vector<uint16_t> T;
static T line(int a, int b, int n = 256, int ch = 3) { T t(ch * n); for (int c = 0; c < ch; c++) for (int i = 0; i < n; i++) t[c * n + i] = (uint16_t)(a + (long)(b - a) * i / (n - 1)); return t; }
static const uint32_t SEC = 1000000;

int main()
{
	static AnaRamp r, q;
	r.identity(); CHECK(!r.active && r.v[0][0] == 0 && r.v[2][1023] == 65535 && !r.black());
	for (int n : {2, 3, 17, 255, 256, 257, 1023, 1024, 4096}) {
		T t = line(0, 65535, n); CHECK(r.set(3, n, 16, t.data()) && !r.active);             // a straight line is one at every length
		t = line(65535, 0, n); CHECK(r.set(3, n, 16, t.data()) && r.active && r.v[0][0] == 65535 && r.v[1][1023] == 0);
		for (int i = 1; i < 1024; i++) CHECK(r.v[0][i] <= r.v[0][i - 1]);
	}
	for (int w : {1, 4, 8, 10, 12}) {                                                    // and at every depth
		const int f = (1 << w) - 1; std::vector<uint8_t> b(3 * 256); T t(3 * 256);
		for (int i = 0; i < 768; i++) { b[i] = (uint8_t)(i % 256 * f / 255); t[i] = (uint16_t)(i % 256 * f / 255); }
		CHECK(r.set(3, 256, w, w > 8 ? (void *)t.data() : b.data()) && r.v[1][0] == 0 && r.v[1][1023] == 65535);
		if (w >= 8) for (int i = 0; i < 1024; i++) CHECK(abs(r.v[1][i] - AnaRamp::plain(i)) <= 65535 / f + 1);
	}
	{ T t = line(0, 32768, 256, 1); CHECK(r.set(1, 256, 16, t.data()) && r.v[0][1023] == 32768 && r.v[2][1023] == 32768 && r.v[1][512] == r.v[2][512]); }   // one row for all
	{ T t(768); for (int i = 0; i < 256; i++) { t[i] = 65535; t[256 + i] = 1; t[512 + i] = 30000; } CHECK(r.set(3, 256, 16, t.data()) && r.v[0][9] == 65535 && r.v[1][9] == 1 && r.v[2][9] == 30000); }
	{ T t = line(0, 65535); t[128] += 200; CHECK(r.set(3, 256, 16, t.data()) && r.active); }   // under one step of 8 bits, but one of 10
	{ T t = line(0, 1023); for (uint32_t i = 200; i < t.size(); i++) if (i % 256 > 200) t[i] = 5000; CHECK(r.set(3, 256, 10, t.data()) && r.v[0][1023] == 65535 && r.v[2][900] == 65535 && r.v[1][100] < 9000); }   // more than its depth holds: full, never round to dark
	// refused, and nothing is changed
	r.identity(); q = r; uint16_t two[2] = {0, 0};
	for (uint32_t ch : {0u, 2u, 4u, ~0u}) CHECK(!r.set(ch, 2, 16, two));
	for (uint32_t n : {0u, 1u, 65537u, ~0u}) CHECK(!r.set(1, n, 16, two));
	CHECK(!r.set(1, 2, 0, two) && !r.set(1, 2, 17, two) && !r.set(1, 2, 16, nullptr) && !memcmp(&r, &q, sizeof r));
	// the chip's lengths: 256 of a straight line are the bytes again, 1024 the entries as they are, the ends always the ends
	for (uint32_t i = 0; i < 256; i++) CHECK(AnaRamp::to(r.at(0, i, 256), 8) == i && abs((int)r.at(0, i, 256) - (int)i * 257) <= 1);
	{ T t = line(60000, 100); CHECK(r.set(3, 256, 16, t.data())); for (uint32_t i = 0; i < 1024; i++) CHECK(r.at(1, i, 1024) == r.v[1][i]);
	  for (uint32_t n : {2u, 3u, 129u, 257u, 1025u, 4097u}) CHECK(r.at(2, 0, n) == 60000 && r.at(2, n - 1, n) == 100 && r.at(2, n, n) == 100 && r.at(2, 5, 1) == 100); }
	CHECK(AnaRamp::to(65535, 10) == 1023 && AnaRamp::to(0, 10) == 0 && AnaRamp::to(32768, 10) == 512 && AnaRamp::to(65535, 16) == 65535);
	{ T t = line(0, 1200); CHECK(r.set(3, 256, 16, t.data()) && r.black()); t[767] = 1400; CHECK(r.set(3, 256, 16, t.data()) && !r.black()); }

	static AnaColourRules<AnaRamp> u;
	const T warm = line(0, 50000), warmer = line(0, 40000), dark(768);
	auto set = [&](const T &t, uint64_t at, bool k = false) { return u.set(3, 256, 16, t.data(), k, at); };
	auto top = [&] { return u.next.v[0][1023]; };
	// a wake: the kernel's black one is not taken, a program's is; what counts is the last that stood, not one passing by
	u.init(); CHECK(set(warm, SEC) && set(warmer, 5 * SEC) && set(dark, 5 * SEC + 1000)); CHECK(u.next.black());
	u.awake(); CHECK(set(dark, 9 * SEC, true) && top() == 50000);
	CHECK(set(dark, 10 * SEC, true) && u.next.black());                                 // no wake before this one
	u.init(); set(warm, SEC); set(dark, 5 * SEC); u.awake(); CHECK(set(dark, 6 * SEC, false) && u.next.black());
	u.init(); set(warm, SEC); set(dark, 5 * SEC); u.awake(); CHECK(set(warmer, 6 * SEC, true) && top() == 40000);
	u.init(); set(warm, SEC); set(dark, 5 * SEC); u.awake(); CHECK(!u.set(3, 1, 16, dark.data(), true, 6 * SEC)); CHECK(set(dark, 7 * SEC, true) && top() == 50000);
	// only the display sleeps
	u.init(); set(warm, SEC); set(dark, 5 * SEC); CHECK(!u.setLit(false, 6 * SEC) && u.next.black() && u.setLit(true, 9 * SEC) && top() == 50000 && !u.setLit(true, 9 * SEC));
	u.init(); set(warm, SEC); CHECK(!u.setLit(false, 6 * SEC)); set(dark, 7 * SEC); CHECK(!u.setLit(true, 9 * SEC) && u.next.black());     // came while it slept: meant
	CHECK(!u.tooDark(9 * SEC + u.kBlackUS - 1) && u.tooDark(9 * SEC + u.kBlackUS) && top() == 50000);                            // but not for ever
	u.init(); set(warm, SEC); u.setLit(false, 6 * SEC); u.setLit(true, 9 * SEC); set(dark, 9 * SEC + 1000); CHECK(u.tooDark(40 * SEC) && top() == 50000);      // black right after the display came on
	// a program that died in its fade; a long fade that is taken back; nothing while the display is off; the first table of all
	u.init(); set(warm, SEC); set(dark, 5 * SEC); CHECK(!u.tooDark(20 * SEC) && u.next.black()); CHECK(u.tooDark(25 * SEC) && !u.next.black() && !u.tooDark(60 * SEC));
	u.init(); set(warm, SEC); CHECK(!u.tooDark(900 * SEC) && top() == 50000);
	u.init(); set(warm, SEC); u.setLit(false, 2 * SEC); set(dark, 5 * SEC); CHECK(!u.tooDark(900 * SEC));
	u.init(); set(dark, 1); CHECK(u.tooDark(30 * SEC) && !u.next.active && !u.next.black());
	puts("colour table: ok");
}
