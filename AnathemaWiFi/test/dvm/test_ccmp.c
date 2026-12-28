/* test_ccmp.c: dvm_ccmp_open() against the example in IEEE Std 802.11-2012, M.6.4 (CCMP test vector), and with each of its bits turned over.
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <string.h>
#include "../../src/dvm/dvm_ccmp.h"
int main(void)
{
	static const uint8_t key[16] = { 0xc9, 0x7c, 0x1f, 0x67, 0xce, 0x37, 0x11, 0x85, 0x51, 0x4a, 0x8a, 0x19, 0xf2, 0xbd, 0xd5, 0x2f };
	static const uint8_t f[] = { 0x08, 0x48, 0xc3, 0x2c, 0x0f, 0xd2, 0xe1, 0x28, 0xa5, 0x7c, 0x50, 0x30, 0xf1, 0x84, 0x44, 0x08, 0xab, 0xae, 0xa5, 0xb8, 0xfc, 0xba, 0x80, 0x33,
		0x0c, 0xe7, 0x00, 0x20, 0x76, 0x97, 0x03, 0xb5,
		0xf3, 0xd0, 0xa2, 0xfe, 0x9a, 0x3d, 0xbf, 0x23, 0x42, 0xa6, 0x43, 0xe4, 0x32, 0x46, 0xe8, 0x0c, 0x3c, 0x04, 0xd0, 0x19, 0x78, 0x45, 0xce, 0x0b, 0x16, 0xf9, 0x76, 0x23 };
	static const uint8_t plain[20] = { 0xf8, 0xba, 0x1a, 0x55, 0xd0, 0x2f, 0x85, 0xae, 0x96, 0x7b, 0xb6, 0x2f, 0xb6, 0xcd, 0xa8, 0xeb, 0x7e, 0x78, 0xa0, 0x50 };
	uint8_t g[sizeof f]; int bad = 0, n = 0;
	memcpy(g, f, sizeof f);
	if (!dvm_ccmp_open(key, g, sizeof g) || memcmp(g + 32, plain, 20)) { printf("FAIL the example of the standard\n"); bad++; }
	for (unsigned b = 0; b < 8 * sizeof f; b++) {
		const unsigned at = b / 8, bit = 1u << b % 8;
		/* not covered: subtype bits 4 to 6, second try, power, more data, the time, the sequence number, the reserved part of the cipher header */
		const int open = (at == 0 && (bit & 0x70)) || (at == 1 && (bit & 0x78)) || at == 2 || at == 3 || (at == 22 && (bit & 0xf0)) || at == 23 || at == 26 || at == 27;
		if (open || (at == 0 && (bit & 0x80)) || (at == 1 && (bit & 3))) continue;	/* (another length of the header) */
		memcpy(g, f, sizeof f); g[at] ^= (uint8_t)bit; n++;
		if (dvm_ccmp_open(key, g, sizeof g)) { printf("FAIL bit %u of byte %u may change\n", b % 8, at); bad++; }
	}
	memcpy(g, f, sizeof f); g[1] ^= 8; g[23] ^= 0x10;
	if (!dvm_ccmp_open(key, g, sizeof g)) { printf("FAIL a second try\n"); bad++; }
	for (uint32_t l = 24; l < 40; l++) { memcpy(g, f, sizeof f); if (dvm_ccmp_open(key, g, l)) { printf("FAIL %u bytes\n", l); bad++; } }
	printf("ccmp: %d changed frames refused, %d failed\n", n, bad);
	return bad != 0;
}
