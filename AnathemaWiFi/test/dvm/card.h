/*
 * card.h: the made-up card behind test_card.c: registers, the two reset-proof memories, the loader of the firmware, a "firmware" that
 * answers commands, the send scheduler with its block ack queues, the receive ring and the table of interrupt causes. It complains about
 * whatever a real one would trip over.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/dvm/dvm_hw.h"
extern char *getenv(const char *);
#pragma clang diagnostic ignored "-Wbuiltin-requires-header"
void *fopen(const char *, const char *); size_t fread(void *, size_t, size_t, void *); size_t fwrite(const void *, size_t, size_t, void *); int fclose(void *); int snprintf(char *, size_t, const char *, ...);
extern int anx_AES_Setkey(void *, const u8 *, int); extern void anx_AES_Encrypt(void *, const u8 *, u8 *);

static u32 apmg[0x400], sched[0x100], sram[0x4000];			/* 0x3000, 0xa02c00, and the data memory from 0x800000 on */
#define S_(a) sched[(a) / 4]
#define SCHED_AT 0x1000u						/* of the scheduler's part in sram[] */
static u8 text[0x40000], data[0x20000]; static u32 text_n, data_n;	/* what was loaded */
static struct { u8 *f; const u8 *p[6]; u32 n[6]; } file;		/* the firmware file: by type of its part */
static bool rfkill, hot, mute; static u32 running, ready_in, calibrated, sent_back, asked_for, cmds[8]; static u64 cmd_late;	/* MUTE: no command is answered; CMD_LATE: turns until one is */
static u64 cmd_at[256];
static struct { bool on; u8 mac[6], key[16]; u16 off; bool has_key; } nodes[16]; static bool rated[16], powered, rxon_five; static u32 rxon_filter; static u16 rxon_chan;
static struct { u8 done[256], tries[256]; } aggr_of[20]; static u8 wptr[20];
static u32 rx_at, ict_at;
/* the list of attempts each station was given. WEAK: how far the access point hears: 1 only the oldest rates (1 to 11 Mbit/s), 2 everything but 802.11n. The list is walked
 * from its first entry to its last, a frame of an aggregate alone from the first old rate on (as if_iwn.c of OpenBSD fills it too; what the real firmware does there is not known) */
static struct iwn_cmd_link_quality lists[16]; static u32 weak, on_air[3];	/* ON_AIR: attempts with 802.11n, with 6 to 54, with 1 to 11 */
static u8 entry_flags(u32 id, u32 try) { return lists[id & 15].retry[try < 15 ? try : 15].rflags; }
static bool ap_hears(u8 rflags)
{
	const u32 kind = rflags & IWN_RFLAG_MCS ? 0 : rflags & IWN_RFLAG_CCK ? 2 : 1;
	on_air[kind]++;
	return !weak || kind == 2 || (weak == 2 && kind);
}
static struct { u8 type, qid, idx; u16 n; u8 d[560]; } owed_notes[64]; static u32 nnotes;
static struct { bool on, abort; u32 n, at, active; u64 until, home; u16 chan[64], ms[64]; u8 essids, probe[600]; u32 probe_n; struct { u8 n, d[32]; } name[20]; } scan;
#define now_turns() __atomic_load_n(&turns, __ATOMIC_ACQUIRE)
static u64 turns;
#define CMDQ 4

