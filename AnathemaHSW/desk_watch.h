// desk_watch.h: what happens to the desktop on the chip, seen from outside: WindowServer has the framebuffer or not, and pictures came
// through the display pipe or not. The verdicts go into the record (NVClean/src/kext/accelstate.h, whose times these are).
// Header-only, for tests/desk_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include "../shared/intel_desk.h"
#include "../NVClean/src/kext/accelstate.h"

enum HswDeskSays { kDeskNothing, kDeskThere, kDeskGone, kDeskGoneAfterSome, kDeskGood, kDeskPlain, kDeskStuck, kDeskTooSlow };
struct HswDesk {
	uint64_t seen, base, first, firstOpen;
	bool here, good, plain;
};
// The first picture needs the Metal layer's shaders translated and compiled once, which takes this chip's compiler up to 88 s. A PC that is
// slow to the first WindowServer gets longer (accelPictureLimitNs)
static const uint64_t kDeskFirstPictureNs = 180000000000ull;

static inline HswDeskSays hswDeskLook(HswDesk *d, const IntelDesk &now, uint64_t t, const AccelJobs &jobs, uint32_t jobLimitMs)
{
	if (!now.serverAt) {
		const bool was = d->here && !d->good && !d->plain;
		d->here = false;
		return !was ? kDeskNothing : d->first && t - d->first >= kAccelSomeNs ? kDeskGoneAfterSome : kDeskGone;
	}
	if (!d->firstOpen) d->firstOpen = now.serverAt;
	if (!d->here || now.serverAt != d->seen) {
		d->here = true, d->plain = false;
		d->seen = now.serverAt, d->base = now.frames, d->first = 0;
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
		const AccelWait w = accelNoPicture(t - d->seen, kDeskFirstPictureNs, accelPictureLimitNs(d->firstOpen, kDeskFirstPictureNs), jobs, jobLimitMs);
		return w == kAccelStuck ? kDeskStuck : w == kAccelTooSlow ? kDeskTooSlow : kDeskNothing;
	}
	if (t - d->seen < kAccelNoPipeNs) return kDeskNothing;
	d->plain = true;                                // the shared cache or com.apple.CoreDisplay.plist make it draw in software: nothing against the chip
	return kDeskPlain;
}
