/*
 * test_card.c: the whole driver for Atheros's AR9300 family (src/ath9k with the station code) over a made-up card. The card
 * has registers, the key table, the transmit queues with their reports, the two receive queues and interrupts; it answers some rounds
 * late, and it can lose reports and interrupts, stand still or be pulled out. Behind it is an access point that keeps the books of a
 * block ack session as 802.11 says and complains about whatever a real one would drop.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define SENT_EXTERN
#include "../host/unset.h"
#include "../../src/ath9k/ath9k_sta.c"
#include "../rtw89/os_host.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); int usleep(unsigned); unsigned alarm(unsigned); void (*signal(int, void (*)(int)))(int); void _exit(int) __attribute__((noreturn)); int fflush(void *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);

static int bad, checks;
static const char *volatile at = "the start"; static volatile int at_line;
#define OK(c) do { checks++; at = __func__; at_line = __LINE__; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

/* ---- the card ---- */
static const struct { u16 id; u32 srev; const char *name; } cards_known[] = { { 0x30, 0x1c13ff, "AR9380" }, { 0x32, 0x2401ff, "AR9485" }, { 0x33, 0x1c14ff, "AR9580" },
	{ 0x34, 0x2802ff, "AR9462" }, { 0x36, 0x2c00ff, "QCA9565" }, { 0x37, 0x2401ff, "AR1111" } };
static u32 regs[sizeof host_bar / 4], srev, outside, faults;
#define R(a) regs[(a) / 4]
static u32 odd, dies_at, nread, faulty_chip;	/* ODD: one answer in so many is nonsense; DIES_AT: only ones from this read on; FAULTY_CHIP: so many times it reports a fault */
#define FAULT(f, ...) do { if (!odd && faults++ < 20) printf("card: " f "\n", ##__VA_ARGS__); } while (0)
static u32 txq[10][8], txn[10], tx_wait, ts_at, rxq[2][256], rxn[2], isr;		/* the queues are first in, first out */
static struct { u8 d[2400]; u32 len, key, air, aes; bool has_key; } sent[2048]; static u32 nsent, received, no_room;
static bool answers = true, no_irq, stuck, stuck_for_good, dead; static u32 lose_report, lose_status, lost_reports, seed = 1, slow = 3, pace;	/* PACE: turns per chain */
static u32 rnd(u32 n) { seed = seed * 1103515245 + 12345; return (seed >> 16 & 0x7fff) % n; }
static void give(u32 *q, u32 *n, u32 max, u32 v, const char *what)
{
	if (*n == max) { FAULT("%s: one more than it takes", what); return; }
	q[(*n)++] = v;
}
static u32 get(u32 *q, u32 *n) { u32 v = q[0]; memmove(q, q + 1, --*n * 4); return v; }
static void raise(u32 bits) { isr |= bits; }
static bool line(void) { return !dead && !no_irq && R(0x24) & 1 && (isr & R(0xa0) || faulty_chip); }

/* ---- the access point ---- */
static const u8 ap[6] = { 2, 0, 0, 0, 0, 9 }, me[6] = { 0, 3, 0x7f, 0x11, 0x22, 0x33 };
static u32 key_word(const u8 *key) { return get_unaligned_le32(key); }
struct session { bool on; u16 start, sb_start; u64 have, sb_map; struct { u32 index, key; u64 pn; } slot[64]; u16 last; bool any; u32 next, key; u64 pn; };
static struct {
	struct session t[8];
	bool secure, refuses, silent; u32 lose;				/* LOSE: one frame in so many */
	u32 frames, holes, wrong, dups, aggrs, in_aggrs, most, bars, asked, delbas, eapol, clear, plain, by_key[2], keys[2];
	struct { u8 d[64]; u32 len; } owed[8]; u32 nowed;
} net;
static void ap_deliver(struct session *t, u32 index, u32 key, u64 pn)
{
	if (key != t->key) { t->key = key; t->pn = 0; }
	if (pn <= t->pn) FAULT("the packet number goes back: %llx after %llx, frame %u", (unsigned long long)pn, (unsigned long long)t->pn, index);
	t->pn = pn;
	if (index < t->next) { if (net.wrong++ < 5) printf("card: frame %u behind frame %u\n", index, t->next - 1); return; }
	net.holes += index - t->next; t->next = index + 1; net.frames++;
}
static void ap_forward(struct session *t)
{
	for (; t->have & 1; t->have >>= 1, t->start = (t->start + 1) & 0xfff) ap_deliver(t, t->slot[t->start & 63].index, t->slot[t->start & 63].key, t->slot[t->start & 63].pn);
}
static void ap_window(struct session *t, u16 sn)					/* what is before SN won't come any more */
{
	for (; ((sn - t->start) & 0xfff) - 1u < 2047; t->have >>= 1, t->start = (t->start + 1) & 0xfff)
		if (t->have & 1) ap_deliver(t, t->slot[t->start & 63].index, t->slot[t->start & 63].key, t->slot[t->start & 63].pn);
	ap_forward(t);
}
static void ap_answer(const u8 *f, u32 len) { if (net.nowed < 8) { memcpy(net.owed[net.nowed].d, f, len); net.owed[net.nowed++].len = len; } }
static bool away;						/* it hears nothing of this chain */
static bool other_ap;						/* wpa3_card.c has an access point of its own: this one acknowledges and says nothing */
static bool ap_takes(const u8 *d, u32 len, u32 key)				/* true: acknowledged */
{
	if (other_ap) return true;
	const u32 hl = d[0] & 0x80 ? 26 : 24;
	bool lost = away || (net.lose && rnd(net.lose) == 0), ack_lost = lost && !away && rnd(3) == 0;
	if (d[4] & 1) return true;
	if (!answers || (lost && !ack_lost)) return false;
	if (memcmp(d + 4, ap, 6)) { FAULT("a frame for somebody else"); return false; }
	if (d[0] == 0x84) {
		struct session *t = &net.t[d[17] >> 4 & 7];
		if (len != 20 || !(d[16] & 4) || memcmp(d + 10, me, 6)) FAULT("a block ack request that makes no sense");
		if (!t->on) return false;
		net.bars++; ap_window(t, get_unaligned_le16(d + 18) >> 4);
		t->sb_start = t->start; t->sb_map = 0;
		return !ack_lost;
	}
	if ((d[0] & 0x0c) == 0 && (d[0] & 0xf0) == 0xd0 && d[24] == 3) {	/* block ack: asked for, or ended */
		u8 a[33] = { 0xd0, 0 }; u16 v = get_unaligned_le16(d + 27);
		if (d[25] == 2) { net.t[d[27] >> 4 & 7].on = false; if (d[27] & 8 || d[28] & 8) net.delbas++; net.t[d[28] >> 4 & 7].on = false; }
		if (d[25]) return !ack_lost;
		net.asked++;
		if (net.silent) return !ack_lost;
		memcpy(a + 4, me, 6); memcpy(a + 10, ap, 6); memcpy(a + 16, ap, 6); a[24] = 3; a[25] = 1; a[26] = d[26]; a[27] = net.refuses ? 37 : 0;
		put_unaligned_le16((u16)(2 | (v & 0x3c) | 64 << 6), a + 29);
		if (!net.refuses) {
			struct session *t = &net.t[v >> 2 & 7];
			t->on = true; t->start = t->sb_start = get_unaligned_le16(d + 31) >> 4; t->have = t->sb_map = 0;
		}
		ap_answer(a, sizeof a);
		return !ack_lost;
	}
	if ((d[0] & 0x0c) != 8 || (d[0] & 0x40)) return !ack_lost;
	struct session *t = &net.t[hl == 26 ? d[24] & 7 : 0];
	const u8 *v = d + hl + (hl & 3), *p = v;
	u16 sn = get_unaligned_le16(d + 22) >> 4;
	u32 index; u64 pn = 0;
	if (net.secure && !(d[1] & 0x40)) { net.clear++; FAULT("a frame in clear text"); }
	if (d[1] & 0x40) { pn = v[0] | (u64)v[1] << 8 | (u64)get_unaligned_le32(v + 4) << 16; if (v[3] != 0x20 || v[2]) FAULT("no cipher header"); p += 8; }
	if (get_unaligned_le16(p + 6) == 0x8e88) { net.eapol++; return !ack_lost; }
	p += 8 - 14;								/* where the Ethernet header would begin */
	index = get_unaligned_le32(p + 40);
	for (u32 k = 44, l = 60 + index % 1455; k < l || k == 44; k++) if (len != (u32)(p - d) + l || (k < l && p[k] != (u8)(index + k))) { FAULT("frame %u is damaged", index); return true; }
	net.by_key[0] += key == net.keys[0]; net.by_key[1] += key == net.keys[1];
	if (!t->on) {
		if ((d[1] & 8) && t->any && t->last == sn) net.dups++; else ap_deliver(t, index, key, pn);
		t->any = true; t->last = sn;
		return !ack_lost;
	}
	u16 at = (sn - t->sb_start) & 0xfff;
	if (at < 64) t->sb_map |= 1ull << at;
	else if (at < 2048) { at -= 63; t->sb_map = at < 64 ? t->sb_map >> at : 0; t->sb_start = (t->sb_start + at) & 0xfff; t->sb_map |= 1ull << 63; }
	at = (sn - t->start) & 0xfff;
	if (at >= 2048 || (at < 64 && t->have >> at & 1)) { net.dups++; return !ack_lost; }
	if (at >= 64) { FAULT("tid %u: number %u is beyond the window from %u on", hl == 26 ? d[24] & 7 : 0, sn, t->start); ap_window(t, (sn - 63) & 0xfff); }
	t->have |= 1ull << ((sn - t->start) & 0xfff);
	t->slot[sn & 63].index = index; t->slot[sn & 63].key = key; t->slot[sn & 63].pn = pn;
	ap_forward(t);
	return !ack_lost;
}