static bool awake(void) { return (R(0x24) & 5) == 5 || (R(0x24) & 4); }
static bool locked_in(const char *what) { if (!(R(0x24) & 8) || !(R(0x24) & 4)) { FAULT("%s without having woken the card", what); return false; } return true; }
static void raise(u32 bits)
{
	isr |= bits;
	if (R(0xa0) >> 31 && host_master) {
		u32 *t = host_dma((u64)(R(0xa0) & 0x7ffffff) << 12, 4096), v = (bits & 0xff) | (bits >> 24 & 0xff) << 8;
		if (!t) { FAULT("the table of causes is no memory"); return; }
		t[ict_at] |= v; ict_at = (ict_at + 1) & 1023;
	}
}
static bool line(void) { return !dead && !no_irq && isr & R(0x0c); }
static u32 rx_ring(void) { return 1u << (R(0x1c00) >> 20 & 15); }
static u32 room(void) { return R(0x1c00) >> 31 ? (R(0x1bc8) - rx_at) & (rx_ring() - 1) : 0; }
static void nonsense(u32 *t, int words)					/* one word, or all of them */
{
	int all = rnd(8) == 0;
	if (!all && rnd(3)) return;
	for (int i = 0, one = (int)rnd((u32)words); i < words; i++)
		if (all || i == one) t[i] = rnd(6) ? (u32)rnd(0x8000) << 17 ^ (u32)rnd(0x8000) << 8 ^ rnd(0x8000) : ~0u;
}
static u32 rx_off; static bool packs, one_each;			/* PACKS: several packets in a buffer, whatever the driver asked for; ONE_EACH: not at the moment */
static void rx_close(void)			/* the buffer it writes to is full, or nothing more comes for now */
{
	u16 *stat = host_dma((u64)R(0x1bc0) << 4, 16);
	if (!rx_off || !stat) return;
	rx_off = 0; rx_at = (rx_at + 1) & (rx_ring() - 1);
	__atomic_store_n(stat, (u16)(odd && rnd(200) == 0 ? rnd(0x8000) : rx_at), __ATOMIC_RELEASE);
	raise(0x80000008);
}
static bool rx_post(u8 type, u8 qid, u8 idx, const void *a, u32 an, const void *b, u32 bn)
{
	const u32 *ring = host_dma((u64)R(0x1bc4) << 8, 4 * rx_ring()), all = 8 + an + bn; u8 *buf;
	if (rx_off + all > 4096) rx_close();
	if (!room()) return false;
	if (!host_master) { FAULT("receives without the bus"); return false; }
	if (!ring || !host_dma((u64)R(0x1bc0) << 4, 16) || !(buf = host_dma((u64)ring[rx_at] << 8, 4096))) { FAULT("receive buffer %u is no memory", rx_at); return false; }
	struct iwn_rx_desc *d = (void *)(buf + rx_off);
	d->len = 4 + an + bn; d->type = type; d->flags = 0; d->qid = qid; d->idx = idx;
	if (an) memcpy(d + 1, a, an);
	if (bn) memcpy((u8 *)(d + 1) + an, b, bn);
	if (odd) nonsense((u32 *)(void *)d, (int)all / 4);
	rx_off += (all + 63) & ~63u;
	if (!packs || one_each || rnd(6) == 0) rx_close();
	return true;
}
static void note(u8 type, u8 qid, u8 idx, const void *p, u32 n)		/* as soon as there is a buffer, and in order */
{
	if (nnotes == 64 || n > sizeof owed_notes[0].d) { FAULT("the driver takes none of 64 notes"); return; }
	owed_notes[nnotes].type = type; owed_notes[nnotes].qid = qid; owed_notes[nnotes].idx = idx; owed_notes[nnotes].n = (u16)n; memcpy(owed_notes[nnotes++].d, p, n);
}
static void card_notes(void)
{
	u32 i = 0;
	for (; i < nnotes && rx_post(owed_notes[i].type, owed_notes[i].qid, owed_notes[i].idx, owed_notes[i].d, owed_notes[i].n, NULL, 0); i++) ;
	if (i) memmove(owed_notes, owed_notes + i, (nnotes -= i) * sizeof owed_notes[0]);
}
static void card_state(void);
static void off_with_you(void)						/* what a reset forgets */
{
	if (running == 2 && getenv("SHOW")) card_state();
	running = ready_in = nnotes = rx_at = rx_off = ict_at = isr = text_n = data_n = 0; powered = false; rxon_filter = 0; rxon_chan = 0;
	memset(sched, 0, sizeof sched); memset(sram, 0, sizeof sram); memset(nodes, 0, sizeof nodes); memset(rated, 0, sizeof rated); memset(&scan, 0, sizeof scan);
	memset(wptr, 0, sizeof wptr); memset(aggr_of, 0, sizeof aggr_of); stuck &= stuck_for_good; memset(cmds, 0, sizeof cmds); sent_back = 0;
}
static bool q_on(int q) { const u32 v = S_(0x10c + 4 * q); return (v & 8) && S_(0x10) >> (v & 7) & 1; }	/* each queue goes out through the one of the eight outputs that it names */
static u8 rd(int q) { return (u8)S_(0x68 + 4 * q); }

/* ---- one descriptor ---- */
static u8 *part(const struct iwn_tx_desc *d, int i, u32 *n) { const u16 hl = d->segs[i].len; *n = hl >> 4; return *n ? host_dma(d->segs[i].addr | (u64)(hl & 15) << 32, *n) : NULL; }
static const struct iwn_tx_desc *desc_of(int q, u8 idx)
{
	const u32 base = q < 16 ? R(0x19d0 + 4 * q) : R(0x1bf0 + 4 * (q - 16)); const struct iwn_tx_desc *d = base ? host_dma(((u64)base << 8) + idx * 128u, 128) : NULL;
	if (!d || !d->nsegs || d->nsegs > 20) { FAULT("queue %d: no descriptor %u", q, idx); return NULL; }
	sentLook("descriptor", d, 4 + d->nsegs * 6);
	return d;
}
static struct iwn_cmd_data *frame_of(int q, u8 idx, u32 *at)		/* the frame goes to sent[*AT], as the driver laid it down (two bytes behind a header of 26) */
{
	const struct iwn_tx_desc *d = desc_of(q, idx); u32 n, k = nsent % 2048, len = 0;
	if (!d) return NULL;
	u8 *c = part(d, 0, &n);
	struct iwn_cmd_data *tx = (void *)(c + 4);
	if (!c || n < 4 + sizeof *tx + 16 || c[0] != IWN_CMD_TX_DATA || c[2] != idx || c[3] != q) { FAULT("queue %d, %u: no frame", q, idx); return NULL; }
	if (n & 3 && d->nsegs > 1) FAULT("a first piece of %u bytes", n);
	sentLook("command", c, 4 + sizeof *tx);
	for (int i = 0; i < d->nsegs; i++) {
		u32 l; const u8 *b = part(d, i, &l);
		if (!i) { b += 4 + sizeof *tx; l -= 4 + (u32)sizeof *tx; }
		if (!b || len + l > sizeof sent[k].d) { FAULT("queue %d, %u: piece %d is no memory", q, idx, i); return NULL; }
		sentLook("frame", b, l); memcpy(sent[k].d + len, b, l); len += l;
	}
	const u8 *f = sent[k].d; const u32 hl = (f[0] & 0x8c) == 0x88 ? 26 : f[0] == 0x84 ? 16 : 24, pad = hl & 3; u64 dram = (u64)S_(8) << 10; const u16 *w = host_dma(dram + (u32)q * 640, 640);
	if (len != tx->len + pad || !(tx->flags & IWN_TX_NEED_PADDING) != !pad) FAULT("%u bytes in the descriptor, %u in the command, %u to fill up", len, tx->len, pad);
	if (!w || w[idx] != (u16)(tx->id << 12 | (tx->len + 8 + (tx->security ? 8 : 0))) || (idx < 64 && w[256 + idx] != w[idx])) FAULT("the scheduler's table says %x for a frame of %u", w ? w[idx] : 0, tx->len);
	if (host_dma(tx->loaddr | (u64)tx->hiaddr << 32, 4) != (void *)&tx->scratch) FAULT("the scratch word is elsewhere");
	if (!(f[1] & 0x40) != !tx->security || (tx->security && tx->security != IWN_CIPHER_CCMP)) FAULT("cipher %u and the frame's header don't agree", tx->security);
	if (tx->id > 15 || !nodes[tx->id & 15].on || (tx->flags & IWN_TX_LINKQ && !rated[tx->id & 15])) FAULT("to station %u, which it doesn't know", tx->id);
	if (!(tx->flags & IWN_TX_LINKQ) && !(tx->rflags & (3 << 6))) FAULT("a rate without an antenna");
	if (!(f[4] & 1) != !!(tx->flags & (IWN_TX_NEED_ACK | IWN_TX_IMM_BA))) FAULT("frame %02x: acknowledgement %x", f[0], tx->flags);
	if (!powered) FAULT("sends without a power limit");
	if ((asked_for & 2) && (cmds[204 / 32] >> 204 % 32 & 3) != 3) FAULT("sends without the rules for Bluetooth");
	sent[k].len = len; sent[k].has_key = tx->security; sent[k].key = tx->security ? get_unaligned_le32(tx->key) : 0; *at = k; nsent++;
	return tx;
}

