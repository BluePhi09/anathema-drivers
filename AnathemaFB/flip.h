// The display pipe's frames on an Intel output: three screens of our own beside the one the firmware (or idisp) shows. A frame
// is copied into one that is neither on screen nor asked for, then the plane's address changes, which the chip takes at the next
// vertical blank: no half frame is ever seen. The frame's surface is free again after the copy, so WindowServer needn't wait for
// the blank; a frame that comes before it takes the last one's place. Where only two screens fit, the next frame waits for the blank. Only the address is written: mode, stride and format stay as they are.
// Header-only and without IOKit: test.cpp runs the same code against a plane that latches when it is told to.
#pragma once
#include <stdint.h>
#include <string.h>

struct FlipPlane {              // the way to the plane's registers
	void *ctx;
	uint32_t (*live)(void *);   // the address the chip reads from now
	void (*set)(void *, uint32_t addr);
};

struct Flip {
	uint32_t addr[3];           // graphics addresses of our screens
	int n;                      // 3, or 2
	uint32_t home;              // what was shown before the first frame
	int front;                  // which of ours was asked for last, -1: home
	uint64_t seq, askedNS;      // the last frame's number, and when it was asked for
	uint64_t told;              // the last frame that was said to be shown
	bool homing;                // asked to go home, and not yet seen there
	uint64_t late;              // frames the plane had not taken when they were given up, or when the next one came
};

// A plane that doesn't take a new address (pipe off, clock gone) must not hold the display pipe for ever
static const uint64_t kFlipGiveUpNS = 50000000;

static inline void flipInit(Flip *f, int n, uint32_t a, uint32_t room) { *f = Flip{{a, a + room, a + 2 * room}, n, 0, -1, 0, 0, 0, false, 0}; }
// the screen for the next frame. p NULL: the plane doesn't run, and its registers must not be read
static inline int flipBack(const Flip *f, const FlipPlane *p)
{
	const uint32_t live = p && f->n > 2 && f->front >= 0 ? p->live(p->ctx) & ~0xfffu : 0;
	int i = 0;
	while (i == f->front || f->addr[i] == live) i++;      // two at most are taken
	return i;
}

static inline uint64_t flipTo(Flip *f, const FlipPlane *p, int i, uint32_t shownBefore, uint64_t now)
{
	if (f->front < 0) f->home = shownBefore;
	else if (f->n > 2 && (p->live(p->ctx) & ~0xfffu) != f->addr[f->front]) f->late++;
	f->front = i;
	f->askedNS = now;
	p->set(p->ctx, f->addr[i]);
	return ++f->seq;
}

static inline bool flipDone(Flip *f, const FlipPlane *p, uint64_t seq, uint64_t now)
{
	if (f->front < 0 || seq != f->seq) return true;      // replaced since, or given back
	if (f->n > 2) { f->told = seq; return true; }
	const bool taken = (p->live(p->ctx) & ~0xfffu) == f->addr[f->front];
	if (!taken && now - f->askedNS < kFlipGiveUpNS) return false;
	if (!taken && f->told != seq) f->late++;
	f->told = seq;
	return true;
}

// the software drawing's screen again. program false: the caller sets the plane itself (a mode set, power). p NULL: the plane
// doesn't run, or the chip doesn't say so: flipAgain does it when it does
static inline void flipHome(Flip *f, const FlipPlane *p, bool program)
{
	if (!program) f->homing = false;
	if (!f->n || f->front < 0) return;                   // no screens of ours yet, or not on one
	f->front = -1;
	f->homing = program;
	if (program && p) p->set(p->ctx, f->home);
}

// Once a second: a write can be lost (a chip that does not answer for a while), and the way home is asked for only once. Without
// this the last frame stayed on the screen for good while WindowServer drew in software, unseen. true: asked again
static inline bool flipAgain(Flip *f, const FlipPlane *p)
{
	if (!f->n || (f->front < 0 && !f->homing)) return false;
	const uint32_t want = f->front < 0 ? f->home : f->addr[f->front];
	if ((p->live(p->ctx) & ~0xfffu) != (want & ~0xfffu)) { p->set(p->ctx, want); return true; }
	if (f->front < 0) f->homing = false;
	return false;
}

// 1: 8 bits a channel as they are, 2: 10 bits a channel ('l10r', 'w30r'), 0: not for a 32-bit screen
static inline int flipFormat(uint32_t f)
{
	if (f == 0 || f == 0x42475241u /* BGRA */ || f == 0x42475258u /* BGRX */) return 1;
	return f == 0x6c313072u || f == 0x77333072u ? 2 : 0;
}

// Reads n bytes of a surface, from byte `at` of it. Never through the surface's own mapping: WindowServer's surfaces are write
// combined, and the processor reads such memory at 0.4 GB/s (11 to 14 ms for 1440x900 on an HD 4600, a whole frame's time).
struct FlipSource {
	void *ctx;
	bool (*read)(void *, uint64_t at, void *to, uint32_t n);
	uint64_t len;
};

// a frame into a screen of dw x dh; what it does not cover is black. line: room for dw pixels in ordinary memory
static inline bool flipCopy(uint8_t *dst, uint32_t dstride, uint32_t dw, uint32_t dh, const FlipSource *src,
                            uint32_t sstride, uint32_t w, uint32_t h, int format, uint32_t *line)
{
	if (!format || !w || !h || (uint64_t)w * 4 > sstride || (uint64_t)sstride * (h - 1) + (uint64_t)w * 4 > src->len) return false;
	const uint32_t cw = w < dw ? w : dw;
	for (uint32_t y = 0; y < dh; y++, dst += dstride) {
		const uint32_t n = y < h ? cw : 0;
		if (n && !src->read(src->ctx, (uint64_t)y * sstride, format == 1 ? (void *)dst : line, n * 4)) return false;
		if (format == 2) {
			for (uint32_t x = 0; x < n; x++) {
				const uint32_t v = line[x];
				((uint32_t *)dst)[x] = 0xff000000u | ((v >> 22 & 0xff) << 16) | ((v >> 12 & 0xff) << 8) | (v >> 2 & 0xff);
			}
		}
		if (n < dw) memset(dst + (uint64_t)n * 4, 0, (uint64_t)(dw - n) * 4);
	}
	return true;
}
