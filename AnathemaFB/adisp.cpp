// SPDX-License-Identifier: MIT
// See adisp.h. The order of a flip is that of hubp21/hubp2_program_surface_flip_and_addr in AMD's display code (MIT,
// Copyright 2012-2018 Advanced Micro Devices, Inc.): the high half first, the low half makes the pair count.
#include "adisp.h"

enum {
	kHubpStep = 0xdc, kOtgStep = 0x80,
	kSurfConfig = 0x5e5, kTiling = 0x5e7, kVpStart = 0x5e9, kVpSize = 0x5ea, kHubpCntl = 0x5f3,
	kPitch = 0x607, kAddr = 0x60a, kAddrHigh = 0x60b, kSurfCntl = 0x61a, kFlipCntl = 0x61b, kEarliest = 0x625,
	kHTotal = 0x1b2a, kHBlank = 0x1b2b, kHSync = 0x1b2c, kVTotal = 0x1b2f, kVBlank = 0x1b36, kVSync = 0x1b37,
	kOtgCntl = 0x1b41, kFrame = 0x1b4c, kCrcCntl = 0x1b68, kCrcWindow = 0x1b6a, kCrcRG = 0x1b6e, kCrcB = 0x1b6f,
	kDtoCntl = 0x140, kDtoStep = 4,          // OTG_PIXEL_RATE_CNTL, DP_DTO_PHASE, DP_DTO_MODULO; not from d->base: the display's segment 1, 0xc0 (renoir_ip_offset.h)
	kLamp = 0x2883,                          // LVTMA_PWRSEQ_CNTL: one for all pipes
};
enum : uint32_t {
	kHubpBlank = 1, kUnderflow = 0x70000000, kUnderflowClear = 0x80000000,
	kFlipLock = 1, kFlipImmediate = 2, kFlipPending = 0x100,
	kFlipKnown = 0x3ff00303,                 // with those the master lock's state and the delay of "pending"; the rest is stereo and skipped frames: not a plain picture's
	kCrcEn = 1, kCrcCont = 0x10, kGone = 0xffffffff,
	kLampOn = 1u << 24, kLampOurs = 1u << 25,
};

static uint32_t hr(ADisp *d, uint32_t r) { return d->io.rd(d->io.ctx, d->base + r + (uint32_t)d->pipe * (r < 0x1000 ? kHubpStep : kOtgStep)); }
static void hw(ADisp *d, uint32_t r, uint32_t v) { d->io.wr(d->io.ctx, d->base + r + (uint32_t)d->pipe * (r < 0x1000 ? kHubpStep : kOtgStep), v); }

// the frame counter has 24 bits: all ones are a chip that is off the bus, or one odd answer. dead is for good, so it is asked for 1 ms
static bool gone(ADisp *d)
{
	for (int i = 0; !d->dead && hr(d, kFrame) == kGone; i++) {
		if (i == 5) d->dead = true;
		else d->io.delay(d->io.ctx, 200);
	}
	return d->dead;
}

// what the firmware set, which stands still: one odd answer would stay for good
static uint32_t sr(ADisp *d, uint32_t r)
{
	uint32_t v = hr(d, r), w;
	for (int i = 0; i < 8 && (w = hr(d, r)) != v; i++) v = w;
	return v;
}

static uint32_t lamp(ADisp *d)
{
	uint32_t v = d->io.rd(d->io.ctx, d->base + kLamp);
	for (int i = 0, same = 0; i < 12; i++) {
		const uint32_t w = d->io.rd(d->io.ctx, d->base + kLamp);
		same = w == v ? same + 1 : 0;
		if (same == 3) return v;
		v = w;
	}
	return kGone;                                               // no sense in it
}