/* ---- sending ---- */
static void tx_report(int q, u8 idx, u32 n, const u32 *status, u32 ssn, u32 tries, u8 rate, u8 rflags)
{
	u8 b[sizeof(struct iwn5000_tx_stat) + 65 * 4] = { 0 }; struct iwn5000_tx_stat *s = (void *)b; const u32 head = offsetof(struct iwn5000_tx_stat, stat);
	if (lose_report && rnd(lose_report) == 0) { lost_reports++; return; }
	s->nframes = (u8)n; s->ackfailcnt = (u8)tries; s->rate = rate; s->rflags = rflags; s->ratid = q >= 10 ? (u8)(q - 10) : 8;
	memcpy(b + head, status, n * 4); memcpy(b + head + n * 4, &ssn, 4);
	note(IWN_TX_DONE, (u8)q, idx, b, head + n * 4 + 4);
}
static void card_aggregate(int q)
{
	const u8 from = rd(q), tid = (u8)(q - 10); u16 first = 0, ssn = 0; u32 n = 0, taken = 0, status[64], tries = 0; u8 at[64]; struct session *t = &net.t[tid & 7]; bool any = false, gave_up = false;
	if (((u16 *)(void *)sram)[(SCHED_AT + 0x7e0) / 2 + q] != tid || sram[(SCHED_AT + 0x604 + 8 * q) / 4] != (64u << 16 | 64)) FAULT("queue %d belongs to nobody", q);
	if (nodes[0].off >> tid & 1) FAULT("an aggregate of tid %u, which the station's entry forbids", tid);
	if (!t->on) FAULT("an aggregate of tid %u without a session", tid);
	for (u8 i = from; i != wptr[q] && (u8)(i - from) < 64 && n < 32; i++) {
		u32 k; struct iwn_cmd_data *tx;
		if (aggr_of[q].done[i] || !(tx = frame_of(q, i, &k))) continue;
		const u8 *f = sent[k].d; const u16 sn = get_unaligned_le16(f + 22) >> 4;
		if ((f[0] & 0x8c) != 0x88 || (f[24] & 15) != tid || (sn & 255) != i) FAULT("place %u of queue %d has number %u, tid %u", i, q, sn, f[24] & 15);
		if (!any) first = (u16)(sn - (u8)(i - from)) & 0xfff;
		const u8 with = entry_flags(IWN_ID_BSS, aggr_of[q].tries[i]);
		if (weak && n && !(with & IWN_RFLAG_MCS)) break;
		any = true; at[n] = i; status[n++] = 1;
		if (aggr_of[q].tries[i]++ > tries) tries = aggr_of[q].tries[i];
		in_aggregate = true;
		if (ap_hears(with) && ap_takes(f, sent[k].len, sent[k].key)) { taken++; aggr_of[q].done[i] = 1; }
		in_aggregate = false;
		if ((aggr_of[q].tries[i] > 12 || (weak && !(with & IWN_RFLAG_MCS))) && n == 1) break;	/* the last tries it makes alone, as a whole */
	}
	if (!n) { S_(0x68 + 4 * q) = wptr[q]; return; }
	if (n == 1 && !taken && aggr_of[q].tries[at[0]] > 16) aggr_of[q].done[at[0]] = gave_up = true, t->skipped++;
	u8 i = from; for (; i != wptr[q] && aggr_of[q].done[i]; i++) aggr_of[q].done[i] = aggr_of[q].tries[i] = 0;
	S_(0x68 + 4 * q) = i; ssn = (u16)(first + (u8)(i - from)) & 0xfff;
	if (n > 1) { net.aggrs++; net.in_aggrs += n; if (n > net.most) net.most = n; tx_report(q, at[0], n, status, ssn, 0, 7, IWN_RFLAG_MCS | 1 << 6); }
	else { status[0] = taken ? 1 : 0x83; if (taken || gave_up) tx_report(q, at[0], 1, status, ssn, 0, 7, IWN_RFLAG_MCS | 1 << 6); return; }
	if (!taken) return;
	struct iwn_compressed_ba ba = { .tid = tid, .seq = (u16)(first << 4), .bitmap = t->sb_map, .qid = (u16)q, .ssn = ssn, .nframes_sent = (u8)n, .nframes_acked = (u8)taken };
	memcpy(ba.macaddr, ap, 6);
	if (lose_report && rnd(lose_report) == 0) { lost_reports++; return; }
	note(IWN_RX_COMPRESSED_BA, 0x80, 0, &ba, sizeof ba);
}
static bool sending(void) { if (running == 2 && !stuck && !dead) for (int q = 0; q < 20; q++) if (q != CMDQ && q_on(q) && rd(q) != wptr[q]) return true; return false; }
static void card_tx(void)							/* one frame, or an aggregate, of the highest queue that has any */
{
	int q = 0; u32 k, status; struct iwn_cmd_data *tx;
	while (q < 20 && (q == CMDQ || rd(q) == wptr[q] || !q_on(q))) q++;
	if (stuck || q == 20 || running != 2 || (scan.on && !scan.home) || tx_wait--) return;
	tx_wait = pace ? pace : rnd(slow);
	if (!host_master) { FAULT("sends without the bus"); wptr[q] = rd(q); return; }
	away = net.lose && rnd(12) == 0;
	if (q >= 10) { if (S_(0x248) >> q & 1) { card_aggregate(q); return; } FAULT("queue %d is none for aggregates", q); }
	const u8 i = rd(q);
	S_(0x68 + 4 * q) = (u8)(i + 1);
	if (!(tx = frame_of(q, i, &k))) return;
	bool ok = false; u32 tries = 0;						/* it tries again by itself, each time the same number */
	u8 f[2400]; memcpy(f, sent[k].d, sent[k].len);
	for (; tries <= tx->data_ntries && !ok; tries++) { ok = ap_hears(tx->flags & IWN_TX_LINKQ ? entry_flags(tx->id, tx->linkq + tries) : tx->rflags) && ap_takes(f, sent[k].len, sent[k].key); f[1] |= 8; }
	status = ok ? 1 : 0x83;
	if (weak && tx->flags & IWN_TX_LINKQ) tx_report(q, i, 1, &status, 0, tries - 1, lists[tx->id].retry[tries - 1].plcp, lists[tx->id].retry[tries - 1].rflags);
	else tx_report(q, i, 1, &status, 0, tries - 1, tx->flags & IWN_TX_LINKQ ? 0xd : tx->plcp, tx->flags & IWN_TX_LINKQ ? 1 << 6 : tx->rflags);
}

