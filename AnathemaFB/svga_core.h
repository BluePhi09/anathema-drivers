// The parts of the VMware SVGA II card (15ad:0405) that need no kernel: start, mode, command ring, changed rectangles, cursor.
// Header-only so the host test (svga_test.cpp) runs the same code as the kext. Register and command numbers: VMware's svga_reg.h
// (Copyright 1998-2021 VMware, Inc., "GPL-2.0 OR MIT", taken under MIT).
#pragma once
#include <stdint.h>
#include <string.h>

enum {
	kSvgaRegID = 0, kSvgaRegEnable = 1, kSvgaRegWidth = 2, kSvgaRegHeight = 3, kSvgaRegMaxWidth = 4, kSvgaRegMaxHeight = 5, kSvgaRegBpp = 7,
	kSvgaRegStride = 12, kSvgaRegFBOffset = 14, kSvgaRegVramSize = 15, kSvgaRegCaps = 17, kSvgaRegMemSize = 19, kSvgaRegConfigDone = 20,
	kSvgaRegSync = 21, kSvgaRegBusy = 22, kSvgaRegMemRegs = 30, kSvgaRegPitchLock = 32, kSvgaRegTraces = 45,
};
enum { kSvgaCapAlphaCursor = 0x200, kSvgaCapExtendedFifo = 0x8000, kSvgaCapPitchLock = 0x20000, kSvgaCapTraces = 0x200000 };
enum { kSvgaFifoMin = 0, kSvgaFifoMax = 1, kSvgaFifoNext = 2, kSvgaFifoStop = 3 };
enum { kSvgaCmdUpdate = 1, kSvgaCmdAlphaCursor = 22 };
static const uint32_t kSvgaID2 = 0x90000002;

struct SvgaRect { uint32_t x, y, w, h; };

// Io: uint32_t rd(reg); void wr(reg, value); volatile uint32_t *fifo; uint32_t fifoBytes (mapped); void barrier(); void wait() (a short pause)
template <class Io> struct SvgaCore {
	Io &io;
	uint32_t caps = 0, width = 0, height = 0, stride = 0, vram = 0, min = 0, max = 0;
	bool up = false;
	explicit SvgaCore(Io &i) : io(i) {}

	bool probe()
	{
		io.wr(kSvgaRegID, kSvgaID2);
		if (io.rd(kSvgaRegID) != kSvgaID2) return false;
		caps = io.rd(kSvgaRegCaps);
		vram = io.rd(kSvgaRegVramSize);
		return vram != 0;
	}

	bool fits(uint32_t w, uint32_t h) const
	{
		return w >= 640 && h >= 480 && w <= 16384 && h <= 16384 && w <= io.rd(kSvgaRegMaxWidth) && h <= io.rd(kSvgaRegMaxHeight) && (uint64_t)w * h * 4 <= vram;
	}

	// The ring is set up again with each mode: the card forgets it while disabled.
	bool setMode(uint32_t w, uint32_t h)
	{
		if (!fits(w, h)) return false;
		if (up) drain();
		up = false;
		io.wr(kSvgaRegConfigDone, 0);
		if (caps & kSvgaCapPitchLock) io.wr(kSvgaRegPitchLock, w * 4);   // macOS is told the row length before the mode is set
		io.wr(kSvgaRegWidth, w);
		io.wr(kSvgaRegHeight, h);
		io.wr(kSvgaRegBpp, 32);
		io.wr(kSvgaRegEnable, 1);
		const uint32_t s = io.rd(kSvgaRegStride);
		if (io.rd(kSvgaRegWidth) != w || io.rd(kSvgaRegHeight) != h || s != w * 4 || io.rd(kSvgaRegFBOffset) != 0 || (uint64_t)s * h > vram) return false;
		uint32_t regs = caps & kSvgaCapExtendedFifo ? io.rd(kSvgaRegMemRegs) : 4;
		if (regs > io.fifoBytes / 4) return false;
		regs *= 4;
		uint32_t size = io.rd(kSvgaRegMemSize) & ~3u;
		if (size > io.fifoBytes) size = io.fifoBytes & ~3u;
		min = regs < 4096 ? 4096 : regs;
		max = size;
		if (max < min || max - min < 32768) return false;        // room for a 64x64 cursor and more
		io.fifo[kSvgaFifoMin] = min;
		io.fifo[kSvgaFifoMax] = max;
		io.barrier();
		io.fifo[kSvgaFifoNext] = min;
		io.fifo[kSvgaFifoStop] = min;
		io.barrier();
		io.wr(kSvgaRegConfigDone, 1);
		watch(false);                                            // we say what changed
		width = w; height = h; stride = s; up = true;
		return true;
	}

	// the card's own watch over its memory; a card without that ability (QEMU's) shows only what is announced
	bool watch(bool on)
	{
		if (caps & kSvgaCapTraces) io.wr(kSvgaRegTraces, on);
		return caps & kSvgaCapTraces;
	}

	void off() { if (up) drain(); up = false; io.wr(kSvgaRegConfigDone, 0); io.wr(kSvgaRegEnable, 0); }

	// Waits with the caller's lock held, so not long: a card that is busy for ever gets a new ring instead (10 us each, 0.25 s)
	bool drain(uint32_t looks = 25000)
	{
		io.wr(kSvgaRegSync, 1);
		for (uint32_t i = 0; i < looks; i++) {
			const uint32_t busy = io.rd(kSvgaRegBusy);
			if (!busy) return true;
			if (busy == ~0u) return false;                    // nobody answers
			io.wait();
		}
		return false;
	}

	// one command: head words, then body words. The ring is never filled to the last word: full would look like empty.
	bool put(const uint32_t *head, uint32_t nh, const uint32_t *body, uint32_t nb)
	{
		if (!up) return false;
		const uint32_t bytes = (nh + nb) * 4;
		if (bytes >= max - min) return false;
		uint32_t next = io.fifo[kSvgaFifoNext];                   // the card's memory: where we write must be in the ring
		if (next < min || next >= max || next & 3) return false;
		for (int tries = 0;; tries++) {
			const uint32_t stop = io.fifo[kSvgaFifoStop];
			if (stop < min || stop >= max) return false;
			const uint32_t used = next >= stop ? next - stop : max - min - (stop - next);
			if (max - min - used > bytes) break;
			if (tries || !drain(1000)) return false;           // 10 ms: this runs at every look at the picture
		}
		for (uint32_t i = 0; i < nh + nb; i++) {
			io.fifo[next / 4] = i < nh ? head[i] : body[i - nh];
			next += 4;
			if (next == max) next = min;
		}
		io.barrier();                                             // the words before the pointer that shows them
		io.fifo[kSvgaFifoNext] = next;
		return true;
	}

	bool update(const SvgaRect &r)
	{
		if (!r.w || !r.h || r.x >= width || r.y >= height || r.w > width - r.x || r.h > height - r.y) return false;
		const uint32_t c[5] = { kSvgaCmdUpdate, r.x, r.y, r.w, r.h };
		return put(c, 5, nullptr, 0);
	}

	void kick() { io.wr(kSvgaRegSync, 1); }

	// premultiplied ARGB, w*h words without gaps
	bool cursor(const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hotX, uint32_t hotY)
	{
		if (!(caps & kSvgaCapAlphaCursor) || !w || !h || w > 64 || h > 64 || hotX >= w || hotY >= h) return false;
		const uint32_t c[6] = { kSvgaCmdAlphaCursor, 0, hotX, hotY, w, h };
		return put(c, 6, argb, w * h);
	}
};

