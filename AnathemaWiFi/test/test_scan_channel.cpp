/* SPDX-License-Identifier: MIT */
/* Host test: one channel of a scan request against the bytes Linux 7.3.9 sends to a real AX201 (8086:06f0, firmware
 * 77.3cda2a2c, command version 15; recorded 2026-12-23). The band in the flags stops that firmware. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/iwl/iwl_api.h"

static int same(uint8_t ver, uint8_t ch, uint8_t band, int directed, const char *want)
{
	struct iwl_scan_channel_cfg_umac c;
	memset(&c, 0xee, sizeof c);
	iwl_scan_set_channel(&c, ver, ch, band, directed);
	return sizeof c == 8 && !memcmp(&c, want, 8);
}

int main(void)
{
	assert(same(15, 1, PHY_BAND_24, 1, "\x01\0\0\0\x01\x01\x01\0"));
	assert(same(15, 36, PHY_BAND_5, 1, "\x01\0\0\0\x24\0\x01\0"));
	assert(same(15, 13, PHY_BAND_24, 0, "\0\0\0\0\x0d\x01\x01\0"));       /* passive */
	assert(same(17, 1, PHY_BAND_24, 1, "\x01\0\0\x40\x01\0\x01\0"));       /* from iwlwifi's source, not recorded */
	puts("scan channels ok");
	return 0;
}