/* ---- commands ---- */
static void scan_begin(const u8 *p, u32 n)
{
	const struct iwn_scan_hdr *h = (const void *)p; const struct iwn_cmd_data *tx = (const void *)(h + 1); const struct iwn_scan_essid *e = (const void *)(tx + 1); const u8 *body = (const u8 *)(e + 20);
	const struct iwn_scan_chan *c = (const void *)(body + tx->len);
	if (scan.on) FAULT("a scan within a scan");
	if (h->len != n || (const u8 *)(c + h->nchan) != p + n || !h->nchan || h->nchan > 64 || tx->len > sizeof scan.probe) { FAULT("a scan of %u bytes, %u channels, that makes no sense", n, h->nchan); return; }
	if (!nodes[tx->id & 15].on || !tx->rflags || !h->rxchain) FAULT("a scan it can't send for");
	memset(&scan, 0, sizeof scan); scan.on = true; scan.n = h->nchan; memcpy(scan.probe, body, scan.probe_n = tx->len);
	for (; scan.essids < 20 && e[scan.essids].len; scan.essids++) { scan.name[scan.essids].n = e[scan.essids].len; memcpy(scan.name[scan.essids].d, e[scan.essids].data, 32); }
	for (u32 i = 0; i < scan.n; i++) {
		scan.chan[i] = c[i].chan | (c[i].flags & 1 ? 0x8000 : 0); scan.ms[i] = c[i].flags & 1 ? c[i].active : c[i].passive;
		if (c[i].active >= c[i].passive || !c[i].passive || !c[i].chan) FAULT("channel %u: %u ms, %u ms", c[i].chan, c[i].active, c[i].passive);
		if (c[i].chan > 14 && !(asked_for & 4)) FAULT("channel %u on a card without the 5 GHz band", c[i].chan);
		if (c[i].flags & 1 && (c[i].chan == 12 || c[i].chan == 13 || (c[i].chan >= 52 && c[i].chan <= 144))) FAULT("sends on channel %u unasked", c[i].chan);
	}
	scan.home = 0; scan.until = 0;
	if (rxon_filter & IWN_FILTER_BSS && (!h->max_out || !h->pause_scan)) FAULT("a scan that never comes back to the access point");
}
static void card_scan(void)
{
	if (!scan.on || now_turns() < scan.until) return;
	if (scan.at == scan.n || scan.abort) {
		struct iwn_stop_scan s = { .nchan = (u8)scan.at, .status = scan.abort ? 2 : 1 };
		scan.on = false; note(IWN_STOP_SCAN, 0x80, 0, &s, sizeof s);
		return;
	}
	if (rxon_filter & IWN_FILTER_BSS && !scan.home && scan.at) { scan.home = 1; scan.until = now_turns() + 100; return; }
	scan.home = 0;
	const u16 c = scan.chan[scan.at]; scan.active = c & 0x7fff;
	if (c & 0x8000) for (int i = -1; i < scan.essids; i++) {
		u8 *f = sent[nsent % 2048].d; memcpy(f, scan.probe, 24); f[24] = 0; f[25] = i < 0 ? 0 : scan.name[i].n; if (i >= 0) memcpy(f + 26, scan.name[i].d, 32);
		sent[nsent % 2048].len = 26 + f[25]; nsent++;
	}
	scan.until = now_turns() + scan.ms[scan.at++] * 10u;
}
static struct iwn_phy_calib_made { struct iwn_phy_calib h; u8 d[28]; } made(u8 code) { struct iwn_phy_calib_made m = { .h = { code, 0, 1, 1 } }; for (int i = 0; i < 28; i++) m.d[i] = (u8)(code * 7 + i); return m; }
static const u8 results[] = { IWN5000_PHY_CALIB_DC, IWN5000_PHY_CALIB_LO, IWN5000_PHY_CALIB_TX_IQ, IWN5000_PHY_CALIB_BASE_BAND, IWN5000_PHY_CALIB_TX_IQ_PERIODIC };
static void statistics(u8 type, u8 qid, u8 idx)
{
	struct iwn_stats s = { .flags = rxon_five ? 0 : 2 };
	s.rx.general.beacons = 10; for (int i = 0; i < 3; i++) { s.rx.general.noise[i] = 40; s.rx.general.rssi[i] = 50; s.rx.general.energy[i] = 60; }
	s.general.temp = 45;
	note(type, qid, idx, &s, sizeof s);
}
static void card_command(void)
{
	const u8 idx = rd(CMDQ);
	if (!running || mute || !q_on(CMDQ) || idx == wptr[CMDQ] || now_turns() < cmd_at[idx] + cmd_late) return;
	const struct iwn_tx_desc *d = desc_of(CMDQ, idx); u32 n;
	S_(0x68 + 4 * CMDQ) = (u8)(idx + 1);
	if (!d) return;
	const u8 *c = part(d, 0, &n), *p = c + 4;
	if (!c || n < 4 || d->nsegs != 1 || c[2] != idx || c[3] != CMDQ) { FAULT("command %u is none", idx); return; }
	sentLook("command", c, n); n -= 4; cmds[c[0] / 32] |= 1u << c[0] % 32;
	u32 answer = 0; bool answered = false;
	switch (c[0]) {
	case IWN5000_CMD_CALIB_CONFIG:
		if (running != 1) break;					/* the running one is told to go on with it, and says nothing */
		for (u32 i = 0; i < 5; i++) { struct iwn_phy_calib_made m = made(results[i]); note(IWN5000_CALIBRATION_RESULT, 0x80, 0, &m, sizeof m); }
		note(IWN5000_CALIBRATION_DONE, 0x80, 0, &answer, 4);
		break;
	case IWN_CMD_PHY_CALIB:
		for (u32 i = 0; i < 5 && running == 2; i++) if (p[0] == results[i]) { struct iwn_phy_calib_made m = made(p[0]); if (n != sizeof m || memcmp(p, &m, n)) FAULT("calibration %u comes back changed", p[0]); else sent_back |= 1u << i; }
		break;
	case IWN_CMD_RXON: {
		const struct iwn_rxon *r = (const void *)p;
		if (running != 2 || sent_back != 31)
			 FAULT("goes on the air without its calibration (%x)", sent_back);
		if (!(cmds[155 / 32] >> 155 % 32 & 1) || !(cmds[152 / 32] >> 152 % 32 & 1)) FAULT("on the air without Bluetooth's or the antennas' settings");
		if (n != IWN5000_RXONSZ || !r->chan || !r->rxchain || memcmp(r->myaddr, me, 6)) FAULT("settings of the radio that make no sense");
		if (!(r->filter & IWN_FILTER_BSS)) { memset(nodes, 0, sizeof nodes); memset(rated, 0, sizeof rated); } else if (memcmp(r->bssid, ap, 6)) FAULT("joined to somebody else");
		rxon_filter = r->filter; rxon_chan = r->chan; rxon_five = !(r->flags & IWN_RXON_24GHZ); powered = false;
		if (rxon_five != (r->chan > 14)) FAULT("channel %u in the wrong band", r->chan);
		break; }
	case IWN_CMD_TXPOWER_DBM: powered = true; break;
	case IWN_CMD_LINK_QUALITY: if (p[0] > 15 || !nodes[p[0] & 15].on) { FAULT("rates for station %u, which it doesn't know", p[0]); break; }
		rated[p[0]] = true; memcpy(&lists[p[0]], p, sizeof lists[0]);
		for (u32 i = 0; i < 16; i++) if (!(entry_flags(p[0], i) & (3 << 6)) || (rxon_five && entry_flags(p[0], i) & IWN_RFLAG_CCK)) FAULT("attempt %u of station %u: flags %02x on channel %u", i, p[0], entry_flags(p[0], i), rxon_chan);
		break;
	case IWN_CMD_ADD_NODE: {
		const struct iwn_node_info *a = (const void *)p; const u8 id = a->id & 15;
		if (n != sizeof *a || a->id > 15 || (!(a->control & 1) && nodes[id].on) || ((a->control & 1) && !nodes[id].on)) FAULT("station %u: %s", a->id, a->control & 1 ? "changed but not there" : "there twice");
		if (!(a->control & 1)) { memset(&nodes[id], 0, sizeof nodes[id]); nodes[id].on = true; nodes[id].off = 0xffff; memcpy(nodes[id].mac, a->macaddr, 6); }
		if (a->flags & IWN_FLAG_SET_KEY) { nodes[id].has_key = !(a->kflags & IWN_KFLAG_INVALID); memcpy(nodes[id].key, a->key, 16); if (nodes[id].has_key && (a->kflags & 7) != IWN_KFLAG_CCMP) FAULT("a key of kind %x", a->kflags); }
		if (a->flags & IWN_FLAG_SET_DISABLE_TID) nodes[id].off = a->disable_tid;
		answer = 1;
		break; }
	case IWN_CMD_SCAN: if (running == 2) scan_begin(p, n); answer = 1; break;
	case IWN_CMD_SCAN_ABORT: scan.abort = true; scan.until = 0; answer = 1; break;
	case IWN_CMD_GET_STATISTICS: statistics(IWN_RX_STATISTICS, CMDQ, idx); answered = true; break;
	}
	if (!answered) note(c[0], CMDQ, idx, &answer, 4);
}

