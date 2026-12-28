// SPDX-License-Identifier: MIT
// The gamma table macOS hands to a framebuffer (IOFramebuffer::setGammaTable), for every graphics driver of ours: read into one form,
// brought to the length and depth a chip takes, and the rules for which table counts. No IOKit, no memory asked for, no floating point.
// Host test: shared/tests/colour_table_test.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>

struct AnaRamp {
	static const uint32_t kSize = 1024;
	uint16_t v[3][kSize];           // red, green, blue: what 0..1 in kSize steps becomes, 0..65535
	bool active;                    // it changes something, at 10 bits a colour

	static uint16_t plain(uint32_t i) { return (uint16_t)((i * 65535u + (kSize - 1) / 2) / (kSize - 1)); }
	void identity()
	{
		for (uint32_t c = 0; c < 3; c++) for (uint32_t i = 0; i < kSize; i++) v[c][i] = plain(i);
		active = false;
	}
	// `count` entries for red, then green, then blue (or one row for all three), one or two bytes each. false: no table we understand
	// (none, too short, odd widths), and nothing is changed.
	bool set(uint32_t channels, uint32_t count, uint32_t width, const void *data)
	{
		if ((channels != 1 && channels != 3) || count < 2 || count > 65536 || !width || width > 16 || !data) return false;
		const uint32_t full = (1u << width) - 1;
		active = false;
		for (uint32_t c = 0; c < 3; c++) {
			const uint32_t base = channels == 3 ? c * count : 0;
			for (uint32_t i = 0; i < kSize; i++) {
				const uint32_t at = i * (count - 1), k = at / (kSize - 1), f = at % (kSize - 1);        // the straight line between two entries
				const uint64_t a = entry(data, width, full, base + k), b = f ? entry(data, width, full, base + k + 1) : a;
				const uint64_t sum = a * (kSize - 1 - f) + b * f, den = (uint64_t)full * (kSize - 1);
				v[c][i] = (uint16_t)((sum * 65535 + den / 2) / den);
				if (to(v[c][i], 10) != i) active = true;
			}
		}
		return true;
	}
	// whatever is drawn, nothing of it is seen: under 2 % at full white
	bool black() const
	{
		for (uint32_t c = 0; c < 3; c++) for (uint32_t i = 0; i < kSize; i++) if (v[c][i] >= 1311) return false;
		return true;
	}
	static uint32_t to(uint32_t x, uint32_t bits) { return (x * ((1u << bits) - 1) + 32767) / 65535; }     // bits: 1..16
	// entry i of a chip's table of n entries
	uint16_t at(uint32_t c, uint32_t i, uint32_t n) const
	{
		if (n < 2 || i >= n) return v[c][kSize - 1];
		const uint32_t p = i * (kSize - 1), k = p / (n - 1), f = p % (n - 1);
		return !f ? v[c][k] : (uint16_t)((v[c][k] * (uint64_t)(n - 1 - f) + v[c][k + 1] * (uint64_t)f + (n - 1) / 2) / (n - 1));
	}

private:
	static uint32_t entry(const void *d, uint32_t width, uint32_t full, uint32_t i)
	{
		const uint32_t e = width > 8 ? ((const uint16_t *)d)[i] : ((const uint8_t *)d)[i];
		return e < full ? e : full;
	}
};

// Which table counts. T is an AnaRamp or something made of one. The caller holds a lock around every call; times in us, from any start.
template <class T> struct AnaColourRules {
	static const uint32_t kStandUS = 300000;
	static const uint32_t kBlackUS = 20000000;     // longer than macOS lets a program hold a fade (15 s)
	T next;                         // the one that counts
	T stood;                        // the last one that stood for a while and was not black
	uint64_t at;                    // when `next` came
	bool woke;                      // none has come since the machine woke
	bool left;                      // the display went to sleep with the black one, and none has come since
	bool lit;

	void keep(uint64_t now) { if (age(now) >= kStandUS && !next.black()) stood = next; }
	void init() { next.identity(); stood.identity(); at = 0; woke = left = false; lit = true; }
	uint64_t age(uint64_t now) const { return now > at ? now - at : 0; }
	// macOS makes the screen black before it sleeps, and after a wake the kernel gives the last table again, that black one. The
	// program's table that ends it comes about a second later, but not always: in 22 of 50 wakes of a VM the screen's table was still
	// black after 12 s, whether we carry tables out or not. So this black is not taken: the last table that stood counts.
	bool set(uint32_t channels, uint32_t count, uint32_t width, const void *data, bool kernel, uint64_t now)
	{
		keep(now);
		if (!next.set(channels, count, width, data)) return false;
		if (woke && kernel && next.black()) next = stood;
		woke = left = false;
		at = now;
		return true;
	}
	void awake() { woke = true; }
	// When only the display sleeps the kernel repeats nothing at the wake: the black table from before just stays, and the program's next
	// one can be missing here too (2 of 110 wakes). A black table that comes while the display is asleep is meant.
	bool setLit(bool yes, uint64_t now)                 // true: `next` is another one now
	{
		keep(now);
		const bool back = yes && left;
		if (back) next = stood;
		if (back || (yes && !lit)) at = now;        // a black one gets its time from the moment it can be seen
		left = !yes && next.black();
		lit = yes;
		return back;
	}
	// A black table nobody takes back (its program died) does not stay for ever. true: `next` is another one now
	bool tooDark(uint64_t now)
	{
		if (!lit || age(now) < kBlackUS || !next.black()) return false;
		next = stood;
		at = now;
		return true;
	}
};
