/* SPDX-License-Identifier: ISC */
/*
 * Two questions about a received 802.11 frame, kept apart from the backend so that test/test_rx_frame.c can ask them.
 * After OpenBSD sys/dev/pci/if_iwx.c (rev 1.230), iwx_rx_mpdu_mq() and iwx_detect_duplicate():
 *
 * Copyright (c) 2014, 2016 genua gmbh <info@genua.de>
 * Copyright (c) 2014 Fixup Software Ltd.
 * Copyright (c) 2017, 2019, 2020 Stefan Sperling <stsp@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#ifndef ANX_RX_FRAME_H
#define ANX_RX_FRAME_H
#include <stdint.h>

/* F: at least 24 bytes of an 802.11 frame (26 when it is QoS data) */

/* The signal of a frame from what the two antennas heard, both as positive numbers of -dBm: the stronger one. 0 and 127 say
 * that this antenna was not listening, which in a scan is often one of the two and not always the same one
 * (iwl_mvm_get_signal_strength). -127 when neither knows */
static inline int8_t anx_rx_rssi(uint8_t energy_a, uint8_t energy_b)
{
	int a = energy_a && energy_a < 127 ? energy_a : 127, b = energy_b && energy_b < 127 ? energy_b : 127;

	return (int8_t)-(a < b ? a : b);
}

/* Where the firmware's two bytes of padding are when it says there are some: before the payload, so after the MAC header
 * and, in a frame it decrypted, after the 8 bytes of CCMP header */
static inline uint32_t anx_rx_pad_at(const uint8_t *f, int decrypted)
{
	uint32_t hl = 24;

	if ((f[0] & 0x8c) == 0x88)                      /* QoS data: 2 more, and 4 with an HT control field */
		hl = (f[1] & 0x80) ? 30 : 26;
	return hl + (((f[1] & 0x40) && decrypted) ? 8 : 0);
}

/*
 * Whether this is a frame the sender repeated because our acknowledgement did not reach it (IEEE 802.11-2016 10.3.2.11):
 * the Retry bit, and the sequence number of the one before it in the same count. LAST keeps those: one per TID, then
 * non-QoS data, then management; 0xffff: none yet.
 */
#define ANX_RX_SEQ_COUNTS 18
static inline int anx_rx_duplicate(uint16_t last[ANX_RX_SEQ_COUNTS], const uint8_t *f)
{
	uint16_t seq = (uint16_t)((f[22] | f[23] << 8) >> 4);
	int n = (f[0] & 0x0c) == 0 ? 17 : (f[0] & 0x80) ? (f[24] & 0x0f) : 16;

	if (f[4] & 1)
		return 0;                               /* group frames are not acknowledged, so not repeated */
	if ((f[1] & 0x08) && last[n] == seq)
		return 1;
	last[n] = seq;
	return 0;
}
#endif
