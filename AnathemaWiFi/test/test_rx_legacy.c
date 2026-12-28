/* host test: the 8000 family's received frames (src/iwl/rx_legacy.h), a PHY notification and then the MPDU with its
 * status word behind the frame; every length is the device's and is checked */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/iwl/rx_legacy.h"

static int fails;
#define T(c, what) do { if (!(c)) { fails++; printf("FAIL %s\n", what); } } while (0)

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

int main(void)
{
	uint8_t phy[ANX_RX_PHY_LEN] = { 0 }, m[4 + 32 + 4] = { 32 };
	struct anx_rx_legacy_phy in = { 0 };
	struct anx_rx_legacy_frame out;
	const uint32_t good = ANX_RXL_CRC_OK | ANX_RXL_OVERRUN_OK;

	put32(m + 36, good);
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_MALFORMED, "a frame before any PHY information");
	put32(phy + 4, 0x11223344);
	phy[22] = 36;
	phy[28] = 60; phy[29] = 48;
	anx_rx_legacy_take_phy(&in, phy, sizeof phy);
	T(in.valid && in.channel == 36 && in.rssi == -48 && in.gp2 == 0x11223344, "PHY information");
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_OK && out.f == m + 4 && out.len == 32 && out.status == good &&
	    out.channel == 36 && out.rssi == -48 && out.gp2 == 0x11223344, "a frame");

	for (uint32_t n = 0; n < sizeof m; n++)
		T(anx_rx_legacy_mpdu(&in, m, n, &out) == ANX_RXL_MALFORMED, "a packet cut short");
	m[0] = 33;
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_MALFORMED, "the status word would lie outside");
	m[0] = 23;
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_MALFORMED, "shorter than a header");
	m[0] = 0xff; m[1] = 0xff;
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_MALFORMED, "a huge byte count");
	m[0] = 32; m[1] = 0;

	put32(m + 36, ANX_RXL_OVERRUN_OK);
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_BAD_CRC, "bad CRC");
	put32(m + 36, ANX_RXL_CRC_OK);
	T(anx_rx_legacy_mpdu(&in, m, sizeof m, &out) == ANX_RXL_BAD_CRC, "overrun");
	put32(m + 36, good | ANX_RXL_SEC_CCM | ANX_RXL_DEC_DONE | ANX_RXL_MIC_OK | 0x1f000000);
	T(!anx_rx_legacy_mpdu(&in, m, sizeof m, &out) && out.status == (good | ANX_RXL_SEC_CCM | ANX_RXL_DEC_DONE |
	    ANX_RXL_MIC_OK), "decrypted CCMP");
	put32(m + 36, good | 1u << 8 | ANX_RXL_DEC_DONE | ANX_RXL_MIC_OK);
	T(!anx_rx_legacy_mpdu(&in, m, sizeof m, &out) && !(out.status & (ANX_RXL_DEC_DONE | ANX_RXL_MIC_OK)),
	    "another cipher does not count as decrypted");

	phy[1] = 21;
	anx_rx_legacy_take_phy(&in, phy, sizeof phy);
	T(!in.valid, "too many configured PHY words");
	phy[1] = 0; phy[23] = 1;
	anx_rx_legacy_take_phy(&in, phy, sizeof phy);
	T(!in.valid, "a channel over 255");
	phy[23] = 0;
	anx_rx_legacy_take_phy(&in, phy, sizeof phy - 1);
	T(!in.valid, "short PHY information");

	/* anything at all, each in a buffer of exactly its size so that the sanitizer sees a read past it */
	srand(8265);
	for (int i = 0; i < 200000; i++) {
		uint32_t pn = rand() % 100, mn = rand() % 100;
		uint8_t *p = malloc(pn ? pn : 1), *q = malloc(mn ? mn : 1);
		for (uint32_t k = 0; k < pn; k++) p[k] = rand();
		for (uint32_t k = 0; k < mn; k++) q[k] = rand();
		if (pn > 23 && i % 2) { p[1] %= 21; p[23] = 0; }
		if (mn > 1 && i % 3) { q[0] %= 100; q[1] = 0; }
		if (i % 4) anx_rx_legacy_take_phy(&in, p, pn);
		if (!anx_rx_legacy_mpdu(&in, q, mn, &out)) {
			volatile uint8_t sum = 0;
			T(out.len >= 24 && out.f == q + 4 && out.len + 8 <= mn, "fuzz: bounds");
			for (uint32_t k = 0; k < out.len; k++) sum += out.f[k];
		}
		free(p); free(q);
	}
	printf("%s: 8000 family receive\n", fails ? "FAILED" : "ok");
	return fails != 0;
}
