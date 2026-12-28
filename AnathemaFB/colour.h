// SPDX-License-Identifier: MIT
// The gamma ramp macOS sets on a display (IOFramebuffer::setGammaTable), for screens without such a table in hardware: one
// output byte for each input byte and colour, put on the pixels on their way to the screen. "Invert colors" and Night Shift
// need no more than that; a grey picture needs the colours mixed, which no ramp can do.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "../shared/colour_table.h"

struct FBColour : AnaRamp {
	uint32_t lut[3][256];           // red, green, blue: the byte already at its place in the pixel (0xffRRGGBB)
	bool bytes;                     // it changes something at 8 bits a colour (`active`: at the 10 a chip's own table has)

	void identity() { AnaRamp::identity(); pack(); }
	bool set(uint32_t channels, uint32_t count, uint32_t width, const void *data)
	{
		if (!AnaRamp::set(channels, count, width, data)) return false;
		pack();
		return true;
	}
	void row(uint32_t *to, const uint32_t *from, size_t n) const
	{
		for (size_t i = 0; i < n; i++) {
			const uint32_t p = from[i];
			to[i] = (p & 0xff000000u) | lut[0][(p >> 16) & 255] | lut[1][(p >> 8) & 255] | lut[2][p & 255];
		}
	}

private:
	void pack()
	{
		bytes = false;
		for (uint32_t c = 0; c < 3; c++) for (uint32_t i = 0; i < 256; i++) {
			const uint32_t out = to(at(c, i, 256), 8);
			lut[c][i] = out << (16 - 8 * c);
			if (out != i) bytes = true;
		}
	}
};
