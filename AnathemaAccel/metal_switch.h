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
// The number of this agreement between bundle and kext, on every AnathemaGA that takes the two keys above; it goes up when their
// meaning changes. The gate reads it before it sets anything and looks at the state afterwards: Apple's family answers
// "done" to any property, also in a kext that knows nothing of these.
// on the service that names the layer: true when that is only for programs, drawn by the processor (MetalApps.cpp)
#define kAnaMetalAppsKey "AnathemaMetalApps"
#define kAnaMetalSwitchKey "AnathemaMetalSwitch"
#define kAnaMetalSwitchVersion 1u
static inline bool anaMetalSwitchFits(uint32_t kextSays) { return kextSays >= 1; } // 0: none, a kext from before the switch

static inline bool anaWindowServerUser(uint32_t uid) { return uid == 0 || uid == 88; } // root, _windowserver
// Only the WindowServer that holds the pipes may give up Metal for the whole desktop, not any program of root's: one that merely
// can't read the drivers' folder (a sandboxed daemon) finds no device either.
static inline bool anaMetalSwitchAllowed(uint32_t uid, int pid, int windowServer) { return anaWindowServerUser(uid) && windowServer && pid == windowServer; }

// A WindowServer that had pipes has ended and the next one opens them: how the count goes on. One that showed frames for more
// than 20 seconds was fine. Without a single frame the screen was black all the time (about 31 s until it is restarted): two
// of those are enough, three of the others. One that lived for minutes without a frame had no screen to draw on, or it slept.
static inline uint32_t anaPipeClientsFailed(uint32_t failed, uint64_t frames, uint64_t livedSeconds)
{
	if (livedSeconds >= (frames ? 20 : 120)) return 0;
	return failed + (frames ? 2 : 3);
}
static inline bool anaMetalGivenUp(uint32_t failed) { return failed >= 6; }