static void nonsense(u32 *t, int words, int done)		/* one word of a report, or all of them; DONE keeps its lowest bit most of the time */
{
	int all = rnd(8) == 0;
	if (!all && rnd(3)) return;
	for (int i = 0, one = (int)rnd((u32)words); i < words; i++)
		if (all || i == one) t[i] = rnd(6) ? (u32)rnd(0x8000) << 17 ^ (u32)rnd(0x8000) << 8 ^ rnd(0x8000) : ~0u;
	if (rnd(4)) t[done] |= 1;
}
static void tx_report(int q, u32 id, u32 t2, u32 t3, u32 t8, u64 map)
{
	u32 *t = ts_at >= R(0x830) && ts_at + 36 <= R(0x834) ? host_dma(ts_at, 36) : NULL;
	if (lose_report && rnd(lose_report) == 0) { lost_reports++; raise(0x40); return; }
	if (!t) { FAULT("the ring for transmit reports is no memory: %x (%x to %x)", ts_at, R(0x830), R(0x834)); return; }
	if (t[8] & 1) FAULT("report ring: overtaken");
	memset(t, 0, 36);
	t[1] = id << 16; t[2] = t2; t[3] = t3; t[5] = (u32)map; t[6] = (u32)(map >> 32); t[7] = 40u << 24; t[8] = t8 | 1;
	t[0] = 0x168cu << 16 | 1u << 15 | (u32)q << 8 | 9;
	if (odd) nonsense(t, 9, 8);
	ts_at = ts_at + 36 >= R(0x834) ? R(0x830) : ts_at + 36;
	raise(0x40 | 0x80000 | 0x40000000);
}
static void card_tx(void)							/* one chain of the highest queue that has any */
{
	int q = 9;
	while (q >= 0 && !txn[q]) q--;
	if (stuck || q < 0 || tx_wait--) return;
	tx_wait = pace ? pace : rnd(slow);
	if (!host_master) { FAULT("sends without the bus"); txn[q] = 0; return; }
	away = net.lose && rnd(12) == 0;
	u32 id = 0, claimed = 0, bytes = 0, parts = 0, taken = 0, tid = 0; u16 first = 0, before = 0; bool aggr = false, last = false;
	for (u32 at = get(txq[q], &txn[q]), n = 0; at; n++) {
		const u32 *d = host_dma(at, 96);
		if (!d || at & 3 || d[0] >> 16 != 0x168c || n > 64) { FAULT("queue %d: no descriptor at %x", q, at); return; }
		sentLook("descriptor", d, 96);
		u32 len = 0, k = nsent++ % 2048, slot = d[12] >> 13 & 0x7f, word = 0; u8 *f = sent[k].d;
		for (int i = 0; i < 4; i++) {
			u32 l = d[3 + 2 * i] >> 16 & 0xfff; const u8 *b = l ? host_dma(d[2 + 2 * i], l) : NULL;
			if (l && (!b || len + l > sizeof sent[k].d)) { FAULT("queue %d: the frame at %x+%u is no memory", q, d[2 + 2 * i], l); return; }
			if (l) { sentLook("frame", b, l); memcpy(f + len, b, l); }
			len += l;
		}
		sent[k].len = len; sent[k].key = slot; sent[k].air = d[11] & 0xfff; sent[k].aes = d[17] >> 26 & 7; sent[k].has_key = d[11] >> 30 & 1;
		/* (a protected management frame comes sealed: for the card it's a frame like any other) */
		const u32 hl = (f[0] & 0x8c) == 0x88 ? 26 : f[0] == 0x84 ? 16 : 24, secret = (f[0] & 0x0c) == 8 ? f[1] & 0x40 : 0;
		if (sent[k].air != len - (hl == 26 ? 2 : 0) + (secret ? 8 : 0) + 4) FAULT("%u bytes on the air for a frame of %u", sent[k].air, len);
		if (!secret != !sent[k].has_key) FAULT("the cipher and the frame's header don't agree");
		if (secret) {							/* the cipher takes what the key table has now */
			const u32 *e = &R(0x8800 + 32 * slot);
			word = e[0];
			if ((e[5] & 7) != 6 || !(e[7] & 0x8000) || (e[7] & 0x7fff) != get_unaligned_le16(f + 8) >> 1 || e[6] != (get_unaligned_le32(f + 4) >> 1 | (u32)(f[8] & 1) << 31))
				FAULT("encrypts with key %u, which is none", slot);
		}
		const bool more = d[12] >> 29 & 1; const u16 sn = get_unaligned_le16(f + 22) >> 4;
		if (!n) { id = d[10] >> 16; aggr = d[12] >> 30 & 1; claimed = d[17] & 0xffff; first = sn; tid = f[24] & 15; }
		else if (!aggr || last || d[10] >> 16 != id || !(d[12] >> 30 & 1)) FAULT("not one aggregate");
		if (aggr) {
			if (hl != 26 || (f[24] & 15) != tid || !net.t[tid & 7].on) FAULT("a frame of tid %u in an aggregate of tid %u, session %d", f[24] & 15, tid, net.t[tid & 7].on);
			if (n && (((sn - before) & 0xfff) - 1u >= 63 || ((sn - first) & 0xfff) > 63)) FAULT("number %u behind %u in an aggregate from %u on", sn, before, first);
			bytes += 4 + (more ? ((sent[k].air + 3) & ~3u) + (d[17] >> 18 & 0xff) * 4 : sent[k].air);
			if (sent[k].air + 4 + (d[17] >> 18 & 0xff) * 4 < 256 && more) FAULT("too few delimiters for a short frame");
			before = sn;
		}
		last = !more; parts++;
		taken += ap_takes(f, len, word);
		{ u32 next = d[1]; if (next) sentLookOver(d, 96); at = next; }		/* the last one's link is still to be written */
	}
	if (aggr) {
		if (bytes != claimed || !last || parts < 2) FAULT("an aggregate of %u frames, %u bytes, says %u", parts, bytes, claimed);
		net.aggrs++; net.in_aggrs += parts; if (parts > net.most) net.most = parts;
		struct session *t = &net.t[tid & 7];
		if (!taken && net.lose && rnd(2)) tx_report(q, id, 1u << 30, 1, (u32)t->sb_start << 1 | (tid ^ 1) << 28, ~0ull);	/* a block ack for others */
		else if (taken) tx_report(q, id, 1u << 30, 1, (u32)t->sb_start << 1 | tid << 28, t->sb_map); else tx_report(q, id, 0, 2 | 3 << 8, 0, 0);
	} else tx_report(q, id, 0, taken ? 1 : 2 | 3 << 8, 0, 0);
}
static void card_rx_as(const u8 *f, u32 len, u32 rate, u32 word, u32 state, bool high)	/* f without its checksum; WORD: the key it was encrypted with */
{
	u32 at, *b, end = 3;
	if (!rxn[high]) { no_room++; raise(0x20); return; }
	at = get(rxq[high], &rxn[high]);
	if (!host_master) { FAULT("receives without the bus"); return; }
	b = host_dma(at, 48 + len + 4);
	if (!b) { FAULT("a receive buffer is no memory: %x", at); return; }
	if (b[11] & 1) FAULT("a receive buffer with an old report");
	if (f[1] & 0x40 && (f[0] & 0x0c) == 8) {				/* one key by the sender's address, for many by its number */
		const u32 hl = f[0] & 0x80 ? 28 : 24; u32 slot = 128;
		if (f[4] & 1) { slot = f[hl + 3] >> 6; if ((R(0x8814 + 32 * slot) & 7) != 6 || R(0x881c + 32 * slot) & 0x8000) slot = 128; }
		else for (u32 k = 0; k < 128 && slot == 128; k++)
			if ((R(0x8814 + 32 * k) & 7) == 6 && (R(0x881c + 32 * k) & 0xffff) == (0x8000u | get_unaligned_le16(f + 14) >> 1) && R(0x8818 + 32 * k) == (get_unaligned_le32(f + 10) >> 1 | (u32)(f[14] & 1) << 31)) slot = k;
		if (slot == 128) end |= 0x80000000;
		else end = R(0x8800 + 32 * slot) == word ? 3 | 0x100 | slot << 9 : 1 | 8 | 0x100 | slot << 9;	/* a wrong code: the key's number comes all the same */
	}
	memcpy(b + 12, f, len); memset((u8 *)(b + 12) + len, 0xfc, 4);
	/* protected management frames: untouched only if the card was told so (0x8344, bit 2). Else it takes them for data: spoilt, and an error */
	if (f[1] & 0x40 && !(f[0] & 0x0c) && len > 40 && !(R(0x8344) & 4)) { for (u32 k = 32; k < len; k++) ((u8 *)(b + 12))[k] ^= (u8)(k * 29 + 1); end = 1 | 8 | 0x100 | 4 << 9; }
	memset(b, 0, 48);
	b[1] = rate << 24 | 40; b[2] = len + 4; b[3] = received; b[5] = 40u << 24; b[0] = 0x168cu << 16 | 12;
	/* a damaged one names its key as well; with a PHY error the error's code stands in the same bits instead */
	b[11] = !state ? end : state & 0x10 ? state : state | (end & (0x100 | 0x7f << 9));
	received++;
	if (odd) nonsense(b, 12, 11);
	if (lose_status && rnd(lose_status) == 0) { memset(b, 0, 48); lost_reports++; }
	raise((high ? 1 : 2) | 0x1000000 | 0x80000000);
}
static void card_rx(const u8 *f, u32 len, u32 rate) { card_rx_as(f, len, rate, 0, 0, f[0] == 0x80 && received % 3 == 0); }
static void off_with_you(void) { memset(txn, 0, sizeof txn); memset(rxn, 0, sizeof rxn); isr = 0; stuck &= stuck_for_good; }
#include "rom.h"
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 off = (u32)((const char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return ~0u; }
	if (dies_at && ++nread >= dies_at) dead = true;
	if (dead) return ~0u;
	if (odd && rnd(odd) == 0) return rnd(4) ? (u32)rnd(0x8000) << 17 ^ (u32)rnd(0x8000) << 8 ^ rnd(0x8000) : rnd(2) ? 0 : ~0u;
	switch (off) {
	case 0x4020: return srev;
	case 0x15f18: return 4;							/* the cells were read */
	case 0x80: return isr;
	case 0xc0: { u32 v = isr; isr = 0; return v; }
	case 0x4038: return isr & R(0xa0) || faulty_chip ? 2 : 0;
	case 0x4028: if (!faulty_chip) return 0; faulty_chip -= faulty_chip != ~0u; return 0x20;
	case 0x840: return 0;
	case 0x7044: return regs[0x7040 / 4] & 1 ? 2 : 1;
	case 0x7000: return regs[off / 4] & 3;
	case 0xa2c4: return regs[off / 4] & ~3u;
	case 0xa23c: return regs[0xa238 / 4] & 1;
	}
	if (rom_answers(off)) return rom_word;
	if (off >= 0xa00 && off < 0xa28) return txn[(off - 0xa00) / 4] ? 1 : 0;		/* chains that wait or go out */
	return regs[off / 4];
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 off = (u32)((char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return; }
	if (dead) return;
	if (off >= 0x800 && off < 0x828) { give(txq[(off - 0x800) / 4], &txn[(off - 0x800) / 4], 8, v, "transmit queue"); return; }
	if (off >= 0xa00 && off < 0xa28) return;
	switch (off) {
	case 0x74: give(rxq[1], &rxn[1], 16, v, "receive queue, high"); return;
	case 0x78: give(rxq[0], &rxn[0], 128, v, "receive queue, low"); return;
	case 0x80: isr &= ~v; return;
	case 0x830: ts_at = v; break;
	case 0x880: for (int q = 0; q < 10; q++) if (v >> q & 1) txn[q] = 0; break;
	case 0x08: if (v & 0x20) rxn[0] = rxn[1] = 0; break;		/* receiving off: it forgets the buffers */
	case 0x7000: if (v & 1) off_with_you(); break;
	case 0x7040: if (!(v & 1)) off_with_you(); break;
	}
	regs[off / 4] = v;
}
static u8 beacon[] = { 0x80, 0, 0, 0, 255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 9, 2, 0, 0, 0, 0, 9, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 100, 0, 1, 0, 0, 4, 't', 'e', 's', 't', 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c,
	0xdd, 0x18, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 };
static u8 beacon_ht[sizeof beacon + 28 + 24]; static bool feed, ht; static u32 interrupts;
/* Time is the card's: it goes on by a tenth of a millisecond with every turn the card gets, for the driver as for the tests. With the PC's
 * clock a busy PC gave the card no turn for "seconds", and the driver rightly took it for one that stands still. (Real cards wait for nobody) */
#define TURN_US 100
extern u64 (*host_clock)(void); extern bool (*host_sleeps)(u64 us);
static u64 turns; static u32 kicks; static bool starved; static volatile bool nap; static __thread bool is_card;
static u64 card_turns(void) { return __atomic_load_n(&turns, __ATOMIC_ACQUIRE); }
static u64 card_clock(void) { return card_turns() * TURN_US * 1000; }
static bool card_time(u64 us)						/* until so much of it is over; not for the card's own thread */
{
	if (is_card) return false;
	for (u64 end = card_turns() + us / TURN_US + 1; card_turns() < end; ) usleep(20);
	return true;
}
static void *irq_thread(void *x)
{
	bool again = false;
	is_card = true;
	for (u32 round = 0;; round++) {
		rtw_os_lock();
		kicks += host_kicked;
		__atomic_add_fetch(&turns, 1, __ATOMIC_RELEASE);
		bool work = false;
		for (int q = 0; q < 10; q++) work |= txn[q] != 0;
		if (nap && work) { nap = false; rtw_os_unlock(); usleep(200000); rtw_os_lock(); }	/* its thread gets no processor, with chains in hand */
		if (!dead) {
			card_tx();
			if (net.nowed && round % 4 == 0 && host_master && rxn[0]) { card_rx(net.owed[0].d, net.owed[0].len, 0x0b); memmove(net.owed, net.owed + 1, --net.nowed * sizeof net.owed[0]); }
			if (feed && round % 16 == 0 && host_master) { if (ht) card_rx(beacon_ht, sizeof beacon_ht, 0x0b); else card_rx(beacon, sizeof beacon, 0x0b); }
		}
		if (line() || host_kicked || again) {
			interrupts += line();
			int r;
			host_kicked = 0; again = false;
			r = rtw_lnx_interrupt(line());
			while (r & RTW_LNX_MORE) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
		}
		rtw_os_unlock();
		usleep(20);
	}
	return x;
}

/* ---- the tests ---- */
static volatile u32 scan_ends; static int scan_error;
static void ev_scan(void *c, int e) { (void)c; scan_error = e; scan_ends++; }
static volatile u32 rx_next, rx_got, rx_wrong, rx_group;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len)
{
	u32 i = len >= 4 ? get_unaligned_le32(p) : ~0u;
	(void)c;
	if (eth[0] & 1) { rx_group++; rx_wrong += len != 40 || p[39] != 0x77; return; }
	bool good = i == rx_next && len == 4 + i % 1500;
	for (size_t k = 4; k < len; k++) good &= p[k] == (u8)(i * 7 + k);
	if (!good && rx_wrong < 5) printf("  received %u, expected %u, %zu bytes\n", i, rx_next, len);
	rx_wrong += !good; rx_next = i + 1; rx_got++;
}
static u32 mgmt_seen;
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch) { (void)c; (void)len; (void)sig; (void)ch; mgmt_seen += f[0] == 0x80; }
static volatile u32 died; static void ev_fatal(void *c) { (void)c; died++; }
static void ev_space(void *c) { (void)c; }
static const struct rtw_sta_events ev = { .scan_done = ev_scan, .mgmt = ev_mgmt, .data = ev_data, .tx_space = ev_space, .fatal = ev_fatal };
static unsigned master_on;
static void on_master(int m) { master_on += !!m; }
static void gone(int line)
{
	rtw_os_lock();
	bool ok = rtw_skb_outstanding() == 0;
	rtw_skb_free_all();
	ok &= host_dma_blocks == 0 && !host_master;
	if (!ok) printf("  left behind: %u packets, %u blocks, bus %d\n", rtw_skb_outstanding(), host_dma_blocks, host_master);
	rtw_os_unlock();
	checks++;
	if (!ok) { bad++; printf("FAIL line %d: something was not given back\n", line); }
}
static void test_scan(void)
{
	struct rtw_sta_scan all = { 0 };
	u32 from = nsent, probes = 0, before = received, full = no_room;
	feed = true; scan_ends = 0; mgmt_seen = 0; interrupts = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) card_time(100);
	OK(scan_ends == 1 && scan_error == 0); OK(mgmt_seen > 0);
	OK(nsent - from < 256);
	for (; from != nsent; from++) probes += sent[from % 2048].d[0] == 0x40;
	OK(probes >= 11 && probes < 60);
	printf("  a scan: %u probe requests, %u beacons came, %u passed on, %u without room, %u interrupts\n", probes, received - before, mgmt_seen, no_room - full, interrupts);
	scan_ends = 0;
	OK(rtw_sta_scan(&all) == 0); card_time(1000); rtw_sta_scan_abort();
	for (int i = 0; i < 40000 && !scan_ends; i++) card_time(50);
	OK(scan_ends == 1 && scan_error == -ECANCELED);
	feed = false;
}
static bool joined;
/* A second goes by at once, but the driver and the card get done with it: the driver has looked after its queues (it kicks then), and the card has sent
 * all it was given, unless it stands still */
