/* SPDX-License-Identifier: MIT */
/* Exercise the display guard against independent CPU and GPU windows. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../lkpi/xkpi_fbguard.h"

#define MIB (1ULL << 20)

int main(void)
{
	struct xkpi_fbguard_in in = {0};
	struct xkpi_fbguard_out out;
	in.vram_size = 24576 * MIB;
	in.bar0_size = 256 * MIB;
	in.bar0_base = 0x900000000ULL;
	in.fb_base_mc = 0x8000000000ULL;
	in.gop_addr = in.bar0_base + 224 * MIB;
	in.gop_size = 32 * MIB;
	assert(xkpi_fbguard_plan(&in, &out) && out.gop_counted && out.reserve_end == 256 * MIB);
	/* The device owns enough VRAM, but the CPU cannot see the last page. */
	in.gop_size += 4096;
	assert(!xkpi_fbguard_plan(&in, &out) && !out.ok);
	in.gop_addr = in.bar0_base - 4096;
	assert(!xkpi_fbguard_plan(&in, &out));
	in.gop_addr = in.bar0_base + in.bar0_size;
	assert(xkpi_fbguard_plan(&in, &out) && !out.gop_counted);
	/* Another GPU owns the boot display. Only the UMA scanout needs space. */
	in.vram_size = 512 * MIB;
	in.aper_base = 0x700000000ULL;
	in.pipe[0] = xkpi_fbguard_decode(0, 8, (2160u << 16) | 3840, 4095, 0, 0x80, 1);
	assert(xkpi_fbguard_plan(&in, &out) && !out.gop_counted && out.reserve_end == 4096ULL * 2160 * 4);
	in.gop_addr = in.aper_base + 64 * MIB;
	in.gop_size = 16 * MIB;
	assert(xkpi_fbguard_plan(&in, &out) && out.gop_counted && out.reserve_end == 80 * MIB);
	in.gop_addr = UINT64_MAX - 1;
	assert(!xkpi_fbguard_plan(&in, &out));
	in.gop_size = 0;
	in.pipe[0].addr = in.fb_base_mc - 4096;
	assert(!xkpi_fbguard_plan(&in, &out));
	in.pipe[0].addr = in.fb_base_mc;
	in.pipe[0].width = 0;
	assert(!xkpi_fbguard_plan(&in, &out));
	in.pipe[0].width = 3840;
	in.pipe[0].height = UINT32_MAX;
	in.pipe[0].pitch = UINT32_MAX;
	assert(!xkpi_fbguard_plan(&in, &out));
	puts("Radeon desktop display guard passed");
	return 0;
}