/* ---- receiving ---- */
static void card_rx_as(const u8 *f, u32 len, u32 rate, u32 word, u32 state, bool high)	/* f without its checksum, two bytes behind a header of 26; WORD: the key it was encrypted with */
{
	struct iwn_rx_stat s = { .cfg_phy_len = 20, .phy_len = 32 }; u8 m[2400]; const u32 hl = (f[0] & 0x8c) == 0x88 ? 26 : 24, pad = hl & 3; u32 end = state ? 2 : 3;
	(void)high;
	if (running != 2 || !rxon_chan) return;
	if (room() < 3) { no_room++; return; }		/* the report alone can close two buffers: the one that is full and its own */
	s.flags = rxon_five ? 0 : 1; s.chan = scan.on && !scan.home ? (u16)scan.active : rxon_chan; s.phybuf[8] = 60; s.phybuf[10] = 60;
	s.rate = rate & 0x80 ? rate & 7 : 0xd; s.rflags = rate & 0x80 ? 1 | 1 << 6 : 1 << 6;
	if (f[1] & 0x40 && (f[0] & 0x0c) == 8) end |= IWN_RX_CIPHER_CCMP | (!(f[4] & 1) && nodes[0].on && nodes[0].has_key && !memcmp(f + 10, nodes[0].mac, 6) ? get_unaligned_le32(nodes[0].key) == word ? IWN_RX_DECRYPT_OK | IWN_RX_MPDU_MIC_OK : IWN_RX_MPDU_DEC : 0);
	struct iwn_rx_mpdu h = { .len = (u16)(len - pad) };
	memcpy(m, &h, 4); memcpy(m + 4, f, hl); memcpy(m + 4 + hl, f + hl + pad, len - hl - pad); memcpy(m + 4 + len - pad, &end, 4);
	received++;
	rx_post(IWN_RX_PHY, 0x80, 0, &s, sizeof s, NULL, 0);
	if (lose_status && rnd(lose_status) == 0) { lost_reports++; return; }
	rx_post(IWN_MPDU_RX_DONE, 0x80, 0, m, 4 + len - pad + 4, NULL, 0);
}
static void card_rx(const u8 *f, u32 len, u32 rate) { card_rx_as(f, len, rate, 0, 0, false); }
static void seal(const u8 key[16], u8 *f, u32 len)				/* encrypts a frame for many: header 24, cipher header 8, LEN bytes, room for 8 more */
{
	u8 x[16] = { 0x59 }, a[16] = { 1 }, s[16], b[32] = { 0, 22, f[0], f[1] | 0x40 }; u32 c[512]; u8 *iv = f + 24, *p = f + 32;
	anx_AES_Setkey(c, key, 16);
	memcpy(b + 4, f + 4, 18); memcpy(a + 2, f + 10, 6);
	a[8] = iv[7]; a[9] = iv[6]; a[10] = iv[5]; a[11] = iv[4]; a[12] = iv[1]; a[13] = iv[0]; memcpy(x + 1, a + 1, 13); x[14] = (u8)(len >> 8); x[15] = (u8)len;
	anx_AES_Encrypt(c, x, x);
	for (int i = 0; i < 32; i++) { x[i & 15] ^= b[i]; if ((i & 15) == 15) anx_AES_Encrypt(c, x, x); }
	for (u32 i = 0; i < len; i++) { x[i & 15] ^= p[i]; if ((i & 15) == 15 || i + 1 == len) anx_AES_Encrypt(c, x, x); }
	for (u32 i = 0; i < len; i++) { if (!(i & 15)) { a[15] = (u8)(i / 16 + 1); anx_AES_Encrypt(c, a, s); } p[i] ^= s[i & 15]; }
	a[15] = 0; anx_AES_Encrypt(c, a, s);
	for (int i = 0; i < 8; i++) p[len + (u32)i] = x[i] ^ s[i];
}

