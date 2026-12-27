// host test of colour.h and colour_policy.h: tables macOS or a program may hand over, and when one is put to use
#include "colour.h"
#include "colour_policy.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

static uint32_t px(const FBColour &c, uint32_t p) { uint32_t o; c.row(&o, &p, 1); return o; }

int main()
{
	FBColour c;
	c.identity();
	assert(!c.active && px(c, 0xff123456) == 0xff123456);
	// what WindowServer sends: 3 x 256 x 16 bits. The straight line changes nothing, the falling one is 255 - x exactly
	std::vector<uint16_t> t(3 * 256);
	for (int k = 0; k < 3; k++) for (int i = 0; i < 256; i++) t[k * 256 + i] = (uint16_t)(i * 257);
	assert(c.set(3, 256, 16, t.data()) && !c.active);
	for (uint32_t i = 0; i < 256; i++) assert(px(c, 0xff000000 | i * 0x010101) == (0xff000000 | i * 0x010101));
	for (int k = 0; k < 3; k++) for (int i = 0; i < 256; i++) t[k * 256 + i] = (uint16_t)(65535 - i * 257);
	assert(c.set(3, 256, 16, t.data()) && c.active);
	for (uint32_t i = 0; i < 256; i++) assert(px(c, i << 16 | (255 - i) << 8 | 7) == ((255 - i) << 16 | i << 8 | 248));
	// red, green and blue are not mixed up: Night Shift takes blue away
	for (int k = 0; k < 3; k++) for (int i = 0; i < 256; i++) t[k * 256 + i] = (uint16_t)(i * 257 * (k == 0 ? 4 : k == 1 ? 3 : 2) / 4);
	assert(c.set(3, 256, 16, t.data()) && c.active && px(c, 0xffffffff) == 0xffffbf7f);
	// every size IOFramebuffer lets through (3 colours, 1 to 1024 entries, 1 to 16 bits), in a buffer exactly that long
	// (the sanitizers watch the ends), and beyond: refused or a table, never out of bounds
	for (uint32_t ch : {0u, 1u, 2u, 3u, 4u, ~0u}) for (uint32_t w = 0; w <= 17; w++)
		for (uint32_t n : {0u, 1u, 2u, 3u, 255u, 256u, 257u, 1024u, 65537u, ~0u}) {
			const bool good = (ch == 1 || ch == 3) && n >= 2 && n <= 65536 && w && w <= 16;
			std::vector<uint8_t> d(good ? (size_t)ch * n * (w > 8 ? 2 : 1) : 1, 0xff);
			FBColour before = c;
			assert(c.set(ch, n, w, d.data()) == good);
			if (!good) assert(px(c, 0xffffffff) == px(before, 0xffffffff) && c.active == before.active);
			else assert(c.active && (px(c, 0) & 0xffffff) == 0xffffff);      // more than full for narrow widths: white, no overflow
		}
	assert(!c.set(3, 256, 16, nullptr));

	FBColourPolicy p = {};
	const uint32_t S = FBColourPolicy::kStandUS;
	assert(p.next(false, 0) == p.kNothing && p.next(false, ~0ull) == p.kNothing && p.waitUS(false, 0) == 0);   // no table: no timer
	assert(p.next(true, 0) == p.kNothing && p.next(true, S - 1) == p.kNothing && p.next(true, S) == p.kOn);
	for (uint64_t a : {0ull, 1ull, 1000ull, (unsigned long long)S - 1}) assert(p.next(true, a + p.waitUS(true, a)) == p.kOn);  // one wait is enough
	assert(p.waitUS(true, ~0ull) > 0);
	p.failed = p.kFailures;
	assert(p.next(true, S) == p.kNothing && p.waitUS(true, S) == 0);          // no endless tries
	p.failed = 0;
	p.on = true;
	assert(p.next(true, 0) == p.kLook && p.next(false, 0) == p.kLook && p.next(false, S) == p.kOff && p.next(true, ~0ull) == p.kLook);
	puts("colour: ok");
}
