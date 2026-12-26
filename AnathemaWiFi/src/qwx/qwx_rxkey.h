/*
 * Which key a decrypted frame may have been under. A frame to us alone counts only under the pairwise key, number 0: everybody
 * on the network has the group key. The chip gives each part of an A-MSDU by itself and the frame's own header only with the
 * first, so the answer for that one is kept for the rest. An A-MSDU to a group does not exist (802.11-2020, 10.11): its first
 * part goes on to the check of group frames, the others, which could name us as their receiver, do not.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef QWX_RXKEY_H
#define QWX_RXKEY_H

struct qwx_rx_mpdu {		/* the last frame that began, per ring: frames of two rings may mix */
	uint16_t seq, peer;
	uint8_t tid, rest;	/* its other parts may go on */
};

/* HDR: the frame's start as it was on the air, HDRLEN its 802.11 header, the CCMP header behind it; only looked at with FIRST */
static inline int
qwx_rx_key_ok(struct qwx_rx_mpdu *m, int first, const uint8_t *hdr, unsigned hdrlen, uint16_t seq, uint16_t peer, uint8_t tid)
{
	if (!first)
		return m->rest && m->seq == seq && m->peer == peer && m->tid == tid;
	m->seq = seq;
	m->peer = peer;
	m->tid = tid;
	m->rest = !(hdr[1] & 0x40) || (!(hdr[4] & 1) && !(hdr[hdrlen + 3] >> 6));	/* 0x40: protected */
	return m->rest || (hdr[4] & 1);
}

#endif