ADResult adTakeOver(ADisp *d)
{
	d->taken = d->dead = false;
	int live = -1, lit = 0, planes = 0;
	for (int i = 0; i < 4; i++) {
		d->pipe = i;
		if (gone(d)) return kADGone;
		const bool on = sr(d, kOtgCntl) & 1, plane = !(sr(d, kHubpCntl) & kHubpBlank);
		lit += on;
		planes += plane;
		if (on && plane) live = i;
	}
	// a plane may feed another output than its own number, or two may share one: then it isn't known which is the picture
	if (live < 0) return kADNoPicture;
	d->pipe = live;
	if (lit != 1 || planes != 1) return kADNotPlain;

	const uint32_t cfg = sr(d, kSurfConfig), vp = sr(d, kVpSize), ht = sr(d, kHTotal), hb = sr(d, kHBlank), hs = sr(d, kHSync);
	const uint32_t vt = sr(d, kVTotal), vb = sr(d, kVBlank), vs = sr(d, kVSync), pitch = sr(d, kPitch);
	// 32 bits a pixel (format 8), upright, linear, no compression, not encrypted, from the picture's corner
	if ((cfg & 0x77f) != 8 || (sr(d, kTiling) & 0x1f) || (sr(d, kSurfCntl) & 3) || sr(d, kVpStart)) return kADNotPlain;
	FBMode m = {};
	const uint32_t hTotal = (ht & 0x7fff) + 1, vTotal = (vt & 0x7fff) + 1;
	const uint32_t hbs = hb & 0x7fff, hbe = hb >> 16 & 0x7fff, vbs = vb & 0x7fff, vbe = vb >> 16 & 0x7fff;
	const uint32_t hsw = (hs >> 16 & 0x7fff) - (hs & 0x7fff), vsw = (vs >> 16 & 0x7fff) - (vs & 0x7fff);
	if (hbs <= hbe || hbs > hTotal || vbs <= vbe || vbs > vTotal || hsw > hTotal || vsw > vTotal) return kADNotPlain;
	m.srcW = vp & 0x3fff;
	m.srcH = vp >> 16 & 0x3fff;
	m.hActive = (uint16_t)(hbs - hbe);
	m.vActive = (uint16_t)(vbs - vbe);
	m.hBlank = (uint16_t)(hTotal - m.hActive);
	m.vBlank = (uint16_t)(vTotal - m.vActive);
	m.hSyncOff = (uint16_t)(hTotal - hbs);
	m.vSyncOff = (uint16_t)(vTotal - vbs);
	m.hSyncW = (uint16_t)hsw;
	m.vSyncW = (uint16_t)vsw;
	m.scaled = m.srcW != m.hActive || m.srcH != m.vActive;
	m.preferred = 1;
	d->strideBytes = (((pitch & 0x3fff) + 1) & ~63u) * 4;        // linear rows are whole 64 pixels; some firmware leaves pixels there, not pixels - 1
	d->fwAddr = (uint64_t)(sr(d, kAddrHigh) & 0xffff) << 32 | sr(d, kAddr);
	// a flip writes this back: an odd answer is not kept. 0: the register is left alone (point)
	d->fwFlip = sr(d, kFlipCntl);
	if ((d->fwFlip & ~kFlipKnown) || hr(d, kFlipCntl) != d->fwFlip) d->fwFlip = 0;
	d->fwLamp = lamp(d);
	if (gone(d)) return kADGone;
	if (m.srcW < 640 || m.srcH < 400 || m.hActive < 640 || m.vActive < 400 || d->strideBytes < m.srcW * 4 || !d->fwAddr || (d->fwAddr & 0xff))
		return kADNotPlain;
	d->mode = m;
	d->shown = d->fwAddr;
	d->taken = true;
	return kADOk;
}

// A change of the frame counter: it happened between lo, before the last look that showed the old number, and hi, after the first that showed the new one
struct Edge { uint64_t lo, hi; uint32_t f; };

// The pixel clock the firmware asked for, in kHz: DP_DTO_PHASE in Hz, as long as DP_DTO_MODULO is the 600 MHz reference (less its spread), by an agreement
// with AMD's firmware (get_pixel_clk_frequency_100hz in dce_clock_source.c, MIT). 0: the pipe's clock comes from elsewhere, or the answers are odd
static uint32_t asked(ADisp *d)
{
	const uint32_t at = (uint32_t)d->pipe * kDtoStep;
	uint32_t v[3];
	for (uint32_t i = 0; i < 3; i++) {
		v[i] = d->io.rd(d->io.ctx, kDtoCntl + at + i);
		for (int k = 0; k < 2; k++) if (d->io.rd(d->io.ctx, kDtoCntl + at + i) != v[i]) return 0;
	}
	return v[0] != kGone && (v[0] & 0x10) && v[2] >= 590000000 && v[2] <= 606000000 && v[1] < v[2] * 4ull ? v[1] / 1000 : 0;
}

