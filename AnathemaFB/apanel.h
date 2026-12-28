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
	uint64_t seq;             // the last frame
	uint64_t lookNS, waitNS;  // the last look at the flip under way, and how long it has been watched (apLook)
	uint64_t stuckNS;         // when flips were given up last
	uint64_t pauseNS;         // how long until the next try once that happened too often
	uint64_t shown;           // frames seen on the screen
	uint32_t newest;          // where the newest picture is: the last frame's screen, or the firmware's, where software draws
	bool soft;                // software draws, not the display pipe
	bool going;               // asked for (a frame, or the way home) and not seen on the screen yet
	bool homeNext;            // the way home is to be asked for as soon as the frame asked for is there: the chip takes one at a time
	bool stuck;               // that never came: no more flips, frames are drawn into what is on the screen
	int gaveUp, good;         // how often, less one for every kAPForgive frames that came since (good: counts them)
	int gaveUps;              // how often ever, for the log
	bool off;                 // the screen is off (display sleep): the chip shows a black screen of ours, frames are drawn into the others and wait for apOn
};

static const uint64_t kAPStepNS = 20000000;       // a longer time between two looks counts as this much
static const uint64_t kAPGiveUpNS = 100000000;    // a frame takes 21 ms at 48 Hz
static const uint64_t kAPAgainNS = 1000000000;    // stuck: the way home is asked for again
static const int kAPGiveUps = 5;                  // a chip that takes flips again gets them again, this often
static const int kAPForgive = 600;                // good frames that make up for one time
static const uint64_t kAPRetryNS = 2000000000;    // after the last time: one more try this much later, then after twice as long each time
static const uint64_t kAPRetryMaxNS = 60000000000;

enum APDone { kAPDone, kAPWait, kAPStuck };       // kAPStuck: said once each time

static inline void apInit(APanel *p, uint64_t vram)
{
	p->vram = vram;
	p->home = (uint32_t)(p->d.fwAddr - vram);
	p->n = 0;
	p->front = -1;
	p->seq = p->lookNS = p->waitNS = p->stuckNS = p->shown = 0;
	p->newest = p->home;
	p->soft = true;
	p->going = p->stuck = p->homeNext = p->off = false;
	p->gaveUp = p->good = p->gaveUps = 0;
	p->pauseNS = kAPRetryNS;
}

static inline void apAsked(APanel *p, uint64_t now) { p->lookNS = now; p->waitNS = 0; }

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
	apAsked(p, now);
	p->stuckNS = now;
	p->gaveUp++;
	p->gaveUps++;
	p->good = 0;
}

// Has the chip done what it was told last? Only time in which somebody looked counts: when the host of a virtual machine (or whatever holds the
// processor or the bus) is away for 100 ms between asking and looking, the flip has had no chance yet, and is as good as any
static inline APDone apLook(APanel *p, uint64_t now)
{
	if (!p->going) return kAPDone;
	const bool there = adFlipDone(&p->d);
	if (p->d.dead) return kAPDone;                              // gone: nobody waits for it
	const uint64_t dt = now > p->lookNS ? now - p->lookNS : 0;
	p->waitNS += dt < kAPStepNS ? dt : kAPStepNS;
	p->lookNS = now;
	if (there && p->homeNext) {
		p->homeNext = false;
		adHome(&p->d);
		apAsked(p, now);
		return kAPWait;
	}
	if (there) {
		p->going = false;
		if (p->front >= 0) {
			p->shown = p->seq;
			if (p->gaveUp && ++p->good >= kAPForgive) { p->gaveUp--; p->good = 0; p->pauseNS = kAPRetryNS; }
		}
		return kAPDone;
	}
	if (p->waitNS < (p->stuck ? kAPAgainNS : kAPGiveUpNS)) return kAPWait;
	if (!p->stuck) { apStuck(p, now); return kAPStuck; }
	adHome(&p->d);
	apAsked(p, now);
	return kAPWait;
}

// Before a frame is drawn: flips again, once the chip went home after all. A chip that took none for a while is asked less and less often: each try holds
// the picture for 100 ms. One whose registers gave no sense isn't tried but looked at every 2 s: it may be well again as soon as they do
static inline void apAgain(APanel *p, uint64_t now)
{
	if (!p->stuck || p->going) return;
	if (p->gaveUp >= kAPGiveUps && now - p->stuckNS >= p->pauseNS) {
		if (!adSteady(&p->d)) { p->stuckNS = now; p->pauseNS = kAPRetryNS; return; }
		p->gaveUp = kAPGiveUps - 1;
		p->pauseNS = p->pauseNS * 2 < kAPRetryMaxNS ? p->pauseNS * 2 : kAPRetryMaxNS;
	}
	if (p->gaveUp < kAPGiveUps) p->stuck = false;
}

