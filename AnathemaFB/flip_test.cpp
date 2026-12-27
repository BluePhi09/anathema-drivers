// host test of flip.h: a plane that takes its address only at a vertical blank
#include "flip.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

struct Plane { uint32_t live, asked; int writes; };
static uint32_t live(void *c) { return ((Plane *)c)->live; }
static void set(void *c, uint32_t a) { ((Plane *)c)->asked = a; ((Plane *)c)->writes++; }

struct Mem { const uint8_t *p; uint64_t len, broken; };
static bool readMem(void *c, uint64_t at, void *to, uint32_t n)
{
	Mem *m = (Mem *)c;
	assert(at + n <= m->len);                                // never past the surface's end
	if (m->broken && at >= m->broken) return false;
	memcpy(to, m->p + at, n);
	return true;
}

int main()
{
	Plane pl{0x40000, 0x40000, 0};
	FlipPlane p{&pl, live, set};
	Flip f = {};
	flipHome(&f, &p, true);                                  // before there are screens (a mode set, WindowServer leaving)
	assert(!pl.writes);
	flipInit(&f, 2, 0xa800000, 0x2800000);
	flipHome(&f, &p, true);
	assert(!pl.writes);                                      // nothing flipped: the firmware's plane isn't touched
	uint64_t now = 1000;
	for (int i = 0; i < 6; i++, now += 16666667) {
		int b = flipBack(&f, &p);
		assert(f.addr[b] != pl.live);                        // never draws into what is on screen
		uint64_t s = flipTo(&f, &p, b, pl.asked, now);
		assert(!flipDone(&f, &p, s, now + 1));               // not before the blank
		pl.live = pl.asked;
		assert(flipDone(&f, &p, s, now + 2) && f.home == 0x40000);
	}
	uint64_t s = flipTo(&f, &p, flipBack(&f, &p), pl.asked, now);        // a plane that stands still: bounded
	assert(!flipDone(&f, &p, s, now + kFlipGiveUpNS - 1) && flipDone(&f, &p, s, now + kFlipGiveUpNS));
	assert(flipDone(&f, &p, s, now + kFlipGiveUpNS) && f.late == 1);        // counted once
	flipHome(&f, &p, true);
	assert(pl.asked == 0x40000 && flipDone(&f, &p, s, now) && f.front == -1);
	int w = pl.writes;
	// the write home is lost, more than once; then the plane takes it, and is left alone from then on
	assert(flipAgain(&f, &p) && pl.writes == ++w);                   // live is still the frame
	pl.asked = pl.live;                                              // lost again
	assert(flipAgain(&f, &p) && pl.asked == 0x40000);
	pl.live = 0xffffffff;                                            // the chip doesn't answer: no proof
	assert(flipAgain(&f, &p));
	pl.live = pl.asked;
	w = pl.writes;
	assert(!flipAgain(&f, &p) && !f.homing);
	pl.live = 0x123000;                                              // somebody else's mode set
	assert(!flipAgain(&f, &p) && pl.writes == w);
	flipTo(&f, &p, 1, 0x40000, now);                                 // a lost last frame
	pl.asked = pl.live;
	assert(flipAgain(&f, &p) && pl.asked == f.addr[1]);
	flipHome(&f, &p, true);
	flipHome(&f, &p, false);                                         // the caller sets the plane: not our business any more
	assert(!flipAgain(&f, &p));
	w = pl.writes;
	flipTo(&f, &p, 0, 0x80000, now);                                 // another home after a mode set
	flipHome(&f, &p, false);
	assert(pl.writes == w + 1 && f.home == 0x80000);

	// three screens: frames faster than the blanks, at any moment, also between choosing a screen and asking for it
	flipInit(&f, 3, 0xa800000, 0x1c00000);
	pl = Plane{0x40000, 0x40000, 0};
	unsigned r = 7, shown = 0;
	for (int i = 0; i < 100000; i++, now += 5000000) {
		auto blank = [&] { r = r * 1103515245 + 12345; if (r >> 16 & 1) { shown += pl.live != pl.asked; pl.live = pl.asked; } };
		blank();
		const int b = flipBack(&f, &p);
		assert(b >= 0 && b < 3 && f.addr[b] != pl.live && f.addr[b] != pl.asked);
		blank();                                                 // while the frame is copied
		assert(f.addr[b] != pl.live && f.addr[b] != pl.asked);
		const uint64_t n = flipTo(&f, &p, b, pl.asked, now);
		assert(flipDone(&f, &p, n, now) && f.home == 0x40000);   // the frame's surface is free at once
	}
	assert(f.seq == 100000 && shown + f.late >= f.seq - 1 && shown + f.late <= f.seq);     // each shown or counted
	assert(flipBack(&f, nullptr) != f.front);                        // monitor off: the plane isn't asked
	flipHome(&f, &p, true);
	assert(pl.asked == 0x40000);

	assert(flipFormat('BGRA') == 1 && flipFormat('l10r') == 2 && flipFormat('w30r') == 2 && !flipFormat('RGhA'));
	std::vector<uint32_t> src(8 * 4, 0x11223344), dst(8 * 6 + 1, 0x55555555);
	uint32_t line[8];
	Mem mem{(uint8_t *)src.data(), 128, 0};
	auto copy = [&](uint32_t dw, uint32_t dh, uint64_t len, uint32_t ss, uint32_t w, uint32_t h, int format) {
		mem.len = len;
		const FlipSource s{&mem, readMem, len};
		return flipCopy((uint8_t *)dst.data(), 32, dw, dh, &s, ss, w, h, format, line);
	};
	assert(copy(6, 6, 128, 32, 5, 4, 1));
	assert(dst[4] == 0x11223344 && dst[5] == 0 && dst[6] == 0x55555555 && dst[8 * 3 + 4] == 0x11223344 && dst[8 * 4] == 0 && dst[8 * 5 + 5] == 0);
	assert(copy(6, 6, 128, 32, 8, 4, 1) && dst[5] == 0x11223344 && dst[6] == 0x55555555);
	assert(!copy(6, 6, 127, 32, 8, 4, 1));      // source too short
	assert(!copy(6, 6, 128, 28, 8, 4, 1));      // rows overlap
	src[0] = 0x3ffu << 20 | 0x200u << 10 | 0x004u;
	assert(copy(1, 1, 4, 4, 1, 1, 2) && dst[0] == 0xffff8001);
	mem.broken = 64;                                                 // pages that can't be read: the frame isn't shown
	assert(!copy(6, 6, 128, 32, 8, 4, 1));
	puts("flip: ok");
}