ADResult adMeasure(ADisp *d, uint64_t (*nowUs)(void *ctx))
{
	if (!d->taken) return kADNoPicture;
	// The processor may be taken away between any two steps here, for longer than a frame. That makes the time in which a change must have happened
	// longer, never wrong. So any two changes say between what and what a frame's length lies, and all together say it closely. 10 to 40 frames, 100 ms for each
	Edge e[41];
	uint64_t least = 2000000, most = 50000000, t = nowUs(d->io.ctx);         // ns: 500 and 20 Hz
	bool any = false;
	int jumps = 0;
	uint32_t f = sr(d, kFrame);
	for (int i = 0; i < 8 && f >> 24; i++) f = sr(d, kFrame);
	if (gone(d)) return kADGone;
	for (int n = 0; n <= 40; n++) {
		uint32_t g = f;
		e[n].lo = t;
		for (int i = 0; g == f && i < 2000; i++) {
			d->io.delay(d->io.ctx, 50);
			const uint64_t before = nowUs(d->io.ctx);
			g = hr(d, kFrame);
			e[n].hi = nowUs(d->io.ctx);
			if (g == f) { e[n].lo = before; continue; }
			t = before;
			if (g == kGone && gone(d)) return kADGone;
			const uint32_t again = hr(d, kFrame);
			if (g >> 24 || again >> 24 || again - g > 100) g = f;            // an odd answer: it says nothing about when
		}
		if (g == f) return kADStuck;
		if (((g - f) & 0xffffff) > 100 && jumps++ < 8) {                 // the numbers before were odd answers, or these are: from the beginning
			f = g;
			n = -1;
			least = 2000000;
			most = 50000000;
			any = false;
			continue;
		}
		e[n].f = f = g;
		for (int i = 0; i < n; i++) {
			const uint32_t frames = (f - e[i].f) & 0xffffff;
			if (!frames || frames > 1000) continue;
			const uint64_t lo = e[n].lo > e[i].hi ? (e[n].lo - e[i].hi) * 1000 / frames : 0, hi = (e[n].hi - e[i].lo) * 1000 / frames;
			if (lo > most || hi < least) continue;                       // an odd answer that stayed for a while
			if (lo > least) least = lo;
			if (hi < most) most = hi;
			any = true;
		}
		if (n >= 10 && most - least < most / 500) break;
	}
	if (!any) return kADStuck;
	const uint64_t period = (least + most) / 2;
	const uint64_t px = (uint64_t)(d->mode.hActive + d->mode.hBlank) * (d->mode.vActive + d->mode.vBlank), kHz = px * 1000000 / period;
	if (kHz < 10000 || kHz > 2000000) return kADStuck;
	d->measuredKHz = d->mode.pclkKHz = (uint32_t)kHz;
	// Exact, and no clock of ours is needed for it: that one can be wrong too (a virtual machine on a busy host: 12 and 17 % seen). The frames only have to
	// tell it from a pipe with two pixels a clock, so up to one and a half times either way
	const uint32_t k = asked(d);
	if (k && kHz * 3 > k * 2ull && kHz * 2 < k * 3ull) d->mode.pclkKHz = k;
	return kADOk;
}

static void point(ADisp *d, uint64_t addr)
{
	const uint32_t ours = kFlipLock | kFlipImmediate;
	if ((d->fwFlip & ours) && (hr(d, kFlipCntl) & ours)) hw(d, kFlipCntl, d->fwFlip & ~(ours | kFlipPending));
	hw(d, kAddrHigh, (uint32_t)(addr >> 32));
	hw(d, kAddr, (uint32_t)addr);
	d->shown = addr;
}

// the pipe switched off under us (its timing, or the plane): a flip would wait there for ever. As good as gone, until it's looked at anew (apBack)
static bool dark(ADisp *d)
{
	if ((sr(d, kOtgCntl) & 1) && !(sr(d, kHubpCntl) & kHubpBlank)) return false;
	return d->dead = true;
}

ADResult adFlip(ADisp *d, uint64_t addr)
{
	if (!d->taken) return kADNoPicture;
	if (!addr || (addr & 0xfff) || addr >> 48) return kADBadArg;
	if (gone(d) || dark(d)) return kADGone;
	if ((hr(d, kFlipCntl) & kFlipPending) && (hr(d, kFlipCntl) & kFlipPending)) return kADBusy;
	point(d, addr);
	return kADOk;
}

// the low half first: reading it holds the high half still (hubp1_is_flip_pending in dcn10_hubp.c, MIT, reads them so)
static uint64_t pair(ADisp *d, uint32_t r)
{
	const uint32_t lo = hr(d, r);
	return (uint64_t)(hr(d, r + 1) & 0xffff) << 32 | lo;
}

bool adFlipDone(ADisp *d)
{
	if (!d->taken || gone(d)) return false;
	// as hubp1_is_flip_pending does: "pending" ends when the address is taken over; the old screen is free only once nothing is read from it any more
	// Twice: a low half that reads 0 once is the firmware's picture, if that lies at the start of the memory
	for (int i = 0; i < 2; i++) if ((hr(d, kFlipCntl) & kFlipPending) || pair(d, kEarliest) != d->shown) return false;
	return true;
}

