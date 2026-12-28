// desk_watch.h: what happens to the desktop on the chip, seen from outside: WindowServer has the framebuffer or not, and pictures came
// through the display pipe or not. The verdicts go into the record (NVClean/src/kext/accelstate.h, whose times these are).
// Header-only, for tests/desk_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include "../shared/intel_desk.h"
#include "../NVClean/src/kext/accelstate.h"

enum HswDeskSays { kDeskNothing, kDeskThere, kDeskGone, kDeskGoneAfterSome, kDeskGood, kDeskPlain, kDeskStuck, kDeskTooSlow };
struct HswDesk {
	uint64_t seen, base, first, firstOpen;
	uint64_t from;                  // the wait for the first picture counts from here: the open, or when a monitor came
	bool here, good, plain, dark;
	int pid;
};
// The first picture needs the Metal layer's shaders translated and compiled once, which takes this chip's compiler up to 88 s. A PC that is
// slow to the first WindowServer gets longer (accelPictureLimitNs)
static const uint64_t kDeskFirstPictureNs = 180000000000ull;

// One chip, up to three screens, and one WindowServer that has them all: what hswDeskLook() is told. A screen without a monitor says
// nothing while another has one
static inline void hswDeskAdd(IntelDesk *all, const IntelDesk &one)
{
	all->frames += one.frames;
	if (!one.serverAt) return;
	const bool first = !all->serverAt;
	if (first || (all->dark && !one.dark)) all->pipe = one.pipe, all->dark = one.dark;
	else if (!one.dark) all->pipe |= one.pipe;
	if (first || one.serverAt < all->serverAt) all->serverAt = one.serverAt, all->pid = one.pid;
}

// It closes them one after the other, and the first opened may go first: still the same WindowServer, not another try
static inline void hswDeskSame(IntelDesk *all, const HswDesk &d, uint32_t screens)
{
	if (screens > 1 && d.here && all->serverAt && all->pid == d.pid) all->serverAt = d.seen;
}

// A command buffer's mark goes to every screen: which of them will show the surface isn't known. tell(i, start) hands it to one.
// ok: a screen has it. A full table anywhere: none keeps it, as with one screen
template <class F> static inline int hswDeskMarkAll(uint32_t n, bool start, int ok, int full, int none, F tell)
{
	int r = none;
	for (uint32_t i = 0; i < n; i++) {
		const int one = tell(i, start);
		if (one == full && start) {
			while (i--) (void)tell(i, false);
			return full;
		}
		if (one == ok || r == none) r = one;
	}
	return r;
}

static inline HswDeskSays hswDeskLook(HswDesk *d, const IntelDesk &now, uint64_t t, const AccelJobs &jobs, uint32_t jobLimitMs)
{
	// Without a monitor WindowServer draws nothing: as good as not there. Else a PC whose monitor is switched on after some minutes, or
	// that is switched off at its button because the screen is black, would lose the chip for that
	const bool dark = now.serverAt && now.dark;
	if (!now.serverAt || dark) {
		const bool was = (d->here || (dark && !d->dark)) && !d->good && !d->plain;
		d->here = false, d->dark = dark;
		return !was ? kDeskNothing : d->first && t - d->first >= kAccelSomeNs ? kDeskGoneAfterSome : kDeskGone;
	}
	if (!d->firstOpen) d->firstOpen = now.serverAt;
	if (!d->here || now.serverAt != d->seen) {
		d->from = d->dark ? t : now.serverAt;
		d->here = true, d->plain = d->dark = false;
		d->seen = now.serverAt, d->pid = now.pid, d->base = now.frames, d->first = 0;
		return d->good ? kDeskNothing : kDeskThere;
	}
	if (now.frames != d->base) {
		if (!d->first) d->first = t;
		if (d->good || t - d->first < kAccelGoodNs) return kDeskNothing;
		d->good = true;
		return kDeskGood;
	}
	if (d->good || d->plain) return kDeskNothing;
	if (now.pipe) {
		const AccelWait w = accelNoPicture(t - d->from, kDeskFirstPictureNs, accelPictureLimitNs(d->firstOpen, kDeskFirstPictureNs), jobs, jobLimitMs);
		return w == kAccelStuck ? kDeskStuck : w == kAccelTooSlow ? kDeskTooSlow : kDeskNothing;
	}
	if (t - d->from < kAccelNoPipeNs) return kDeskNothing;
	d->plain = true;                                // the shared cache or com.apple.CoreDisplay.plist make it draw in software: nothing against the chip
	return kDeskPlain;
}
