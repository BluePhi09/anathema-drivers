/* SPDX-License-Identifier: ISC */
/*
 * Received frames of the 8000 family's one receive ring: a REPLY_RX_PHY_CMD says how the next frames were heard, and
 * each REPLY_RX_MPDU_CMD is the frame's length, the frame and a 32-bit status behind it. Plain C, so that
 * test/test_rx_legacy.c can ask it. After OpenBSD sys/dev/pci/if_iwm.c (rev 1.419), iwm_rx_rx_phy_cmd(), iwm_rx_mpdu()
 * and iwm_rx_hwdecrypt(), and struct iwm_rx_phy_info of if_iwmreg.h:
 *
 * Copyright (c) 2014, 2016 genua gmbh <info@genua.de>
 * Copyright (c) 2014 Fixup Software Ltd.
 * Copyright (c) 2017 Stefan Sperling <stsp@openbsd.org>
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
#ifndef ANX_RX_LEGACY_H
#define ANX_RX_LEGACY_H
#include <stdint.h>
#include "rx_frame.h"

#define ANX_RX_PHY_LEN          68      /* struct iwm_rx_phy_info */
/* the status behind a frame */
#define ANX_RXL_CRC_OK          (1u << 0)
#define ANX_RXL_OVERRUN_OK      (1u << 1)
#define ANX_RXL_MIC_OK          (1u << 6)
#define ANX_RXL_SEC_MASK        (7u << 8)
#define ANX_RXL_SEC_CCM         (2u << 8)
#define ANX_RXL_DEC_DONE        (1u << 11)

struct anx_rx_legacy_phy {
	uint8_t valid, channel;
	int8_t rssi;
	uint32_t gp2;                   /* the device's clock */
};

struct anx_rx_legacy_frame {
	const uint8_t *f;               /* the 802.11 frame, inside the packet */
	uint32_t len;                   /* at least 24 */
	uint32_t status;                /* in the bits of the newer descriptor (IWL_RX_MPDU_STATUS_*) */
	uint32_t gp2;
	int8_t rssi;
	uint8_t channel;
};

enum { ANX_RXL_OK = 0, ANX_RXL_MALFORMED, ANX_RXL_BAD_CRC };

static inline uint32_t anx_rxl_le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* p, len: the payload of a REPLY_RX_PHY_CMD. One that cannot be right leaves no PHY information, so that the frames
 * after it are dropped rather than given another frame's channel */
static inline void anx_rx_legacy_take_phy(struct anx_rx_legacy_phy *phy, const uint8_t *p, uint32_t len)
{
	phy->valid = 0;
	if (len < ANX_RX_PHY_LEN || p[1] > 20 /* cfg_phy_cnt */ || p[23] /* a channel over 255 */)
		return;
	phy->gp2 = anx_rxl_le32(p + 4);
	phy->channel = p[22];
	phy->rssi = anx_rx_rssi(p[28], p[29]);          /* the energy of antennas A and B: non_cfg_phy[1] */
	phy->valid = 1;
}

/* p, len: the payload of a REPLY_RX_MPDU_CMD */
static inline int anx_rx_legacy_mpdu(const struct anx_rx_legacy_phy *phy, const uint8_t *p, uint32_t len,
    struct anx_rx_legacy_frame *out)
{
	uint32_t n, st;

	if (!phy->valid || len < 8)
		return ANX_RXL_MALFORMED;
	n = p[0] | (uint32_t)p[1] << 8;                 /* byte_count; two reserved bytes follow */
	/* at least a 24-byte header, and the status word still inside the packet */
	if (n < 24 || n > len - 8)
		return ANX_RXL_MALFORMED;
	st = anx_rxl_le32(p + 4 + n);
	if ((st & (ANX_RXL_CRC_OK | ANX_RXL_OVERRUN_OK)) != (ANX_RXL_CRC_OK | ANX_RXL_OVERRUN_OK))
		return ANX_RXL_BAD_CRC;
	/* "decrypted" and "MIC fine" sit where the newer descriptor has them, but mean a CCMP frame only when the
	 * cipher says so (iwm_rx_hwdecrypt). Some firmware leaves the 8-byte MIC at the frame's end: it is left there,
	 * behind the length the packet inside names for itself (iwm_ccmp_decap) */
	if ((st & ANX_RXL_SEC_MASK) != ANX_RXL_SEC_CCM)
		st &= ~(ANX_RXL_DEC_DONE | ANX_RXL_MIC_OK);
	out->f = p + 4;
	out->len = n;
	out->status = st & (ANX_RXL_CRC_OK | ANX_RXL_OVERRUN_OK | ANX_RXL_MIC_OK | ANX_RXL_SEC_MASK | ANX_RXL_DEC_DONE);
	out->gp2 = phy->gp2;
	out->rssi = phy->rssi;
	out->channel = phy->channel;
	return ANX_RXL_OK;
}
#endif