bool adSteady(ADisp *d)
{
	if (!d->taken || gone(d)) return false;
	const uint32_t flip = hr(d, kFlipCntl);
	const uint64_t from = pair(d, kEarliest);
	if (flip & (~kFlipKnown | kFlipPending)) return false;
	for (int i = 0; i < 8; i++) if (hr(d, kFlipCntl) != flip || pair(d, kEarliest) != from) return false;
	return true;
}

ADResult adFlipWait(ADisp *d, uint32_t us)
{
	if (!d->taken) return kADNoPicture;
	for (uint32_t t = 0; ; t += 100) {
		if (adFlipDone(d)) return kADOk;
		if (d->dead) return kADGone;
		if (t >= us) break;
		d->io.delay(d->io.ctx, 100);
	}
	adHome(d);
	d->dead = true;
	return kADStuck;
}

void adHome(ADisp *d)
{
	if (d->taken && !gone(d) && !dark(d)) point(d, d->fwAddr);
}

ADResult adState(ADisp *d, ADState *s)
{
	if (!d->taken) return kADNoPicture;
	const uint32_t c = hr(d, kHubpCntl), otg = hr(d, kOtgCntl);
	s->inUse = pair(d, kEarliest);       // not SURFACE_INUSE: with the firmware's picture on a laptop's panel that reads 0 (2026-12-27), AMD's driver never asks it
	if (gone(d)) return kADGone;
	s->frame = hr(d, kFrame);
	s->blank = c & kHubpBlank;
	s->running = otg & 1;
	s->underflow = c & kUnderflow;
	return kADOk;
}

void adUnderflowClear(ADisp *d)
{
	if (!d->taken || gone(d)) return;
	const uint32_t c = sr(d, kHubpCntl);
	if (c == kGone) return;
	hw(d, kHubpCntl, c | kUnderflowClear);
	hw(d, kHubpCntl, c & ~kUnderflowClear);
}

bool adLamp(ADisp *d, bool on)
{
	if (!d->taken || gone(d)) return false;
	if (d->fwLamp == kGone) return true;                        // never known: not touched
	const uint32_t ours = kLampOn | kLampOurs, want = (d->fwLamp & ~ours) | (on ? d->fwLamp & ours : kLampOurs);
	const uint32_t c = lamp(d);
	if ((c ^ want) & ~ours) return false;                       // the rest is the firmware's and stands still: an odd answer
	if (c != want) d->io.wr(d->io.ctx, d->base + kLamp, want);
	return lamp(d) == want;
}

bool adLampLeft(ADisp *d)
{
	const uint32_t off = (d->fwLamp & ~kLampOn) | kLampOurs;
	return d->taken && !gone(d) && d->fwLamp != kGone && d->fwLamp != off && lamp(d) == off;
}

ADResult adCrc(ADisp *d, uint32_t *rg, uint32_t *b)
{
	if (!d->taken) return kADNoPicture;
	if (gone(d)) return kADGone;
	const uint32_t was = sr(d, kCrcCntl);
	// what the firmware left as the windows may see nothing: the whole picture in both, set while it's off
	const uint32_t all[4] = {(uint32_t)d->mode.hActive << 16, (uint32_t)d->mode.vActive << 16, (uint32_t)d->mode.hActive << 16, (uint32_t)d->mode.vActive << 16};
	uint32_t win[4];
	if (!(was & kCrcEn)) for (uint32_t i = 0; i < 4; i++) { win[i] = sr(d, kCrcWindow + i); hw(d, kCrcWindow + i, all[i]); }
	hw(d, kCrcCntl, was | kCrcEn | kCrcCont);
	ADResult r = kADOk;
	uint32_t f = hr(d, kFrame);
	for (int n = 0; n < 3 && r == kADOk; n++) {           // the first frame may be half a one
		uint32_t g = f;
		for (int i = 0; g == f && i < 1000; i++) { d->io.delay(d->io.ctx, 100); g = hr(d, kFrame); }
		if (g == kGone && gone(d)) return kADGone;
		if (g == f) r = kADStuck;
		f = g;
	}
	*rg = hr(d, kCrcRG);
	*b = hr(d, kCrcB);
	hw(d, kCrcCntl, was);
	if (!(was & kCrcEn)) for (uint32_t i = 0; i < 4; i++) hw(d, kCrcWindow + i, win[i]);
	return r;
}