static bool sends(void) { u32 n = 0; for (int q = 0; q < 10; q++) n += txn[q]; return n && !stuck && !dead; }
static void second(void)
{
	bool looked = false, busy = true;
	rtw_os_lock(); nap = starved; rtw_os_delay_us(1000000); u32 was = kicks; rtw_os_unlock();
	while (!looked || busy) { card_time(TURN_US); rtw_os_lock(); looked = looked || kicks != was || died || rtw_firmware_silent(S.hw); busy = sends(); rtw_os_unlock(); }
	rtw_sta_poll();
}
static u32 waiting(void) { u32 n; rtw_os_lock(); n = S.queued + S.in_flight; rtw_os_unlock(); return n; }
static bool drained(int ms) { while (waiting() && ms--) card_time(1000); return !waiting(); }
static u8 ptk[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 };
/* The access point's key messages before there is a key: in clear. One with a new signal right behind it is whole and counts; one that is
 * damaged is lost, and its repeat comes through */
static u32 data_in(u8 *f, u32 i, u32 sn, u64 pn, bool retry);
static u32 clear_in(u8 *f, u32 i, u32 sn, bool retry)
{
	u32 len = data_in(f, i, sn, 0, retry) - 8;
	f[1] &= ~0x40; memmove(f + 28, f + 36, len - 36); f[34] = 0x88; f[35] = 0x8e;
	return len - 8;
}
static void test_before_keys(void)
{
	static u8 f[128];
	rx_next = rx_got = rx_wrong = 0;
	rtw_os_lock();
	card_rx_as(f, clear_in(f, 0, 4000, false), 0x0b, 0, 1 | 0x10 | 23 << 8 | 1 << 18, false);
	rtw_os_unlock();
	card_time(20000);
	OK(rx_got == 1 && !rx_wrong);			/* looked at before its repeat, which would hide the loss */
	rtw_os_lock();
	card_rx_as(f, clear_in(f, 0, 4000, true), 0x0b, 0, 0, false);
	card_rx_as(f, clear_in(f, 1, 4001, false), 0x0b, 0, 1 | 0x10 | 5 << 8, false);
	rtw_os_unlock();
	card_time(20000);
	OK(rx_got == 1 && !rx_wrong);
	rtw_os_lock(); card_rx_as(f, clear_in(f, 1, 4001, true), 0x0b, 0, 0, false); rtw_os_unlock();
	card_time(20000);
	OK(rx_got == 2 && !rx_wrong);
}
static void test_join(bool with_ht)
{
	struct rtw_sta_bss b = { .channel = 1, .beacon_int = 100, .capability = 1 };
	static const u8 rsc[6] = { 0 };
	const u8 *ies = with_ht ? beacon_ht + 36 : beacon + 36; const size_t n = (with_ht ? sizeof beacon_ht : sizeof beacon) - 36;
	int r;
	rtw_os_lock();
	ht = with_ht; memset(&net, 0, sizeof net); net.keys[0] = key_word(ptk);
	rtw_os_unlock();
	b.ies = ies; b.ies_len = n;
	memcpy(b.bssid, ap, 6);
	OK((r = rtw_sta_join(&b)) == 0); if (r) printf("  join: %d, last word: %s\n", r, host_last);
	OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, ies, n) == 0);
	test_before_keys();
	OK((r = rtw_sta_set_key(1, 0, ptk, NULL)) == 0); OK(rtw_sta_set_key(0, 1, gtk, rsc) == 0);
	rtw_os_lock(); net.secure = true; rtw_os_unlock();
	OK(rtw_sta_authorize() == 0);
	joined = !r;
}
static u32 tx_next[8];							/* each tid counts its own frames */
static int send_one(u8 tid)
{
	u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 3, 0x7f, 0x11, 0x22, 0x33, 8, 0, 0x45, (u8)(tid << 5) };
	const u32 i = tx_next[tid], len = 60 + i % 1455;
	int r;
	put_unaligned_le32(i, eth + 40);
	for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
	if (!(r = rtw_sta_tx(eth, len))) tx_next[tid]++;
	return r;
}
static bool send_many(u32 n, u8 tid2)					/* false: it stands still */
{
	for (u32 i = 0, busy = 0; i < n; ) {
		int r = send_one(i % 3 == 2 ? tid2 : 0);
		if (r == 0) { i++; busy = 0; }
		else if (r == -EBUSY && busy++ < 100000) card_time(50);
		else { printf("  after %u frames, %u on the air: %d, last word: %s\n", i, nsent, r, host_last); return false; }
	}
	return true;
}
static void fresh(void) { memset(tx_next, 0, sizeof tx_next); rtw_os_lock(); for (int t = 0; t < 8; t++) net.t[t].next = 0; net.frames = net.holes = net.wrong = 0; rtw_os_unlock(); }
static void test_transmit(u32 frames)						/* no aggregates: every frame once, in order, encrypted, the packet number growing */
{
	fresh();
	OK(send_many(frames, 0)); OK(drained(5000));
	OK(net.frames == frames && !net.holes && !net.wrong && !net.aggrs && !net.asked);
	bool idle = false;
	for (int k = 0; k < 20000 && !idle; k++) { rtw_os_lock(); idle = rtw_tx_idle(S.hw); rtw_os_unlock(); card_time(100); }
	OK(idle);
	printf("  joined: %u frames out in order\n", net.frames);
}
static void eapol(void)
{
	static const u8 f[14 + 99] = { 2, 0, 0, 0, 0, 9, 0, 3, 0x7f, 0x11, 0x22, 0x33, 0x88, 0x8e, 2, 3, 0, 95 };
	OK(rtw_sta_tx(f, sizeof f) == 0);
}
/* an 802.11n network: aggregates, of which some frames get lost, on two tids, with key messages in between */
static void test_aggregates(u32 frames, u32 lose, u32 reports)
{
	u32 a = net.aggrs, in = net.in_aggrs, bars = net.bars, dups = net.dups, was = lost_reports;
	fresh();
	bool on = false;						/* until the sessions stand: on a busy machine the first try can be too late, the next comes a second after */
	for (int k = 0; k < 500 && !on; k++) {
		if (k % 25 == 0) OK(send_many(k ? 8 : 200, 5));
		card_time(20000);
		rtw_os_lock(); on = S.tx_ba[0].state == BA_ON && S.tx_ba[5].state == BA_ON; rtw_os_unlock();
	}
	OK(on);
	rtw_os_lock(); net.lose = lose; lose_report = reports; net.most = 0; rtw_os_unlock();
	for (u32 i = 0; i < 10; i++) { bool ok = send_many((frames - 200) / 10, 5); OK(ok); if (!ok) break; if (i % 3 == 0) eapol(); }
	rtw_os_lock(); net.lose = lose_report = 0; rtw_os_unlock();
	OK(drained(8000));
	send_many(30, 5); OK(drained(5000));				/* so that a hole at the very end shows */
	a = net.aggrs - a; in = net.in_aggrs - in;
	OK(!net.wrong); OK(net.frames + net.holes == tx_next[0] + tx_next[5]);
	OK(net.t[0].next == tx_next[0] && net.t[5].next == tx_next[5]);
	OK(a > 20 && in > a * 3 && net.most > 8);
	if (!lose && !reports) OK(!net.holes && net.dups == dups);
	OK(net.holes <= (reports ? frames / 20 : frames / 500));
	printf("  aggregates, one frame in %u lost, one report in %u: %u frames in %u aggregates (%u at most), %u given up, %u twice, %u block ack requests, %u reports lost\n",
	       lose, reports, in, a, net.most, net.holes, net.dups - dups, net.bars - bars, lost_reports - was);
}
/* the first frames take longer on the air than the driver waits before it asks for a session: none of them may get lost through it */
static void test_session_late(void)
{
	u32 a = net.aggrs, dups = net.dups, n = 0;
	fresh();
	rtw_os_lock(); stuck = true; rtw_os_unlock();
	for (; n < 6; n++) if (send_one(0)) break;
	OK(n == 6); card_time(900000);
	rtw_os_lock(); stuck = false; rtw_os_unlock();
	for (int k = 0; k < 400 && net.aggrs == a; k++) { OK(send_many(20, 0)); card_time(10000); }
	OK(drained(5000));
	OK(net.aggrs > a); OK(net.frames == tx_next[0] && !net.holes && !net.wrong && net.dups == dups);
	printf("  a session asked for with six frames under way for long: %u frames, %u given up, %u twice, %u aggregates\n", net.frames, net.holes, net.dups - dups, net.aggrs - a);
}
static u32 data_in(u8 *f, u32 i, u32 sn, u64 pn, bool retry)
{
	u32 len = 4 + i % 1500;
	memset(f, 0, 44);
	f[0] = 0x88; f[1] = 0x42 | (retry ? 8 : 0); memcpy(f + 4, me, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, ap, 6); put_unaligned_le16((u16)(sn << 4), f + 22);
	f[28] = (u8)pn; f[29] = (u8)(pn >> 8); f[31] = 0x20; put_unaligned_le32((u32)(pn >> 16), f + 32);
	memcpy(f + 36, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	put_unaligned_le32(i, f + 44);
	for (u32 b = 4; b < len; b++) f[44 + b] = (u8)(i * 7 + b);
	memset(f + 44 + len, 0, 8);
	return 44 + len + 8;
}
static u32 in_sn, in_group; static u64 in_pn;
/* far away on a full channel: each frame takes 0.3 s, and every one is reported. That's slow, and no card that stands still */
static void test_slow_link(void)
{
	const u32 logs = host_logs;
	OK(drained(3000)); fresh();
	pace = 300000 / TURN_US;
	OK(send_many(16, 0)); OK(drained(8000));
	pace = 0;
	if (host_logs != logs) printf("  a slow link: %s", host_last);
	OK(host_logs == logs); OK(net.frames == 16 && !net.holes && !net.wrong && !died); OK(drained(3000));
}
static void test_receive(u32 frames)
{
	static u8 f[1700]; u32 i = 0, full = no_room, bad_ones = 0;
	rx_next = rx_got = rx_wrong = rx_group = in_group = 0;
	for (u32 idle = 0, was = 0; i < frames && idle < 30000; idle = i == was ? idle + 1 : 0, was = i) {	/* bursts larger than what the card has buffers for; 3 s of the card's time without a single one: they don't come back */
		rtw_os_lock();
		for (u32 k = rnd(200); k && i < frames; k--) {
			u32 len = data_in(f, i, in_sn, in_pn + 1, false);
			if (rnd(20) == 0) { f[44 + rnd(len - 44)] ^= 0x40; card_rx_as(f, len, 0x87, key_word(ptk), rnd(2) ? 1 | 4 : 1 | 0x10, false); bad_ones++; continue; }	/* checksum wrong, noise */
			if (rnd(40) == 0) { u8 g[24 + 8 + 48 + 8] = { 8, 0x42, 0, 0, 255, 255, 255, 255, 255, 255 }; memcpy(g + 10, ap, 6); memcpy(g + 16, ap, 6);
				if (!rxn[0]) break;
				in_group++; put_unaligned_le16((u16)((in_group & 0xfff) << 4), g + 22); g[24] = (u8)in_group; g[25] = (u8)(in_group >> 8); g[27] = 0x60;
				memcpy(g + 32, "\xaa\xaa\x03\0\0\0\x08\0", 8); g[79] = 0x77; card_rx_as(g, sizeof g, 0x0b, key_word(gtk), 0, false); }
			if (!rxn[0]) { no_room++; break; }
			card_rx_as(f, len, 0x80 | rnd(8), key_word(ptk), 0, false);
			in_pn++; in_sn = (in_sn + 1) & 0xfff; i++;
			if (rnd(30) == 0 && rxn[0]) { len = data_in(f, i - 1, (in_sn - 1) & 0xfff, in_pn, true); card_rx_as(f, len, 0x80, key_word(ptk), 0, false); }	/* our ack got lost */
		}
		rtw_os_unlock();
		card_time(100);
	}
	for (int k = 0; k < 30000 && rx_got < frames; k++) card_time(100);
	OK(rx_got == frames && !rx_wrong); OK(rx_group == in_group && in_group); OK(no_room > full && bad_ones);
	printf("  %u frames in, %u for all, %u wrong, %u damaged ones between them, no room %u times\n", rx_got, rx_group, rx_wrong, bad_ones, no_room - full);
	/* some with a damaged code, under a wrong key, in clear text: not one of these may come through */
	rtw_os_lock();
	card_rx_as(f, data_in(f, 9, in_sn, in_pn + 50, false), 0x80, key_word(ptk) ^ 1, 0, false);
	{ u32 l = data_in(f, 9, in_sn, in_pn + 60, false); f[1] &= ~0x40; card_rx_as(f, l, 0x80, 0, 0, false); }
	rtw_os_unlock();
	card_time(20000);
	OK(rx_got == frames && !rx_wrong);
	/* received to its end, but the chip doesn't call it good: a new signal came right behind it (its number, 23, lies where the key's
	 * number would), or no reason at all. Nothing says that the code was right, so it wasn't */
	for (u32 k = 0; k < 3; k++) {
		static const u32 state[3] = { 1 | 0x10 | 23 << 8 | 1 << 18, 1 | 0x10 | 8 | 23 << 8 | 1 << 18, 1 };
		const u32 before = rx_got;
		rtw_os_lock(); card_rx_as(f, data_in(f, frames, in_sn, in_pn + 1 + k, false), 0x80, key_word(ptk) ^ 1, state[k], false); rtw_os_unlock();
		card_time(20000);
		if (rx_got != before) printf("  a frame came through that nobody has checked, state %x\n", state[k]);
		OK(rx_got == before);
	}
	/* the same with a genuine frame: not taken either, but nothing is remembered of it, so its repeat comes through */
	rtw_os_lock(); card_rx_as(f, data_in(f, frames, in_sn, in_pn + 1, false), 0x80, key_word(ptk), 1 | 0x10 | 23 << 8 | 1 << 18, false); rtw_os_unlock();
	card_time(20000);
	OK(rx_got == frames);
	rtw_os_lock(); card_rx_as(f, data_in(f, frames, in_sn, in_pn + 1, true), 0x80, key_word(ptk), 0, false); rtw_os_unlock();
	card_time(20000);
	frames++; in_pn++; in_sn = (in_sn + 1) & 0xfff;
	OK(rx_got == frames && !rx_wrong);
	/* to us alone but with a group key's number and a high packet number, said to be decrypted (this card itself picks the key by the
	 * sender and would not, no reason to rely on it): refused, and what comes under our own key still does */
	rtw_os_lock();
	for (u32 k = 1; k < 4; k++) { u32 l = data_in(f, frames, in_sn, 0x7fffffffff00ull + k, false); f[31] |= (u8)(k << 6); card_rx_as(f, l, 0x80, key_word(ptk), 0, false); }
	rtw_os_unlock();
	card_time(20000);
	OK(rx_got == frames);
	for (u32 k = 0; k < 20; k++) {
		rtw_os_lock(); card_rx_as(f, data_in(f, frames + k, in_sn, in_pn + 1, false), 0x80, key_word(ptk), 0, false); rtw_os_unlock();
		in_pn++; in_sn = (in_sn + 1) & 0xfff; card_time(500);
	}
	for (int k = 0; k < 3000 && rx_got < frames + 20; k++) card_time(100);
	if (rx_got != frames + 20) printf("  frames to us under the group key: %u of 20 of our own came afterwards\n", rx_got - frames);
	OK(rx_got == frames + 20 && !rx_wrong);
}
static void test_status_lost(void)						/* a receive buffer whose report never comes must not stop those behind it */
{
	static u8 f[1700]; u32 lost, got;
	lost = lost_reports; got = 0; rx_next = rx_got = rx_wrong = 0;
	for (u32 i = 0; i < 600; i++) {
		rtw_os_lock();
		if (!rxn[0]) { rtw_os_unlock(); second(); continue; }
		u32 was = lost_reports; lose_status = i < 590 ? 10 : 0;
		card_rx_as(f, data_in(f, got, in_sn, in_pn + 1, false), 0x80, key_word(ptk), 0, false);
		lose_status = 0;
		in_pn++; in_sn = (in_sn + 1) & 0xfff; got += lost_reports == was;
		rtw_os_unlock();
		if (i % 16 == 0) card_time(500);
	}
	for (int k = 0; k < 20 && rx_got < got; k++) second();
	OK(lost_reports > lost && rx_got == got && !rx_wrong);
	printf("  %u receive reports lost, the other %u frames came\n", lost_reports - lost, rx_got);
}
static bool new_word_in_card(u32 w) { return R(0x8800 + 32 * 4) == w; }
/* a new key while frames go both ways: what came in under the old one is handed on, what is still to go out goes under the new one, nothing in clear */
static void test_rekey(int rounds)
{
	static u8 f[1700]; u32 cut = 0;
	fresh();
	for (int round = 0; round < rounds; round++) {
		u32 i = 0, wait = 0;
		rtw_os_lock();
		rx_next = rx_got = rx_wrong = 0; in_pn = 0x20000 + (u32)round * 1000;
		no_irq = true;						/* they lie in the ring when the key changes */
		for (; i < 40; i++) { card_rx_as(f, data_in(f, i, in_sn, ++in_pn, false), 0x80, key_word(ptk), 0, false); in_sn = (in_sn + 1) & 0xfff; }
		rtw_os_unlock();
		for (int k = 0; k < 150; k++) send_one(k % 3 ? 0 : 5);
		ptk[0] = (u8)(20 + round); ptk[5]++;
		rtw_os_lock(); net.keys[1] = net.keys[0]; net.keys[0] = key_word(ptk); net.by_key[0] = 0; cut = net.by_key[1]; rtw_os_unlock();
		OK(rtw_sta_set_key(1, 0, ptk, NULL) == 0);
		OK(new_word_in_card(key_word(ptk)));
		rtw_os_lock();
		cut = net.by_key[1]; in_pn = 0; no_irq = false;
		for (; i < 80; i++) { card_rx_as(f, data_in(f, i, in_sn, ++in_pn, false), 0x80, key_word(ptk), 0, false); in_sn = (in_sn + 1) & 0xfff; }
		rtw_os_unlock();
		while (rx_got < 80 && wait++ < 20000) card_time(100);
		OK(rx_got == 80 && !rx_wrong); if (rx_got != 80) { printf("  key %d: %u of 80 frames came in, last word: %s\n", round, rx_got, host_last); break; }
		for (int k = 0; k < 50; k++) send_one(0);
		OK(drained(5000)); OK(net.by_key[1] == cut); OK(net.by_key[0] >= 50);
	}
	send_many(30, 5); OK(drained(3000));
	OK(!net.wrong && !net.clear); OK(net.t[0].next == tx_next[0] && net.t[5].next == tx_next[5]);
	printf("  %d new keys: %u frames out, %u thrown away with the old ones\n", rounds, net.frames, net.holes);
}
static void test_scan_joined(void)
{
	struct rtw_sta_scan all = { 0 };
	u32 from, nulls[2] = { 0 }, probes = 0;
	fresh(); feed = true;
	rtw_os_lock(); from = nsent; rtw_os_unlock();
	scan_ends = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) { if (tx_next[0] < 300) send_one(0); card_time(100); }
	OK(scan_ends == 1 && scan_error == 0);
	OK(send_many(100, 0)); OK(drained(5000)); OK(net.frames == tx_next[0] && !net.wrong);
	rtw_os_lock();
	OK(nsent - from < 2048);
	for (; from != nsent; from++) { const u8 *d = sent[from % 2048].d; probes += d[0] == 0x40; if (d[0] == 0x48 || d[0] == 0xc8) nulls[d[1] >> 4 & 1]++; }
	rtw_os_unlock();
	OK(nulls[1] >= 1 && nulls[0] >= 1); OK(probes >= 11);
	printf("  a scan while joined: %u probe requests, %u times away, %u times back, %u frames through\n", probes, nulls[1], nulls[0], net.frames);
}
static void test_interrupts_lost(void)
{
	u32 out, seconds = 0;
	OK(drained(3000)); fresh();
	no_irq = true; nap = starved;
	for (int i = 0; i < 20; i++) send_one(0);
	rtw_os_lock(); out = S.in_flight; rtw_os_unlock();
	OK(out > 0);
	for (; waiting() && seconds < 20; seconds++) second();
	OK(!waiting() && seconds <= 5 && !died && net.frames == 20);
	printf("  %u frames sent without an interrupt, back after %u looks\n", out, seconds);
	no_irq = false;
}
static void test_all_reports_lost(void)
{
	u32 seconds = 0;
	OK(drained(3000)); fresh();
	lose_report = 1; nap = starved;
	for (int i = 0; i < 40; i++) send_one(0);
	card_time(20000);
	for (; waiting() && seconds < 30; seconds++) second();
	lose_report = 0;
	OK(!waiting() && !died);
	printf("  no report at all: all back after %u looks\n", seconds);
	fresh(); send_many(50, 0); OK(drained(3000)); OK(net.t[0].next == 50 && !net.wrong);
}
static void test_stuck(bool for_good)						/* the queue stands still: the chip is set up anew, and goes on. Or not */
{
	u32 seconds = 0;
	OK(drained(3000)); fresh();
	stuck = true; stuck_for_good = for_good; host_quiet = 1;
	for (int i = 0; i < 100; i++) send_one(0);
	for (; (for_good ? !died : waiting()) && seconds < 60; seconds++) second();
	host_quiet = 0;
	if (for_good) {
		u32 from;
		OK(died == 1);
		rtw_os_lock(); from = nsent; stuck = false; rtw_os_unlock();	/* it could go on now: with frames nobody waits for */
		card_time(5000); OK(nsent == from);
	}
	else {
		OK(!waiting() && !died && !stuck);
		send_many(100, 0); OK(drained(3000)); OK(!net.wrong && net.t[0].next == 200);
	}
	printf("  sending stands still%s: %s after %u looks\n", for_good ? " for good" : "", for_good ? "given up" : "goes on", seconds);
	stuck = stuck_for_good = false;
}
static void test_dead(bool at_once, bool idle)					/* pulled out in the middle of it, or with nothing to do */
{
	u32 seconds = 0;
	if (idle) OK(drained(3000)); else for (int i = 0; i < 300; i++) send_one(i % 3 ? 0 : 5);
	rtw_os_lock(); dead = true; rtw_os_unlock(); host_quiet = 1;
	if (!at_once) { for (; !died && seconds < 60; seconds++) { if (!idle) send_one(0); second(); } OK(died == 1 && seconds < 4); }			/* noticed at the next look, not when something else fails */
	printf("  pulled out: given up after %u looks\n", seconds);
}
static void test_sessions_refused(void)					/* an access point that doesn't want them, or says nothing */
{
	net.refuses = true; fresh();
	OK(send_many(600, 0)); OK(drained(3000));
	for (int k = 0; k < 3000 && !net.asked; k++) card_time(1000);	/* asked by a thread of its own, once older frames are out */
	OK(send_many(100, 0)); OK(drained(3000));
	OK(net.asked == 1 && !net.aggrs && net.frames == 700 && !net.holes);
}
extern void *stdout; int setvbuf(void *, char *, int, size_t);
static bool begin(void)
{
	int r;
	OK((r = rtw_sta_start(NULL)) == 0);
	if (r) printf("  start: %d, last word: %s\n", r, host_last);
	else OK(host_master);
	card_time(20000);
	feed = true;
	return !r;
}
static void end(void) { rtw_sta_stop(); OK(!host_master); feed = joined = false; no_irq = false; }
static u32 say_srev;
static int plug(unsigned c)
{
	int r;
	rtw_os_lock();
	dead = stuck = stuck_for_good = no_irq = false; lose_report = lose_status = 0; died = 0;
	memset(regs, 0, sizeof regs); off_with_you(); srev = say_srev ? say_srev : cards_known[c].srev; rom_burn(cards_known[c].id); master_on = 0; memset(&net, 0, sizeof net);
	rtw_os_unlock();
	r = rtw_sta_probe(NULL, 0x168c, cards_known[c].id, 0x168c, cards_known[c].id, &ev, NULL);
	return r;
}
static bool found(unsigned c)
{
	int r = plug(c);
	OK(r == 0);
	if (r) printf("  %s: %d, last word: %s\n", cards_known[c].name, r, host_last);
	return !r;
}
static void test_rom(unsigned c)			/* calibration nobody can read, and domains the list of 2009 doesn't know */
{
	static const u16 domains[] = { 0x60, 0x64, 0x65, 0x6a, 0x6c, 0x10, 0x30, 0x37, 0x8348, 0x8114, 0x8188, 0x6d, 0x14, 0x1ff, 0x83e7, 0xffff, 0 };
	u8 mac[6]; char fw[32]; unsigned bands;
	for (rom_kind = ROM_BLANK; rom_kind <= ROM_LONG; rom_kind++) { int r = plug(c); OK(r != 0); if (!r) rtw_sta_remove(); gone(__LINE__); }
	rom_kind = ROM_GOOD;
	for (unsigned i = 0; i < ARRAY_SIZE(domains); i++) {
		rom_domain = domains[i];
		if (!found(c)) { printf("  domain %x\n", rom_domain); continue; }
		rtw_sta_info(mac, fw, &bands); OK(!memcmp(mac, rom_mac, 6)); OK(bands);
		rtw_sta_remove(); gone(__LINE__);
	}
	rom_domain = 0x60;
}
static void test_no_card(unsigned c)		/* parts of a system on a chip, and nothing known: refused without a look at that system's memory */
{
	static const u32 versions[] = { 0x200, 0x300, 0x400, 0x500, 0, 0x1000, 0xfffc0 };
	for (unsigned i = 0; i < ARRAY_SIZE(versions); i++) {
		int r;
		say_srev = versions[i] << 12 | 0x3ff;
		r = plug(c); OK(r != 0); if (!r) rtw_sta_remove(); gone(__LINE__);
		say_srev = 0;
	}
}
static void test_dies(unsigned c)		/* it falls silent at one read after the other, from the first of the probe to the joined station */
{
	u32 probe, start, n = 0, refused = 0;
	host_quiet = 1;
	dies_at = ~0u; nread = 0; if (found(c)) { probe = nread; OK(rtw_sta_start(NULL) == 0); rtw_os_lock(); start = nread; rtw_os_unlock(); rtw_sta_stop(); rtw_sta_remove(); } else return;
	gone(__LINE__);
	for (u32 k = 1; k < start; k += 1 + start / 150 + rnd(start / 150 + 1), n++) {
		int r;
		dies_at = k; nread = 0; alarm(20);
		r = plug(c);
		if (r) refused++; else { rtw_sta_start(NULL); card_time(300); rtw_sta_poll(); rtw_sta_stop(); rtw_sta_remove(); }
		dies_at = 0; dead = false; gone(__LINE__);
	}
	printf("  silent from one of %u places on (%u reads for the probe, %u with the start): refused %u times\n", n, probe, start, refused);
	OK(refused && refused < n);
	host_quiet = 0;
}
static void test_odd(unsigned c, u32 rounds)	/* registers and reports full of nonsense: whatever comes of it, no wild access, no standing still, and all of it can be taken down */
{
	u32 refused = 0, given = 0;
	host_quiet = 1;
	for (u32 k = 0; k < rounds; k++) {
		struct rtw_sta_scan all = { 0 };
		bool late_on = k & 1;			/* from the probe on, or only once it runs */
		int r;
		alarm(60); seed = 77 + k * 1009 + c;
		if (!late_on) odd = 3000 >> k % 4;
		r = plug(c);
		if (r) { refused++; odd = 0; gone(__LINE__); continue; }
		if (rtw_sta_start(NULL) == 0) {
			odd = 40 << k % 5;
			feed = true; ht = k & 2;
			rtw_sta_scan(&all);
			for (int i = 0; i < 300 && !died; i++) { card_time(100); if (i % 50 == 0) second(); }
			rtw_sta_scan_abort();
			given += !!died; feed = false;
		}
		rtw_sta_stop(); rtw_sta_remove(); odd = 0; gone(__LINE__);
	}
	ht = false; host_quiet = 0;
	printf("  nonsense for %u rounds: refused %u times, given up %u times\n", rounds, refused, given);
}
static void test_odd_joined(void)		/* the same with frames going both ways; keys and sessions are there */
{
	static u8 f[1700];
	host_quiet = 1; odd = 300;
	for (int i = 0; i < 2000 && !died; i++) {
		rtw_os_lock(); if (!dead) card_rx_as(f, data_in(f, (u32)i, (u16)(in_sn + i) & 0xfff, in_pn + 1 + (u32)i, i % 7 == 0), 0x80 | rnd(128), key_word(ptk), 0, i & 1); rtw_os_unlock();
		send_one(i % 3 ? 0 : 5); if (i % 100 == 0) second(); else card_time(50);
	}
	printf("  nonsense while joined: %s\n", died ? "given up" : "still there");
	for (int i = 0; i < 100 && !died; i++) send_one(0);
}
static void test_fatal(void)			/* a chip that reports a fault each time it was set up anew: given up in the end */
{
	u32 seconds = 0;
	OK(drained(3000)); fresh();
	host_quiet = 1; rtw_os_lock(); faulty_chip = 3; rtw_os_unlock();
	for (int i = 0; i < 4; i++) second();
	OK(!died && !faulty_chip); send_many(100, 0); OK(drained(3000)); OK(net.t[0].next == 100);	/* three of them are lived through */
	for (int i = 0; i < 40; i++) second();
	alarm(60); rtw_os_lock(); faulty_chip = ~0u; rtw_os_unlock();	/* a driver that never gives up doesn't come back from here: say so before mutants.sh's time is over */
	for (; !died && seconds < 30; seconds++) second();
	OK(died == 1);
	printf("  a fault reported without an end: given up after %u looks\n", seconds);
	alarm(300); rtw_os_lock(); faulty_chip = 0; rtw_os_unlock(); host_quiet = 0;
}
static void late(int s) { (void)s; printf("FAIL it stands still, after %s:%d\n", at, at_line); fflush(NULL); _exit(1); }
extern char *getenv(const char *);
int main(void)			/* CARDS=n: only the first n cards. STARVED=1: its thread gets no processor for 0.2 s whenever seconds go by with frames under way; nothing may come of it */
{
	const char *few = getenv("CARDS"); starved = getenv("STARVED") != NULL;
	setvbuf(stdout, NULL, 2, 0);
	unsigned long t;
	memcpy(beacon_ht, beacon, sizeof beacon);
	{ u8 *e = beacon_ht + sizeof beacon; e[0] = 45; e[1] = 26; e[2] = 0x2c; e[4] = 0x13; e[5] = e[6] = 0xff; e[28] = 61; e[29] = 22; e[30] = 1; }
	host_on_master = on_master; host_clock = card_clock; host_sleeps = card_time;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, irq_thread, NULL);
	for (unsigned c = 0; c < (few ? (unsigned)(*few - '0') : ARRAY_SIZE(cards_known)); c++) {
		signal(14, late); alarm(300);
		test_rom(c); test_no_card(c); test_dies(c); test_odd(c, 40); alarm(300); fflush(NULL);
		if (!found(c)) continue;
		{ u8 mac[6]; char fw[32]; unsigned bands; rtw_sta_info(mac, fw, &bands); printf("%s: firmware '%s', bands %u\n", cards_known[c].name, fw, bands); OK(bands); }
		if (begin()) end();
		if (begin()) { test_scan(); end(); }
		if (begin()) { test_join(false); if (joined) { test_transmit(1500); test_receive(1000); test_slow_link(); } end(); }
		if (begin()) {
			test_join(true);
			if (joined) {
				test_aggregates(3000, 0, 0); test_aggregates(3000, 8, 0); test_aggregates(3000, 0, 12); test_aggregates(2000, 10, 20);
				test_receive(5000); test_status_lost(); test_rekey(12); test_scan_joined();
				test_interrupts_lost(); test_all_reports_lost(); test_stuck(false);
				for (int i = 0; i < 300; i++) send_one(0);		/* stopped with all of them under way */
			}
			end();
		}
		if (begin()) { test_join(true); if (joined) test_session_late(); end(); }
		if (begin()) { test_join(true); if (joined) test_sessions_refused(); end(); }
		OK(master_on >= 4); OK(!died);
		rtw_sta_remove(); gone(__LINE__);
		/* the ways to an end */
		if (found(c) && begin()) { test_join(true); test_dead(false, true); end(); rtw_sta_remove(); gone(__LINE__); }
		host_quiet = 0;
		if (found(c) && begin()) { test_join(true); test_dead(false, false); end(); rtw_sta_remove(); gone(__LINE__); }
		if (found(c) && begin()) { test_join(true); test_dead(true, false); end(); rtw_sta_remove(); gone(__LINE__); host_quiet = 0; }
		if (found(c) && begin()) { test_join(true); test_stuck(true); end(); rtw_sta_remove(); gone(__LINE__); }
		host_quiet = 0;
		if (found(c) && begin()) { test_join(true); test_fatal(); end(); rtw_sta_remove(); gone(__LINE__); }
		if (found(c) && begin()) { test_join(true); if (joined) test_odd_joined(); end(); rtw_sta_remove(); odd = 0; gone(__LINE__); }
		host_quiet = 0;
	}
	OK(!outside); OK(!faults);
	printf("ath9k: %d checks, %d failed\n", checks, bad);
	exit(sentEnd("ath9k unset", 500) || bad);
}