/* ---- the firmware file and its loader ---- */
static void file_make(const char *path)					/* 40000 and 5000 bytes to calibrate, 70000 and 9000 to run */
{
	static u8 f[130000]; static const u32 n[] = { 0, 70000, 9000, 40000, 5000 }; u32 at = 88;
	put_unaligned_le32(0x0a4c5749, f + 4); memcpy(f + 8, "made up for a test", 18); put_unaligned_le32(6u << 24 | 1, f + 72);
	for (u32 t = 1; t < 5; t++) { f[at] = (u8)t; f[at + 1] = f[at + 2] = f[at + 3] = 0; put_unaligned_le32(n[t], f + at + 4); for (u32 i = 0; i < n[t]; i++) f[at + 8 + i] = (u8)(i * 13 + (i >> 8) + t); at += 8 + n[t]; }
	void *o = fopen(path, "w"); if (!o || fwrite(f, 1, at, o) != at) { printf("FAIL can't write %s\n", path); exit(1); }
	fclose(o);
}
static void file_read(const char *path)						/* a reader of its own, not the driver's */
{
	static u8 f[1 << 20]; void *i = fopen(path, "r"); u32 n = i ? (u32)fread(f, 1, sizeof f, i) : 0;
	if (i) fclose(i);
	memset(&file, 0, sizeof file); file.f = f;
	for (u32 at = 88; at + 8 <= n; at += 8 + ((get_unaligned_le32(f + at + 4) + 3) & ~3u)) { u32 t = get_unaligned_le16(f + at); if (t && t < 5 && at + 8 + get_unaligned_le32(f + at + 4) <= n) { file.p[t] = f + at + 8; file.n[t] = get_unaligned_le32(f + at + 4); } }
	if (!file.n[1] || !file.n[2] || !file.n[3] || !file.n[4]) { printf("FAIL no firmware in %s\n", path); exit(1); }
}
static void load_piece(void)							/* channel 9 was told to go */
{
	const u32 to = R(0x19a4 + 36), len = R(0x1904 + 72) & 0xfffffff; const u8 *b = host_dma(R(0x1900 + 72) | (u64)(R(0x1904 + 72) >> 28) << 32, len);
	const bool d = to >= 0x800000; const u32 at = d ? to - 0x800000 : to;
	if (!b || !host_master || len > 32768 || at + len > (d ? sizeof data : sizeof text)) { FAULT("loads %u bytes to %x from nowhere", len, to); return; }
	memcpy((d ? data : text) + at, b, len); *(d ? &data_n : &text_n) = at + len;
	R(0x10) |= 1u << 9; raise(1u << 27);
}
static void go(void)								/* the processor is let go */
{
	for (u32 i = 1; i < 4 && !odd; i += 2) if (text_n == file.n[i] && data_n == file.n[i + 1] && !memcmp(text, file.p[i], text_n) && !memcmp(data, file.p[i + 1], data_n)) { running = 0; ready_in = 30; asked_for = (asked_for & ~1u) | (i == 1); }
	if (!ready_in && !(text_n | data_n)) return;					/* a reset taken back, nothing in it yet */
	if (!ready_in) { if (odd) { ready_in = 30; asked_for ^= 1; } else FAULT("starts with %u and %u bytes that are no firmware", text_n, data_n); }
	if (!R(0x1bc4) || !R(0x1bc0) || !R(0x197c) || !R(0x19d0 + 4 * CMDQ)) FAULT("starts without its rings");
}
static void card_ready(void)
{
	if (!ready_in || --ready_in) return;
	struct iwn_ucode_info u = { .major = 6, .subtype = asked_for & 1 ? 0 : 9, .errptr = 0x800200, .logptr = 0x800300, .valid = 1 };
	running = asked_for & 1 ? 2 : 1; S_(0) = 0x800000 + SCHED_AT; note(IWN_UC_READY, 0x80, 0, &u, running == 2 ? offsetof(struct iwn_ucode_info, volt) : sizeof u); raise(1);
	if (running == 2) sram[0x200 / 4] = 1;
}

