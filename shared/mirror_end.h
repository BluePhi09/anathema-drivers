// When mirroring ends, macOS leaves a black area on the display whose size did not change.
// Seen in 26C62 with a test driver that logs and marks the picture: WindowServer first gives the other display its own size back
// while the mirror set still stands, so it draws the main display with the smaller display's area in it and black around it.
// Then it ends the mirror set and redraws only what changed after that. The black stays until something else draws there.
// A driver can't draw what is missing. It can ask WindowServer to look at the displays again (the connect interrupt, which IOKit
// describes as "demand to check configuration (hardware unchanged)"): it then sets the same modes again and draws both displays
// in full. No display goes away, so no window moves.
// Not at once: asked in the middle of the change, macOS takes the arrangement it has saved, which is still the old one, and undoes
// the change (seen: mirroring on and off in circles). So one second after the last mode set, and once per mirror set.
// One of these per card, for all its outputs (all zero at the start). Host test: tests/mirror_end_test.cpp.
#pragma once
#include <stdint.h>

struct MirrorEnd {
	enum : uint64_t { kQuietNS = 1000000000ull };
	enum : uint32_t { kOutputs = 16 };
	// one word, so that a mode set and the look at it can't see half of it. Low half: outputs macOS has put into a mirror set
	// (kIOMirrorAttribute; it never says when the set ends). High half: of these, the ones that got another mode since
	volatile uint32_t state;
	volatile uint64_t since;       // the last such mode set

	void inMirror(uint32_t output)
	{
		if (output >= kOutputs) return;
		for (uint32_t s = state;; s = state)         // the mode sets before this belong to the start of mirroring: forgotten
			if (__sync_bool_compare_and_swap(&state, s, (s & 0xffff) | 1u << output)) return;
	}
	// only for a mode set that changed the mode
	void newMode(uint32_t output, uint64_t nowNS)
	{
		if (output >= kOutputs || !(state & 1u << output)) return;
		since = nowNS;
		__sync_synchronize();
		__sync_fetch_and_or(&state, 0x10000u << output);
	}
	// Each output asks this now and then for itself. true: raise the connect interrupt on it
	bool due(uint32_t output, uint64_t nowNS)
	{
		const uint32_t s = state, changed = s >> 16, same = s & 0xffff & ~changed;
		if (!changed) return false;
		__sync_synchronize();
		const uint64_t at = since;                   // may be later than nowNS: set on another CPU meanwhile
		if (nowNS < at || nowNS - at < kQuietNS) return false;
		if (same && output != (uint32_t)__builtin_ctz(same)) return false;
		return __sync_bool_compare_and_swap(&state, s, 0u) && same;      // none is the same: all were drawn in full
	}
};