// Two rows alike? The kernel's memcmp goes byte by byte: it took 4.5 ms for an unchanged 1280x800 screen, at every look.
static inline bool svgaSame(const uint32_t *a, const uint32_t *b, uint32_t w)
{
	typedef uint64_t __attribute__((aligned(4), may_alias)) Q;
	const Q *p = (const Q *)a, *q = (const Q *)b;
	uint32_t n = w / 2;
	for (; n >= 8; n -= 8, p += 8, q += 8)
		if ((p[0] ^ q[0]) | (p[1] ^ q[1]) | (p[2] ^ q[2]) | (p[3] ^ q[3]) | (p[4] ^ q[4]) | (p[5] ^ q[5]) | (p[6] ^ q[6]) | (p[7] ^ q[7])) return false;
	for (; n; n--, p++, q++)
		if (*p != *q) return false;
	return !(w & 1) || a[w - 1] == b[w - 1];
}

// What changed since the last look, in bands of 16 rows with the columns that differ; neighbours with the same columns become one.
// `shadow` (width*height words) is brought up to date. Returns the number of rectangles; a full list gets one that covers the rest.
static inline uint32_t svgaChanged(const uint8_t *fb, uint32_t stride, uint32_t *shadow, uint32_t w, uint32_t h, SvgaRect *out, uint32_t room)
{
	uint32_t n = 0;
	for (uint32_t y = 0; y < h; y += 16) {
		const uint32_t rows = h - y < 16 ? h - y : 16;
		uint32_t lo = w, hi = 0;
		for (uint32_t r = y; r < y + rows; r++) {
			const uint32_t *a = (const uint32_t *)(fb + (uint64_t)r * stride);
			uint32_t *b = shadow + (uint64_t)r * w;
			if (svgaSame(a, b, w)) continue;
			uint32_t l = 0, e = w;
			while (l < w && a[l] == b[l]) l++;
			while (e > l && a[e - 1] == b[e - 1]) e--;
			memcpy(b + l, a + l, (e - l) * 4);
			if (l < lo) lo = l;
			if (e > hi) hi = e;
		}
		if (hi <= lo) continue;
		SvgaRect *p = n ? &out[n - 1] : nullptr;
		if (p && p->y + p->h == y && p->x == lo && p->w == hi - lo) { p->h += rows; continue; }
		if (n < room) { out[n++] = { lo, y, hi - lo, rows }; continue; }
		const uint32_t x0 = lo < p->x ? lo : p->x, x1 = hi > p->x + p->w ? hi : p->x + p->w;
		*p = { x0, p->y, x1 - x0, y + rows - p->y };
	}
	return n;
}

