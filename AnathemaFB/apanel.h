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
	uint64_t seq, askedNS;    // the last frame, and when it (or the way home) was asked for
	uint64_t shown;           // frames seen on the screen
	uint32_t newest;          // where the newest picture is: the last frame's screen, or the firmware's, where software draws
	bool soft;                // software draws, not the display pipe
	bool going;               // asked for (a frame, or the way home) and not seen on the screen yet
	bool homeNext;            // the way home is to be asked for as soon as the frame asked for is there: the chip takes one at a time
	bool stuck;               // that never came: no more flips, frames are drawn into what is on the screen
	int gaveUp;               // how often
};

static const uint64_t kAPGiveUpNS = 100000000;    // a frame takes 21 ms at 48 Hz
static const uint64_t kAPAgainNS = 1000000000;    // stuck: the way home is asked for again
static const int kAPGiveUps = 5;                  // a chip that takes flips again gets them again, this often

enum APDone { kAPDone, kAPWait, kAPStuck };       // kAPStuck: said once each time

static inline void apInit(APanel *p, uint64_t vram)
{
	p->vram = vram;
	p->home = (uint32_t)(p->d.fwAddr - vram);
	p->n = 0;
	p->front = -1;
	p->seq = p->askedNS = p->shown = 0;
	p->newest = p->home;
	p->soft = true;
	p->going = p->stuck = p->homeNext = false;
	p->gaveUp = 0;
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

static inline void apStuck(APanel *p, uint64_t now)
{
	adHome(&p->d);
	p->homeNext = false;
	p->stuck = p->going = true;
	p->front = -1;
	p->askedNS = now;
	p->gaveUp++;
}

// Has the chip done what it was told last?
static inline APDone apLook(APanel *p, uint64_t now)
{
	if (!p->going) return kAPDone;
	const bool there = adFlipDone(&p->d);
	if (p->d.dead) return kAPDone;                              // gone: nobody waits for it
	if (there && p->homeNext) {
		p->homeNext = false;
		adHome(&p->d);
		p->askedNS = now;
		return kAPWait;
	}
	if (there) {
		p->going = false;
		if (p->front >= 0) p->shown = p->seq;
		return kAPDone;
	}
	if (now - p->askedNS < (p->stuck ? kAPAgainNS : kAPGiveUpNS)) return kAPWait;
	if (!p->stuck) { apStuck(p, now); return kAPStuck; }
	adHome(&p->d);
	p->askedNS = now;
	return kAPWait;
}

// Before a frame is drawn: flips again, once the chip went home after all
static inline void apAgain(APanel *p) { if (p->stuck && !p->going && p->gaveUp < kAPGiveUps) p->stuck = false; }

// The frame drawn at `at` is whole. 0: nothing to wait for (drawn in place, or not taken: *busy, then it is stuck and the frame is to be drawn again)
static inline uint64_t apShow(APanel *p, uint32_t at, uint64_t now, bool *busy)
{
	*busy = false;
	p->soft = false;
	int i = p->stuck ? -1 : p->n - 1;
	while (i >= 0 && p->scr[i] != at) i--;
	if (i >= 0) {
		const ADResult r = adFlip(&p->d, p->vram + at);
		if (r == kADBusy) { *busy = true; apStuck(p, now); return 0; }
		if (r != kADOk) return 0;
	}
	p->newest = at;
	if (i < 0) return 0;
	p->front = i;
	p->askedNS = now;
	p->going = true;
	return ++p->seq;
}

static inline APDone apDone(APanel *p, uint64_t seq, uint64_t now)
{
	const bool its = seq && seq == p->seq && p->front >= 0;
	const APDone d = apLook(p, now);
	return d == kAPWait && !its ? kAPDone : d;
}

// Software draws from now on, in the firmware's screen
static inline void apHome(APanel *p, uint64_t now)
{
	p->soft = true;
	p->newest = p->home;
	if (p->front < 0) return;
	p->front = -1;
	if (p->going) { p->homeNext = true; return; }
	p->going = true;
	p->askedNS = now;
	adHome(&p->d);
}

// Stuck, and the chip shows another picture than the newest one: that has to be copied there, or the screen stands still. Software's
// picture again and again, it goes on drawing; a frame once (apCopied)
static inline bool apBehind(APanel *p, uint32_t *from, uint32_t *to)
{
	ADState s;
	if (!p->stuck || !p->n || adState(&p->d, &s) != kADOk || s.inUse == p->vram + p->newest) return false;
	*from = p->newest;
	for (int i = -1; i < p->n; i++)
		if (s.inUse == p->vram + (*to = i < 0 ? p->home : p->scr[i])) return true;
	return false;                                               // not ours to draw in
}
static inline void apCopied(APanel *p, uint32_t to) { if (!p->soft) p->newest = to; }
