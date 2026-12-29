// SPDX-License-Identifier: MIT
// AnaBusyMarks: which IOSurfaces the display server's GPU still draws for a frame. Its Metal reports a command buffer
// "scheduled" at submission, as on a Mac, and marks each surface it writes with the command buffer's submission number
// until the work is done (ANVGPU_TWIN_BUSY / IDLE). The display pipe (AnathemaGA) holds a frame of a busy surface back
// (bounded) instead of showing a half-drawn or old picture, and waits only for the work submitted before the frame:
// later frames' work into the same surface does not hold this one (a count per surface never reached 0 while the GPU
// was behind). The framebuffer answers through "AnathemaFBSurfaceBusy".
// Only a surface the display has asked about lately is taken. Nothing holds back a program that reads any other surface
// with the processor: WindowServer draws the picture of a window (CGWindowListCreateImage) into one, and the program read
// it before the GPU was done, black from the top down. Refused, the caller waits for its GPU before it says "scheduled".
#pragma once
#include <stdint.h>

// who takes the marks behind an AnathemaDisplayMarks service (virtgpu3d.cpp)
class IOService;
struct AnaMarksSide {
	void *card;
	bool (*isServer)(void *card, const void *task);
	int (*busy)(void *card, uint32_t sid, uint64_t seq, bool start);      // an IOReturn
};
IOService *anaMarksPublish(IOService *fb, const AnaMarksSide &side);        // terminate and release it at the end; null: none

// One mark per (surface, submission number) outstanding. Not locked: the provider holds its own lock around every
// call. `now` and `stale` are mach_absolute_time units; a mark older than `stale` (a server that died or lost an IDLE)
// counts as gone, so it cannot hold the display back for good.
struct AnaBusyMarks {
	enum : uint32_t { kN = 64 };
	struct { uint32_t sid; uint64_t seq, at; } m[kN];
	enum : uint32_t { kShown = 16, kShownStales = 10 };      // (several displays with three surfaces each)
	struct { uint32_t sid; uint64_t at; } shown[kShown];       // the surfaces of the last frames
	void reset()
	{
		for (auto &e : m) e = {};
		for (auto &e : shown) e = {};
	}
	void noteShown(uint32_t sid, uint64_t now)
	{
		uint32_t at = 0;
		for (uint32_t i = 0; i < kShown; i++) {
			if (shown[i].sid == sid) { at = i; break; }
			if (shown[i].at < shown[at].at) at = i;
		}
		shown[at] = {sid, now};
	}
	// (IOSurface ids are used again: not for ever)
	bool isShown(uint32_t sid, uint64_t now, uint64_t stale) const
	{
		for (auto &e : shown) if (e.sid == sid && sid) return now - e.at < stale * kShownStales;
		return false;
	}
	bool live(uint32_t i, uint64_t now, uint64_t stale) const { return m[i].sid && now - m[i].at < stale; }
	// false: not a surface of the display, or no room (the caller waits for its GPU instead)
	bool add(uint32_t sid, uint64_t seq, uint64_t now, uint64_t stale)
	{
		return isShown(sid, now, stale) && put(sid, seq, now, stale);
	}
	// without asking whether it is shown: for a driver with marks per display, where another display has shown it. false: no room
	bool put(uint32_t sid, uint64_t seq, uint64_t now, uint64_t stale)
	{
		for (uint32_t i = 0; i < kN; i++)
			if (!live(i, now, stale)) {
				m[i] = {sid, seq, now};
				return true;
			}
		return false;
	}
	void remove(uint32_t sid, uint64_t seq)
	{
		for (auto &e : m)
			if (e.sid == sid && e.seq == seq) {
				e = {};
				return;
			}
	}
	// *mark 0 in: a frame of sid comes. Takes a mark (the newest number outstanding for sid, 0 if none), says whether there is one;
	// *mark not 0 in: whether a number <= *mark is still outstanding.
	bool busy(uint32_t sid, uint64_t *mark, uint64_t now, uint64_t stale)
	{
		const uint64_t before = *mark;
		if (sid && !before) noteShown(sid, now);
		bool any = false;
		for (uint32_t i = 0; sid && i < kN; i++) {
			if (m[i].sid != sid || !live(i, now, stale)) continue;
			if (!before) {
				any = true;
				if (m[i].seq > *mark) *mark = m[i].seq;
			} else if (m[i].seq <= before)
				return true;
		}
		return any;
	}
};
