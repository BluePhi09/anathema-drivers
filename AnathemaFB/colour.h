// SPDX-License-Identifier: MIT
// The gamma ramp macOS sets on a display (IOFramebuffer::setGammaTable), for screens without such a table in hardware: one
// output byte for each input byte and colour, put on the pixels on their way to the screen. "Invert colors" and Night Shift
// need no more than that; a grey picture needs the colours mixed, which no ramp can do.
#pragma once
#include <stdint.h>
#include <stddef.h>

struct FBColour {
	uint32_t lut[3][256];           // red, green, blue: the byte already at its place in the pixel (0xffRRGGBB)
	bool active;                    // the ramp changes something

	void identity()
	{
		for (uint32_t i = 0; i < 256; i++) { lut[0][i] = i << 16; lut[1][i] = i << 8; lut[2][i] = i; }
		active = false;
	}
	// The table as IOFramebuffer hands it over: `count` entries for red, then green, then blue (or one for all three), one
	// or two bytes each. false: no table we understand, nothing is changed.
	bool set(uint32_t channels, uint32_t count, uint32_t width, const void *data)
	{
		if ((channels != 1 && channels != 3) || count < 2 || count > 65536 || !width || width > 16 || !data) return false;
		const uint32_t full = (1u << width) - 1;
		active = false;
		for (uint32_t c = 0; c < 3; c++) {
			const uint32_t base = channels == 3 ? c * count : 0, shift = 16 - 8 * c;
			for (uint32_t i = 0; i < 256; i++) {
				// between two entries of a table that is not 256 long: the straight line, in 1/255 steps
				const uint32_t at = i * (count - 1), k = at / 255, f = at % 255;
				const uint64_t a = entry(data, width, base + k), b = f ? entry(data, width, base + k + 1) : a;
				const uint64_t v = a * (255 - f) + b * f;                      // 0..255 * full
				uint32_t out = (uint32_t)((v + full / 2) / full);
				if (out > 255) out = 255;
				lut[c][i] = out << shift;
				if (out != i) active = true;
			}
		}
		return true;
	}
	bool black() const              // whatever is drawn, nothing of it is seen
	{
		for (uint32_t c = 0; c < 3; c++) for (uint32_t i = 0; i < 256; i++) if (lut[c][i]) return false;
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
	static uint32_t entry(const void *d, uint32_t width, uint32_t i)
	{
		return width > 8 ? ((const uint16_t *)d)[i] : ((const uint8_t *)d)[i];
	}
};