/* ---- its read-only memory ---- */
enum { ROM_GOOD, ROM_BLANK, ROM_ZERO, ROM_NO_ANTENNA, ROM_NO_CHANNEL, ROM_FOR_MANY, ROM_DAMAGED, ROM_SILENT, ROM_NONE, ROM_KINDS };
static u16 rom[0x800]; static int rom_kind; static u32 rom_reads;
#define ROM_REG 0x100
#define ROM_CAL 0x300
static void rom_burn(unsigned c, bool five, u32 ant)
{
	static const struct { u16 at; u8 n; u8 first; } five_bands[] = { { 0x21, 12, 34 }, { 0x2e, 11, 100 }, { 0x3a, 6, 145 } };
	memset(rom, rom_kind == ROM_BLANK ? 0xff : 0, sizeof rom); rom_reads = 0;
	if (rom_kind == ROM_BLANK || rom_kind == ROM_ZERO) return;
	for (u32 i = 0; i < 3; i++) rom[0x15 + i] = get_unaligned_le16(me + 2 * i);
	if (rom_kind == ROM_FOR_MANY) rom[0x15] |= 1;
	rom[0x45] = 0x40; rom[0x48] = rom_kind == ROM_NO_ANTENNA ? 1 : (u16)(1 | ant << 8 | ant << 12); rom[0x66] = ROM_REG; rom[0x67] = ROM_CAL;
	rom[ROM_REG + 1] = 'E' | 'T' << 8; rom[ROM_REG + 2] = 'S' | 'I' << 8;
	if (rom_kind != ROM_NO_CHANNEL) {
		for (u32 i = 0; i < 13; i++) rom[ROM_REG + 4 + i] = (u16)(15 << 8 | 1 | (i < 11 ? 8 : 0));
		for (u32 b = 0; b < 3 && five; b++) for (u32 i = 0; i < five_bands[b].n; i++) rom[ROM_REG + five_bands[b].at + i] = (u16)(14 << 8 | 1 | (b != 1 && i < 7 ? 8 : 0x10));
	}
	rom[ROM_CAL] = 6; rom[ROM_CAL + 1] = 1000; rom[ROM_CAL + 0x128] = 0x55; rom[ROM_CAL + 0x129] = 0x44; rom[ROM_CAL + 0x12a] = 700; rom[ROM_CAL + 0x12b] = 900;
	(void)c;
}

