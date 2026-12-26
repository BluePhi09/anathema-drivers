#pragma once
#include "fbmode.h"
#include <string.h>

// An EDID (1.4, 128 bytes) for a screen that has none, modes[0] preferred. What macOS needs from it is the physical size:
// without one it takes 72 dpi for the first mode, so a list that also has 3840x2160 looks like a Retina panel and the
// desktop comes up at double size. Here the largest mode listed has 96 dpi, so none looks dense.
static inline void edidMake(uint8_t *e, const FBMode *modes, uint32_t n)
{
	uint32_t w = 0, h = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (modes[i].srcW > w) w = modes[i].srcW;
		if (modes[i].srcH > h) h = modes[i].srcH;
	}
	const uint32_t mmW = w * 254 / 960 < 2550 ? w * 254 / 960 : 2550, mmH = h * 254 / 960 < 2550 ? h * 254 / 960 : 2550;
	static const uint8_t head[54] = {
		0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0,
		0x62, 0xcd, 1, 0, 0, 0, 0, 0, 1, 36,             // maker XVM (nobody's in the PnP list), model 1, no serial number, 2026
		1, 4, 0xa5, 0, 0, 120, 0x06,                     // digital, 8 bits, size below, gamma 2.2, sRGB, the first timing is the native one
		0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, // sRGB's primaries
		0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,    // no established or standard timings
	};
	memset(e, 0, 128);
	memcpy(e, head, sizeof(head));
	e[21] = (uint8_t)((mmW + 9) / 10);
	e[22] = (uint8_t)((mmH + 9) / 10);
	const FBMode &m = modes[0];
	const uint32_t clk = m.pclkKHz / 10;
	uint8_t *d = e + 54;
	if (clk && clk <= 0xffff && m.hActive < 4096 && m.vActive < 4096 && m.hBlank < 4096 && m.vBlank < 4096) { // else it says no timing at all
		const uint8_t t[18] = {
			(uint8_t)clk, (uint8_t)(clk >> 8), (uint8_t)m.hActive, (uint8_t)m.hBlank, (uint8_t)((m.hActive >> 8) << 4 | m.hBlank >> 8),
			(uint8_t)m.vActive, (uint8_t)m.vBlank, (uint8_t)((m.vActive >> 8) << 4 | m.vBlank >> 8), (uint8_t)m.hSyncOff, (uint8_t)m.hSyncW,
			(uint8_t)(m.vSyncOff << 4 | (m.vSyncW & 15)), (uint8_t)((m.hSyncOff >> 8) << 6 | (m.hSyncW >> 8) << 4 | (m.vSyncOff >> 4) << 2 | m.vSyncW >> 4),
			(uint8_t)mmW, (uint8_t)mmH, (uint8_t)((mmW >> 8) << 4 | mmH >> 8), 0, 0, 0x18};
		memcpy(d, t, sizeof(t));
	} else d[3] = 0x10;                                      // an unused descriptor
	d += 18;
	d[3] = 0xfc;                                             // the name
	memcpy(d + 5, "VM Display\n  ", 13);
	d[18 + 3] = d[36 + 3] = 0x10;
	uint8_t sum = 0;
	for (int i = 0; i < 127; i++) sum += e[i];
	e[127] = (uint8_t)-sum;
}
