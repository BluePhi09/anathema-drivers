// SPDX-License-Identifier: MIT
// Copyright (c) 2006-2020 Intel Corporation (the parts from i915, see below)
//
// Gen9 (Skylake, Kaby Lake, Coffee Lake, Comet Lake) numbers for idisp: the seam where its mode sets go.
// NOT TESTED ON HARDWARE and not used by the driver: idCanSetModes() is false for Gen9. What idisp.cpp still needs for it:
// DPLL_CTRL1/2 and CFGCR1/2 in place of WRPLL and PORT_CLK_SEL, watermarks with a data buffer split (DDB), PLANE_* and
// PS_* registers for plane and scaler, bit 8+ interrupts (GEN8_DE_*), and the DDI buffer "iboost" from the VBT.
// PLL maths and buffer table follow i915's intel_dpll_mgr.c and intel_ddi_buf_trans.c (MIT, notice in idisp.cpp).
#pragma once
#include <stdint.h>

struct IDGen9Pll { uint32_t cfgcr1, cfgcr2; };       // DPLL_CFGCR1 / CFGCR2 of an HDMI clock

// DCO = clock * 5 * divider, within -6 % .. +1 % of 8.4, 9.0 or 9.6 GHz; even dividers are preferred. 24 MHz reference.
static inline bool idGen9Wrpll(uint32_t kHz, IDGen9Pll *out)
{
	static const uint8_t div[2][36] = {
		{4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98},
		{3, 5, 7, 9, 15, 21, 35},
	};
	static const uint64_t centre[3] = {8400000000ULL, 9000000000ULL, 9600000000ULL};
	uint64_t afe = (uint64_t)kHz * 5000, best = ~0ULL;
	*out = IDGen9Pll{};                               // a refused clock leaves no values behind
	uint32_t p = 0, c = 0;
	for (int odd = 0; odd < 2 && !p; odd++)
		for (uint32_t k = 0; k < 3; k++)
			for (uint8_t d : div[odd]) {
				if (!d) break;
				uint64_t dco = d * afe, diff = dco >= centre[k] ? dco - centre[k] : centre[k] - dco;
				uint64_t dev = 10000 * diff / centre[k];
				if (dev < best && dev < (dco >= centre[k] ? 100 : 600)) { best = dev; p = d; c = k; }
			}
	if (!p) return false;
	uint32_t p0, p1 = 1, p2, h = p / 2;               // divider = P * Q * K
	if (p & 1) { p0 = p == 5 ? 5 : p % 7 ? 3 : 7; p2 = p / p0; }
	else if (h == 2 || h == 3 || h == 5) { p0 = 2; p2 = h; }
	else { p2 = 2; p0 = !(h % 2) ? 2 : !(h % 3) ? 3 : 7; p1 = h / p0; }
	if (p0 == 5) return false;                        // P has no 5: i915 warns here too
	uint32_t pdiv = p0 == 7 ? 4 : p0 - 1, kdiv = p2 == 5 ? 0 : p2 == 1 ? 3 : p2 - 1;
	uint64_t dco = (uint64_t)p * afe;
	uint32_t whole = (uint32_t)(dco / 24000000), frac = (uint32_t)((dco / 24 - (uint64_t)whole * 1000000) * 0x8000 / 1000000);
	out->cfgcr1 = 1u << 31 | frac << 9 | whole;
	out->cfgcr2 = p1 << 8 | (p1 != 1 ? 1u << 7 : 0) | kdiv << 5 | pdiv << 2 | (c == 0 ? 3u : c == 1 ? 1u : 0u);
	return true;
}

// DDI_BUF_TRANS for HDMI on desktop parts (400 mV .. 1000 mV); i915's default is entry 8
static const uint32_t kIDGen9HDMI[11][2] = {
	{0x00000018, 0x000000AC},
	{0x00005012, 0x0000009D},
	{0x00007011, 0x00000088},
	{0x00000018, 0x000000A1},
	{0x00000018, 0x00000098},
	{0x00004013, 0x00000088},
	{0x80006012, 0x000000CD},
	{0x00000018, 0x000000DF},
	{0x80003015, 0x000000CD},
	{0x80003015, 0x000000C0},
	{0x80000018, 0x000000C0},
};