/* ---- registers ---- */
static u32 *prph(u32 a)
{
	static u32 none;
	if (a >> 24 != 3) FAULT("word %x of the inner bus", a);
	a &= 0xffffff;
	if (a >= 0x3000 && a < 0x4000 && !(a & 3)) return &apmg[(a - 0x3000) / 4];
	if (a >= 0xa02c00 && a < 0xa03000 && !(a & 3)) return &sched[(a - 0xa02c00) / 4];
	FAULT("%x on the inner bus is nothing we know", a);
	return &none;
}
static u32 *mem(u32 r)								/* and on to the next word */
{
	static u32 none; const u32 a = R(r) - 0x800000;
	R(r) += 4;
	if (a < sizeof sram && !(a & 3)) return &sram[a / 4];
	FAULT("%x is no word of the card's memory", a);
	return &none;
}
#define ODD_WORD 0x5a5a5a5au
static u32 odd_each, odd_turn, odd_kept;		/* every so manieth read is that word; it was written into a control register */
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 off = (u32)((const char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return ~0u; }
	if (dies_at && ++nread >= dies_at) dead = true;
	if (dead) return ~0u;
	if (odd_each && ++odd_turn % odd_each == 0) return ODD_WORD;
	if (odd && rnd(odd) == 0) return rnd(4) ? (u32)rnd(0x8000) << 17 ^ (u32)rnd(0x8000) << 8 ^ rnd(0x8000) : rnd(2) ? 0 : ~0u;
	switch (off) {
	case 0x000: return R(0) & ~(1u << 25);
	case 0x008: return isr;
	case 0x020: return R(0x20) | (R(0x20) & 1 << 9 ? 1 << 8 : 0);
	case 0x024: return (R(0x24) & ~(1u | 1u << 4 | 1u << 27)) | (R(0x24) & 4 ? 1 : 0) | (rfkill ? 0 : 1u << 27);
	case 0x028: return srev;
	case 0x02c: {
		const u32 a = R(0x2c) >> 2;
		if (!(R(0x24) & 4)) FAULT("reads the read-only memory asleep");
		if (rom_kind == ROM_SILENT || a >= ARRAY_SIZE(rom)) return 0;
		if (++rom_reads % 40 == 0) R(0x34) |= 1 << 20;
		if (rom_kind == ROM_DAMAGED && a >= ROM_REG) R(0x34) |= 1 << 21;
		return (u32)rom[a] << 16 | 1; }
	case 0x030: return rom_kind == ROM_NONE ? R(0x30) & ~7u : R(0x30) | 1;
	case 0x034: return R(0x34) | 1 << 16;
	case 0x41c: return locked_in("reads its memory") ? *mem(0x40c) : 0;
	case 0x450: return locked_in("reads the inner bus") ? *prph(R(0x448)) : 0;
	case 0x1c44: return R(0x1c00) ? 0 : 1 << 24;
	case 0x1eb0: { u32 v = 0; for (u32 c = 0; c < 8; c++) v |= R(0x1d00 + 32 * c) >> 31 ? 0 : 1u << (c + 16); return v; }
	}
	return regs[off / 4];
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 off = (u32)((char *)p - host_bar);
	if (size == 1 && off == 5) return;						/* the periodic interrupt, a byte of its own */
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return; }
	if (dead) return;
	if (odd_each && off != 0x008 && off != 0x010 && (off < 0x400 || off == 0x44c) && __builtin_popcount(v & ODD_WORD) > 13 && __builtin_popcount(v & ~ODD_WORD) < 5) { odd_kept++; printf("  an odd answer written to %x\n", off == 0x44c ? R(0x444) : off); }
	switch (off) {
	case 0x008: isr &= ~v; return;
	case 0x010: R(0x10) &= ~v; return;
	case 0x020: { const u32 was = R(0x20); R(0x20) = v & ~(1u << 8); if (v & (1 | 1 << 7)) { off_with_you(); if (v & 1 << 7) memset(apmg, 0, sizeof apmg); } else if (!v && was != 1u << 9) go(); return; }
	case 0x034: v = (R(0x34) & ~(v & 3u << 20)) | (v & ~(3u << 20)); break;		/* writing its bit clears a fault */
	case 0x0a0: ict_at = 0; if (v >> 31 && !host_dma((u64)(v & 0x7ffffff) << 12, 4096)) FAULT("the table of causes is no memory"); break;
	case 0x418: if (locked_in("writes its memory")) *mem(0x410) = v; return;
	case 0x44c: if (locked_in("writes the inner bus")) {
			u32 *w = prph(R(0x444)); const u32 a = R(0x444) & 0xffffff; *w = v;
			if (a >= 0xa02c68 && a < 0xa02cb8) { const int q = (int)(a - 0xa02c68) / 4; *w = (u8)v; memset(&aggr_of[q], 0, sizeof aggr_of[q]); wptr[q] = (u8)v; }
		} return;
	case 0x460: { const u32 q = v >> 8; if (q >= 20) { FAULT("bell of queue %u", q); return; } if (q == CMDQ) for (u8 i = wptr[q]; i != (u8)v; i++) cmd_at[i] = now_turns(); wptr[q] = (u8)v; return; }
	case 0x1bc8: if (v >= rx_ring() || v & 7) FAULT("receive buffers up to %u", v); break;
	case 0x1c00: if (!(v >> 31)) rx_at = rx_off = 0; break;
	case 0x1d00 + 32 * 9: R(off) = v; if (v >> 31) load_piece(); return;
	}
	regs[off / 4] = v;
}
static void card_state(void)
{
	printf("  card: running %u, stuck %d, scan %d (%d), notes %u, room %u, wait %u, mask %x\n", running, stuck, scan.on, (int)scan.home, nnotes, room(), tx_wait, S_(0x10));
	for (int q = 0; q < 20; q++) if (rd(q) != wptr[q]) printf("  card: queue %d %s from %u to %u, done %d, tries %u\n", q, q_on(q) ? "on" : "off", rd(q), wptr[q], aggr_of[q].done[rd(q)], aggr_of[q].tries[rd(q)]);
}
static void card_turn(void)
{
	card_ready();
	if (running && faulty_chip && running == 2 && rxon_chan && rnd(50) == 0) { faulty_chip -= faulty_chip != ~0u; running = 0; raise(1u << (rnd(2) ? 25 : 29)); }
	if (hot && running == 2) { hot = false; raise(1 << 6); }
	rx_close();
	card_command(); card_scan(); card_tx(); card_notes();
}
