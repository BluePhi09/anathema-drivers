/* SPDX-License-Identifier: ISC */
/* What last arrived on the RX rings, kept to be printed when a firmware command gets no answer: it tells a reply that
 * never came from one that came and was not taken. Plain C, host-tested (test/test_mt76_diag.c). */
#ifndef MT76_DIAG_H
#define MT76_DIAG_H

#include <stdint.h>

#define MT76_DIAG_KEPT 16

struct mt76_seen {
	uint32_t ms, rxd0;
	uint32_t len;
	uint8_t ring, parsed, eid, seq, option, ext_eid;
};

struct mt76_diag {
	struct mt76_seen e[MT76_DIAG_KEPT];
	uint32_t total;                 /* packets noted since the start */
};

/* HDR: the bytes of the hardware's descriptor words before the firmware event header (len, pkt_type_id, eid, seq,
 * option, rsv, ext_eid): 24, or 32 on the MT7925. The fields mean something only where rxd0's type is an event. */
static inline void mt76_diag_note(struct mt76_diag *d, unsigned ring, uint32_t ms, const uint8_t *p, uint32_t len,
    uint32_t hdr)
{
	struct mt76_seen *s = &d->e[d->total % MT76_DIAG_KEPT];

	s->ms = ms;
	s->ring = (uint8_t)ring;
	s->len = len;
	s->rxd0 = len >= 4 ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
	s->parsed = len >= hdr + 9;
	s->eid = s->parsed ? p[hdr + 4] : 0;
	s->seq = s->parsed ? p[hdr + 5] : 0;
	s->option = s->parsed ? p[hdr + 6] : 0;
	s->ext_eid = s->parsed ? p[hdr + 8] : 0;
	d->total++;
}

static inline unsigned mt76_diag_count(const struct mt76_diag *d)
{
	return d->total < MT76_DIAG_KEPT ? d->total : MT76_DIAG_KEPT;
}

/* the Ith kept packet, the oldest first; I below mt76_diag_count() */
static inline const struct mt76_seen *mt76_diag_get(const struct mt76_diag *d, unsigned i)
{
	return &d->e[(d->total - mt76_diag_count(d) + i) % MT76_DIAG_KEPT];
}

#endif