// The frame drawn at `at` is whole. 0: nothing to wait for (drawn in place, or not taken: *busy, then it is stuck and the frame is to be drawn again)
static inline uint64_t apShow(APanel *p, uint32_t at, uint64_t now, bool *busy)
{
	*busy = false;
	p->soft = false;
	if (p->off) { p->newest = at; return 0; }                   // apOn shows it
	int i = p->stuck ? -1 : p->n - 1;
	while (i >= 0 && p->scr[i] != at) i--;
	if (i >= 0) {
		const ADResult r = adFlip(&p->d, p->vram + at);
		if (r == kADBusy) { *busy = true; apStuck(p, now); return 0; }
		if (r != kADOk) { p->newest = at; return 0; }           // the card is silent: apBack shows it
	}
	p->newest = at;
	if (i < 0) return 0;
	p->front = i;
	apAsked(p, now);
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
	apAsked(p, now);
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

// The screen off: the lamp, and a black picture for a panel whose lamp has another switch. No blanking of the pipe, no timing, no link. The caller has
// waited for the flip under way and made the screen at `black` black (apTarget's, if it is one of ours: apBlack). Then look until that is there
// The card gives no sense: the frame is kept in a screen that wasn't shown last, for apBack. Never waited for
static inline bool apSpare(const APanel *p, uint32_t *at)
{
	if (!p->d.dead || !p->n) return false;
	int to = -1;
	for (int i = 0; i < p->n; i++)
		if (i != p->front && (to < 0 || p->scr[to] == p->newest)) to = i;
	if (to < 0) return false;
	*at = p->scr[to];
	return true;
}

// Where the black one goes: never over the newest picture, that is to come back
static inline bool apDark(APanel *p, uint32_t *at)
{
	ADState s;
	if (!apTarget(p, at)) return false;
	if (p->stuck || *at != p->newest || adState(&p->d, &s) != kADOk) return true;
	for (int i = 0; i < p->n; i++)
		if (p->scr[i] != p->newest && s.inUse != p->vram + p->scr[i] && !(p->going && i == p->front)) *at = p->scr[i];
	return true;
}

static inline bool apBlack(const APanel *p, uint32_t at) { return !p->stuck && at != p->newest && at != p->home; }
static inline bool apOff(APanel *p, uint32_t black, uint64_t now)      // false: the lamp is still to be done
{
	if (p->off) return true;
	p->off = true;
	p->homeNext = false;
	p->front = -1;
	const bool dark = adLamp(&p->d, false);
	if (!apBlack(p, black)) return dark;
	apAsked(p, now);
	p->going = true;
	if (adFlip(&p->d, p->vram + black) == kADBusy) apStuck(p, now);
	return dark;
}

// On again, still without the lamp: the newest picture is asked for, whoever drew it meanwhile. Then look until that is there, then adLamp
static inline void apOn(APanel *p, uint64_t now)
{
	ADState s;
	if (!p->off) return;
	p->off = p->homeNext = false;
	if (p->stuck || adState(&p->d, &s) != kADOk) return;        // stuck: apBehind copies it
	p->front = -1;
	for (int i = 0; i < p->n; i++) if (p->scr[i] == p->newest) p->front = i;
	p->seq++;                                                   // nobody waits for a frame from before
	apAsked(p, now);
	p->going = true;
	if (s.inUse != p->vram + p->newest && adFlip(&p->d, p->vram + p->newest) == kADBusy) apStuck(p, now);
}
// The card gave no answer for a while and was given up (dead). Does it answer again, with the same picture's settings and a screen of ours or the
// firmware's? Then it goes on, with the newest picture. A card that lost its settings shows no picture to take over: that is for the firmware
static inline bool apBack(APanel *p, uint64_t now)
{
	ADisp d = p->d;
	const uint32_t fwFlip = d.fwFlip, fwLamp = d.fwLamp;
	if (!d.dead || adTakeOver(&d) != kADOk || d.pipe != p->d.pipe || d.strideBytes != p->d.strideBytes || d.mode.srcW != p->d.mode.srcW || d.mode.srcH != p->d.mode.srcH) return false;
	bool ours = d.fwAddr == p->d.fwAddr;
	for (int i = 0; i < p->n; i++) ours = ours || d.fwAddr == p->vram + p->scr[i];
	if (!ours) return false;
	d.fwAddr = p->d.fwAddr;
	d.fwFlip = fwFlip;
	d.fwLamp = fwLamp;
	d.mode = p->d.mode;
	p->d = d;
	p->stuck = false;
	if (p->off) return true;                                    // apOn does the rest
	p->off = true;
	apOn(p, now);
	return true;
}
static inline void apCopied(APanel *p, uint32_t to) { if (!p->soft) p->newest = to; }
