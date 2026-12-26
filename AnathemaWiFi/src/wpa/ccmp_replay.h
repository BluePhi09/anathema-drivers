/*
 * CCMP receive replay detection (IEEE 802.11-2016 12.5.3.4.4), written from the standard.
 *
 * A receiver keeps, for every key, one packet-number counter per QoS TID, one more for data frames without a QoS
 * control field, and one for protected management frames. A sender numbers all frames of a key from one PN sequence but
 * queues and retries them per access category, so frames of different TIDs can arrive with their PNs out of order: with
 * a single counter the late ones, though genuine, are dropped.
 *
 * Within one counter a frame is a replay when its PN is not above it. A driver that has agreed to block ack for a TID and
 * hands on frames in the order they arrive must allow late ones (anx_ccmp_replay_late): aggregated frames that are sent
 * again come behind later ones. Then a frame is a replay when its PN was seen, or lies 64 or more behind the highest, or
 * at or below where the key started. Only for that TID of a pairwise key: group frames are never aggregated.
 *
 * One wrong bit in a PN that is read (a card or a bus that fails) would put the counter far ahead, and everything genuine
 * would be a replay until the next key. So the counter goes back when ANX_CCMP_STRAY_RUN frames in a row lie, ascending, in
 * the gap that the last PN left: none of them was ever accepted. The PN that is given up stays refused, so still no
 * PN of a key is accepted twice.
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
	ANX_CCMP_STRAY_RUN = 3,
	ANX_CCMP_STRAYS = 8,              /* so many times for one key */
};

/* the counters of one key (a pairwise key, or one group key index) */
struct anx_ccmp_replay {
	uint64_t last[ANX_CCMP_NCTR];   /* the highest PN seen */
	uint64_t floor[ANX_CCMP_NCTR];  /* strict minimum allowed PN (0 for PTK, RSC for GTK) */
	uint64_t mask[ANX_CCMP_NCTR];   /* bit d = 1 if (last - d) has been seen, d in 0..63 */
	uint64_t gap[ANX_CCMP_NCTR];    /* nothing between this and last was accepted */
	uint64_t runAt[ANX_CCMP_NCTR];  /* the last one refused in there */
	uint8_t run[ANX_CCMP_NCTR];
	uint64_t stray[ANX_CCMP_STRAYS]; /* PNs that were accepted and given up again */
	uint8_t strays;
	uint32_t late;                  /* bit c = 1: counter c takes a late PN it has not seen */
};

/* block ack for TID starts (ON) or ends. Holds over a rekey, as the block ack agreement does; the driver ends it with the link */
static inline void anx_ccmp_replay_late(struct anx_ccmp_replay *r, int tid, int on)
{
	if (tid < 0 || tid >= ANX_CCMP_TIDS)
		return;
	if (on)
		r->late |= 1u << tid;
	else
		r->late &= ~(1u << tid);
}

/* a key was installed: every counter starts from START (0 for a pairwise key, the RSC of the key agreement for a
 * group key) */
static inline void anx_ccmp_replay_reset(struct anx_ccmp_replay *r, uint64_t start)
{
	for (int i = 0; i < ANX_CCMP_NCTR; i++) {
		r->last[i] = start;
		r->floor[i] = start;
		r->mask[i] = 0;
		r->gap[i] = start;
		r->run[i] = 0;
	}
	r->strays = 0;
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

/* PN is refused because it isn't above the counter. 1: it is the counter that was wrong; it stands just below PN now */
static inline int anx_ccmp_replay_stray(struct anx_ccmp_replay *r, int c, uint64_t pn)
{
	if (c < 0 || c >= ANX_CCMP_NCTR || pn <= r->gap[c] || pn >= r->last[c] || r->strays >= ANX_CCMP_STRAYS)
		return 0;
	if (r->run[c] && pn == r->runAt[c])        /* only sent again */
		return 0;
	r->run[c] = r->run[c] && pn > r->runAt[c] ? (uint8_t)(r->run[c] + 1) : 1;
	r->runAt[c] = pn;
	if (r->run[c] < ANX_CCMP_STRAY_RUN)
		return 0;
	r->run[c] = 0;
	r->stray[r->strays++] = r->last[c];
	r->last[c] = r->floor[c] = r->gap[c] = pn - 1;
	r->mask[c] = 0;
	return 1;
}

/* 1: PN is new for this counter, which now remembers it. 0: a replay, or too old to tell (or no such counter); nothing changes. */
static inline int anx_ccmp_replay_check(struct anx_ccmp_replay *r, int counter, uint64_t pn)
{
	if (counter < 0 || counter >= ANX_CCMP_NCTR || pn <= r->floor[counter])
		return 0;
	for (int i = 0; i < r->strays; i++)
		if (r->stray[i] == pn)
			return 0;
	uint64_t last = r->last[counter];
	if (pn > last) {
		r->gap[counter] = last;
		r->run[counter] = 0;
		uint64_t diff = pn - last;
		r->mask[counter] = (diff >= 64) ? 1ULL : ((r->mask[counter] << diff) | 1ULL);
		r->last[counter] = pn;
		return 1;
	}
	uint64_t diff = last - pn;
	if (!(r->late >> counter & 1) || diff >= 64)
		return anx_ccmp_replay_stray(r, counter, pn) && anx_ccmp_replay_check(r, counter, pn);
	if (r->mask[counter] & (1ULL << diff))
		return 0;
	r->mask[counter] |= (1ULL << diff);
	r->gap[counter] = last;           /* no longer empty */
	return 1;
}

#endif
