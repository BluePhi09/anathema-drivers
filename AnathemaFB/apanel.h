// SPDX-License-Identifier: MIT
// apanel.h: the display pipe's frames on an AMD panel: which of the three hidden screens the next frame goes to, the flip, and what
// happens when a flip never comes through or the card is gone. No IOKit: hw_amd.cpp and apanel_test.cpp. The registers: adisp.h.
#pragma once
#include "adisp.h"

struct APanel {
	ADisp d;
	uint64_t vram;            // where the card's memory begins, as the display block counts it
	uint32_t scr[3], home;    // offsets from there: ours, and the firmware's screen
	int n;                    // 3, or 0: none (AnathemaRadeon hasn't given any)
	int front;                // the one asked for last, -1: the firmware's
	uint64_t seq, askedNS;    // the last frame, and when it was asked for
	uint64_t shown;           // frames seen on the screen
	bool stuck;               // a flip never came: no more of them, frames are drawn into what is on the screen
};

static const uint64_t kAPGiveUpNS = 100000000;    // a frame takes 21 ms at 48 Hz

enum APDone { kAPDone, kAPWait, kAPStuck };       // kAPStuck: said once, the caller draws the last frame again

static inline void apInit(APanel *p, uint64_t vram)
{
	p->vram = vram;
	p->home = (uint32_t)(p->d.fwAddr - vram);
	p->n = 0;
	p->front = -1;
	p->seq = p->askedNS = p->shown = 0;
	p->stuck = false;
}

static inline bool apScreens(APanel *p, uint64_t off, uint64_t room, uint64_t need, uint64_t window)
{
	const uint64_t end = off + 3 * room, h0 = p->home;
	if (p->n) return true;
	if (p->stuck || !need || room < need || room > window || off > window || end > window || end > 0xffffffffull || ((off | room) & 0xfff)) return false;
	if (h0 < end && off < h0 + need) return false;              // the firmware's screen stays whole
	for (int i = 0; i < 3; i++) p->scr[i] = (uint32_t)(off + i * room);
	p->n = 3;
	return true;
}

// The offset the next frame is drawn at. false: the card is gone, there is nothing to draw on
static inline bool apTarget(APanel *p, uint32_t *at)
{
	ADState s;
	if (adState(&p->d, &s) != kADOk) return false;
	if (!p->stuck && p->n) {
		for (int i = 0; i < p->n; i++)
			if (i != p->front && s.inUse != p->vram + p->scr[i]) { *at = p->scr[i]; return true; }
	}
	*at = p->home;                                              // stuck: whatever the chip shows, if it is ours to draw in
	for (int i = 0; i < p->n; i++)
		if (s.inUse == p->vram + p->scr[i]) *at = p->scr[i];
	return true;
}

static inline void apStuck(APanel *p)
{
	adHome(&p->d);
	p->stuck = true;
	p->front = -1;
}

// The frame drawn at `at` is whole. 0: nothing to wait for (drawn in place, or the flip before is still on its way: *busy)
static inline uint64_t apShow(APanel *p, uint32_t at, uint64_t now, bool *busy)
{
	*busy = false;
	int i = p->stuck ? -1 : p->n - 1;
	while (i >= 0 && p->scr[i] != at) i--;
	if (i < 0) return 0;
	const ADResult r = adFlip(&p->d, p->vram + at);
	if (r == kADBusy) { *busy = true; return 0; }
	if (r != kADOk) return 0;
	p->front = i;
	p->askedNS = now;
	return ++p->seq;
}

static inline APDone apDone(APanel *p, uint64_t seq, uint64_t now)
{
	if (!seq || seq != p->seq || p->front < 0 || p->stuck) return kAPDone;
	if (adFlipDone(&p->d)) { p->shown = seq; return kAPDone; }
	if (p->d.dead) return kAPDone;                              // gone: nobody waits for it
	if (now - p->askedNS < kAPGiveUpNS) return kAPWait;
	apStuck(p);
	return kAPStuck;
}

static inline void apHome(APanel *p)
{
	if (p->front < 0) return;
	p->front = -1;
	adHome(&p->d);
}
