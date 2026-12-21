/*
 * CCMP receive replay detection (IEEE 802.11-2016 12.5.3.4.4), written from the standard.
 *
 * A receiver keeps, for every key, one packet-number counter per QoS TID, one more for data frames without a QoS
 * control field, and one for protected management frames. Behind each counter is a window of 64 packet numbers: aggregated
 * frames arrive out of order when some of them are sent again, and one that is late but was never seen is not a replay. A
 * frame is a replay when its PN was seen, or lies below the window or at or below where the key started. A sender numbers all frames of a key from one PN sequence but queues and retries them per
 * access category, so frames of different TIDs can arrive with their PNs out of order: with a single counter the
 * late ones, though genuine, are dropped.
 *
 * Plain C, no allocation and no locking (the caller serialises), so the kext and the host test build the same file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_CCMP_REPLAY_H
#define ANX_CCMP_REPLAY_H
#include <stdint.h>
#include <stddef.h>

enum {
	ANX_CCMP_TIDS = 16,               /* counters 0..15: QoS data, by TID */
	ANX_CCMP_CTR_NONQOS = 16,         /* data frames without a QoS control field */
	ANX_CCMP_CTR_MGMT = 17,           /* protected management frames */
	ANX_CCMP_NCTR = 18,
};

/* the counters of one key (a pairwise key, or one group key index) */
struct anx_ccmp_replay {
	uint64_t last[ANX_CCMP_NCTR];   /* the highest PN seen */
	uint64_t floor[ANX_CCMP_NCTR];  /* strict minimum allowed PN (0 for PTK, RSC for GTK) */
	uint64_t mask[ANX_CCMP_NCTR];   /* bit d = 1 if (last - d) has been seen, d in 0..63 */
};

/* a key was installed: every counter starts from START (0 for a pairwise key, the RSC of the key agreement for a
 * group key) */
static inline void anx_ccmp_replay_reset(struct anx_ccmp_replay *r, uint64_t start)
{
	for (int i = 0; i < ANX_CCMP_NCTR; i++) {
		r->last[i] = start;
		r->floor[i] = start;
		r->mask[i] = 0;
	}
}

/* six bytes, least significant first (the order of a key's RSC) */
static inline uint64_t anx_ccmp_pn_le(const uint8_t b[6])
{
	return (uint64_t)b[0] | (uint64_t)b[1] << 8 | (uint64_t)b[2] << 16 | (uint64_t)b[3] << 24 |
	    (uint64_t)b[4] << 32 | (uint64_t)b[5] << 40;
}

/* the PN of a CCMP header: PN0 PN1 reserved key-id PN2 PN3 PN4 PN5 */
static inline uint64_t anx_ccmp_hdr_pn(const uint8_t h[8])
{
	return (uint64_t)h[0] | (uint64_t)h[1] << 8 | (uint64_t)h[4] << 16 | (uint64_t)h[5] << 24 |
	    (uint64_t)h[6] << 32 | (uint64_t)h[7] << 40;
}

/* which counter the frame with this 802.11 header belongs to, or -1 when it has none (a control frame, or a
 * header cut short) */
static inline int anx_ccmp_replay_counter(const uint8_t *hdr, size_t len)
{
	if (len < 24)
		return -1;
	switch (hdr[0] & 0x0c) {
	case 0x00:
		return ANX_CCMP_CTR_MGMT;
	case 0x08: {
		if (!(hdr[0] & 0x80))
			return ANX_CCMP_CTR_NONQOS;
		/* the QoS control field follows the addresses: three, or four when ToDS and FromDS are both set */
		size_t qc = (hdr[1] & 0x03) == 0x03 ? 30 : 24;
		if (len < qc + 2)
			return -1;
		return hdr[qc] & 0x0f;
	}
	default:
		return -1;
	}
}

/* 1: PN is new for this counter, which now remembers it. 0: a replay, or too old to tell (or no such counter); nothing changes. */
static inline int anx_ccmp_replay_check(struct anx_ccmp_replay *r, int counter, uint64_t pn)
{
	if (counter < 0 || counter >= ANX_CCMP_NCTR || pn <= r->floor[counter])
		return 0;
	uint64_t last = r->last[counter];
	if (pn > last) {
		uint64_t diff = pn - last;
		r->mask[counter] = (diff >= 64) ? 1ULL : ((r->mask[counter] << diff) | 1ULL);
		r->last[counter] = pn;
		return 1;
	}
	uint64_t diff = last - pn;
	if (diff >= 64 || (r->mask[counter] & (1ULL << diff)))
		return 0;
	r->mask[counter] |= (1ULL << diff);
	return 1;
}

#endif
