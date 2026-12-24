/* Host test of src/iwl/rx_frame.h: where the padding of a received frame is, and repeated frames.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <string.h>
#include "../src/iwl/rx_frame.h"

static int fails;
static void check(int ok, const char *what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	fails += !ok;
}
static const uint8_t *frame(uint8_t fc0, uint8_t fc1, uint16_t seq, uint8_t tid, int group)
{
	static uint8_t f[40];
	memset(f, 0, sizeof f);
	f[0] = fc0; f[1] = fc1; f[4] = group ? 0xff : 0x02; f[22] = (uint8_t)(seq << 4); f[23] = (uint8_t)(seq >> 4); f[24] = tid;
	return f;
}

int main(void)
{
	uint16_t last[ANX_RX_SEQ_COUNTS];

	check(anx_rx_rssi(37, 45) == -37 && anx_rx_rssi(45, 37) == -37, "signal: the stronger antenna");
	check(anx_rx_rssi(127, 45) == -45 && anx_rx_rssi(0, 45) == -45, "signal: antenna A was not listening");
	check(anx_rx_rssi(45, 127) == -45 && anx_rx_rssi(45, 0) == -45, "signal: antenna B was not listening");
	check(anx_rx_rssi(127, 127) == -127 && anx_rx_rssi(0, 0) == -127, "signal: neither knows");
	check(anx_rx_pad_at(frame(0x08, 0x02, 1, 0, 0), 0) == 24, "plain data: after the header");
	check(anx_rx_pad_at(frame(0x88, 0x02, 1, 0, 0), 0) == 26, "QoS data: after the longer header");
	check(anx_rx_pad_at(frame(0x88, 0x42, 1, 0, 0), 1) == 34, "decrypted QoS data: after the CCMP header");
	check(anx_rx_pad_at(frame(0x88, 0x42, 1, 0, 0), 0) == 26, "protected, not decrypted: no CCMP header to skip");
	check(anx_rx_pad_at(frame(0x88, 0xc2, 1, 0, 0), 1) == 38, "with an HT control field");
	check(anx_rx_pad_at(frame(0x80, 0x00, 1, 0, 0), 0) == 24, "a beacon is not QoS data");

	memset(last, 0xff, sizeof last);
	check(!anx_rx_duplicate(last, frame(0x08, 0x02, 7, 0, 0)), "first frame");
	check(anx_rx_duplicate(last, frame(0x08, 0x0a, 7, 0, 0)), "the same again with the Retry bit");
	check(anx_rx_duplicate(last, frame(0x08, 0x0a, 7, 0, 0)), "and a third time");
	check(!anx_rx_duplicate(last, frame(0x08, 0x0a, 8, 0, 0)), "a retry of a frame we never got is new");
	check(!anx_rx_duplicate(last, frame(0x88, 0x0a, 8, 0, 0)), "QoS data has its own count");
	check(!anx_rx_duplicate(last, frame(0x88, 0x0a, 8, 5, 0)), "and one per TID");
	check(anx_rx_duplicate(last, frame(0x88, 0x0a, 8, 5, 0)), "in which a repeat is found");
	check(!anx_rx_duplicate(last, frame(0xb0, 0x08, 8, 0, 0)), "management frames too");
	check(!anx_rx_duplicate(last, frame(0x08, 0x02, 8, 0, 0)), "the same number without the Retry bit is a new frame");
	check(!anx_rx_duplicate(last, frame(0x08, 0x0a, 8, 0, 1)), "group frames are never repeats");
	printf(fails ? "%d FAILED\n" : "all passed\n", fails);
	return fails != 0;
}