// one rectangle more: into one it touches, else a place of its own, else the last one grows
static inline uint32_t svgaAdd(SvgaRect *out, uint32_t n, uint32_t room, const SvgaRect &r)
{
	uint32_t i = 0;
	while (i < n && (r.x > out[i].x + out[i].w || out[i].x > r.x + r.w || r.y > out[i].y + out[i].h || out[i].y > r.y + r.h)) i++;
	if (i == n) {
		if (n < room) { out[n] = r; return n + 1; }
		i = n - 1;
	}
	SvgaRect &o = out[i];
	const uint32_t x0 = r.x < o.x ? r.x : o.x, y0 = r.y < o.y ? r.y : o.y;
	const uint32_t x1 = r.x + r.w > o.x + o.w ? r.x + r.w : o.x + o.w, y1 = r.y + r.h > o.y + o.h ? r.y + r.h : o.y + o.h;
	o = { x0, y0, x1 - x0, y1 - y0 };
	return n;
}

// A finished frame of the display pipe, on its way to the picture memory. It is compared with the shadow, never with that memory, which
// is slow to read on some machines; only what differs is written there, and the shadow holds it from then on. The caller announces the
// rectangles before it gives the lock back. read(y, to): one row of w pixels, false: it can't be read, and *whole is false after that; the rows
// before it are in the list all the same. band: room for 16 rows of w pixels. Without a shadow everything is written, and is one rectangle.
template <class Read> static inline uint32_t svgaFrame(Read read, uint8_t *fb, uint32_t stride, uint32_t *shadow, uint32_t w, uint32_t h, uint32_t *band,
                                                       SvgaRect *out, uint32_t room, bool *whole)
{
	uint32_t n = 0;
	*whole = true;
	for (uint32_t y = 0; y < h && *whole; y += 16) {
		uint32_t rows = 0;
		const uint32_t want = h - y < 16 ? h - y : 16;
		while (rows < want && (*whole = read(y + rows, band + (uint64_t)rows * w))) rows++;
		SvgaRect r = { 0, 0, w, rows };
		if (!rows || (shadow && !svgaChanged((const uint8_t *)band, w * 4, shadow + (uint64_t)y * w, w, rows, &r, 1))) continue;
		for (uint32_t i = 0; i < rows; i++) memcpy(fb + (uint64_t)(y + i) * stride + r.x * 4, band + (uint64_t)i * w + r.x, r.w * 4);
		r.y = y;
		r.h = rows;
		n = svgaAdd(out, n, room, r);
	}
	return n;
}

// macOS draws straight into this memory and doesn't say when a picture is finished. A comparison that ran while it drew has the new
// picture in some strips and the old one in others: 1 of 25 to 1 of 9 pictures while a window was dragged. So after news every 16th row
// is compared once more; if one has changed since, macOS is still drawing and everything is compared again before the card is told.
// Four times at most: a program that never stops drawing is shown all the same. passed(k): after the k-th comparison, for the test.
enum { kSvgaPasses = 4, kSvgaSampleRows = 16 };
template <class Passed> static inline uint32_t svgaLook(const uint8_t *fb, uint32_t stride, uint32_t *shadow, uint32_t w, uint32_t h, SvgaRect *out, uint32_t room, Passed passed)
{
	uint32_t n = svgaChanged(fb, stride, shadow, w, h, out, room);
	for (uint32_t k = 1; n && k < kSvgaPasses; k++) {
		passed(k);
		uint32_t y = k;                                  // other rows each time
		while (y < h && svgaSame((const uint32_t *)(fb + (uint64_t)y * stride), shadow + (uint64_t)y * w, w)) y += kSvgaSampleRows;
		if (y >= h) break;
		SvgaRect more[16];
		const uint32_t m = svgaChanged(fb, stride, shadow, w, h, more, 16);
		for (uint32_t i = 0; i < m; i++) n = svgaAdd(out, n, room, more[i]);
	}
	return n;
}
