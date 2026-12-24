// How the display gets back to software drawing when the Metal layer can't draw. With display pipes on and no Metal device the
// screen stays black, so Metal and pipes go off for the rest of the boot and WindowServer composites in software. Two ways:
// the layer's gate (metal/runtime/gate.m) says so from WindowServer by setting the first two keys on AnathemaGA, whatever the
// display's driver is; and AnathemaGA sees by itself that WindowServers with pipes end one after the other (a driver that
// crashes them, a layer from another build that can't say it). C, for both sides.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define kAnaMetalOffKey "AnathemaMetalOff"       // true: no Metal and no pipes from now on
#define kAnaMetalOffWhyKey "AnathemaMetalOffWhy" // the reason with it, in plain words, for the kernel's log
#define kAnaMetalSwitchKey "AnathemaMetalSwitch" // on every AnathemaGA that takes the two above

static inline bool anaMetalSwitchAllowed(uint32_t uid) { return uid == 0 || uid == 88; } // root, _windowserver

// A WindowServer that had pipes has ended and the next one opens them: how the count goes on. One that showed frames for more
// than 20 seconds was fine. Without a single frame the screen was black all the time (about 31 s until it is restarted): two
// of those are enough, three of the others.
static inline uint32_t anaPipeClientsFailed(uint32_t failed, uint64_t frames, uint64_t livedSeconds)
{
	if (frames && livedSeconds >= 20) return 0;
	return failed + (frames ? 2 : 3);
}
static inline bool anaMetalGivenUp(uint32_t failed) { return failed >= 6; }
