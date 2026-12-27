// intel_desk.h: what AnathemaHSW (the engine) and AnathemaFB (the screen) of one Intel graphics device tell each other about the
// desktop. Properties of the PCI device, and one call. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
// Whose desktop is drawn on the chip without any boot argument: the HD 4600 of desktop processors, the only one that ran. The others
// (0416, 041a, 0a16, 0d12) need anhsw=1 anhswclient=3 anfb=33. anfb=0 leaves the display to macOS's own driver, anhsw=0 the engine alone
static inline bool intelDeskDefault(uint16_t device) { return device == 0x0412; }
// AnathemaHSW: true while it is open whether this start draws the desktop on the chip. WindowServer's open waits for it, and so does
// AnathemaAccel with any service of its own on this device (metal_policy.h). There from AnathemaHSW's probe on: every driver of a device
// is probed before one is started, so a framebuffer is never there without it
#define kIntelDeskWait "AnathemaIntelWait"
// AnathemaFB: WindowServer was let through before that was decided, and draws in software for this start
#define kIntelDeskLate "AnathemaIntelLate"
static const uint32_t kIntelDeskWaitMs = 30000;
// callPlatformFunction(kIntelDeskAsk, false, &IntelDesk, ...) on AnathemaFB
#define kIntelDeskAsk "AnathemaIntelDesk2"
// (kIntelDeskMark, false, task, uint32_t *surface, uint64_t *number, start or null): that task's command buffer `number` starts drawing
// into the surface, or has ended (AnaBusyMarks.h). Only WindowServer's count
#define kIntelDeskMark "AnathemaIntelMark"
struct IntelDesk {
	uint64_t serverAt;      // when WindowServer opened the framebuffer (mach time in ns), 0: it doesn't have it
	uint64_t frames;        // of the display pipe, shown since the start
	uint32_t pipe;          // the display pipe was asked for since then
	int pid;
	uint32_t dark;          // no monitor is there: WindowServer draws nothing then
};
