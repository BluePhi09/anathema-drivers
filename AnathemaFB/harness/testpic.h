// SPDX-License-Identifier: MIT
// The harness's two test pictures. 0: a frame, colour bars and a grey ramp (for eyes). 1: a value for every pixel that
// depends on its place, all 24 bits in use (for the pipe's checksum: a wrong stride, offset or byte changes it).
#pragma once
#include <stdint.h>

static inline uint32_t testPixel(int pic, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	static const uint32_t bars[8] = {0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0};
	if (pic) {
		uint32_t v = (x + 1) * 0x9E3779B1u ^ (y + 1) * 0x85EBCA77u;
		return ((v ^ v >> 15) * 0xC2B2AE3Du) >> 8;
	}
	if (!x || !y || x == w - 1 || y == h - 1) return 0xffffff;
	return y < h * 3 / 4 ? bars[x * 8 / w] : x * 255 / (w - 1) * 0x010101;
}
