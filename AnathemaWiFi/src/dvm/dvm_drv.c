/*
 * dvm_drv.c: the driver for Intel's 2011/2012 Wi-Fi cards (Centrino Wireless-N 105, 2230, Advanced-N 6235): sending, receiving, block ack
 * on the sender's side, joining, scanning and the regular care of the card. Below it the hardware layer from OpenBSD's iwn(4) (dvm_hw.c),
 * above it the station all our Wi-Fi drivers share (../rtw89/rtw89_sta.c), which speaks to it through mac80211's interface. The order of
 * the commands and their contents are iwn(4)'s.
 *
 * Everything here runs under the station's one lock, but a wait for the card gives it up. What the card reports is therefore only noted
 * while it is read (dvm_got_*) and told to the station afterwards, and what configures the card stands between enter() and leave(): nobody
 * else speaks to it meanwhile. Frames are copied into buffers that stay mapped for good.
 *
 * Left out of the first version: power save.
 *
 * Copyright (c) 2007-2010 Damien Bergamini <damien.bergamini@free.fr>
 * Copyright (c) 2026 the Anathema project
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
#include "../rtw89/rtw89_80211.h"
#include "dvm_hw.h"
#include "../ath9k/ath9k_rate.h"
bool dvm_ccmp_open(const u8 key[16], u8 *frame, u32 len);	/* dvm_ccmp.c */

#define LOG(f, a...) rtw_os_log("dvm: " f, ##a)

enum {
	TIDS = 17, NO_TID = 16, QUEUES = 4, DEPTH = 64, AGG_DEPTH = 128, KEPT = 32, RX_MOST = 1024, BAR_TRIES = 5,
	TICK_MS = 100, POLL_MS = 5, STUCK_MS = 4000, SILENT_MS = 2000, FAULT_MS = 10000, FAULTS = 5, STATS_MS = 60000, HOT_MS = 30000,
	SCAN_OVER_MS = 5000, ABORT_MS = 1000, DRAIN_MS = 500,
};
enum { FROM_STATION, OWN_NULL, OWN_BAR };
enum { Q_BE, Q_BK, Q_VI, Q_VO };

struct slot { bool used, noack, rated; u8 kind, tid; u16 sn; };		/* what a place in a ring holds, beside dvm_hw.c's own notes */
struct table { struct { u8 plcp, rflags, series, nth; } e[16]; struct a9k_choice c; u8 mimo; };	/* the attempts the card makes, one after the other */
struct tid {
	struct ieee80211_txq *txq;
	struct sk_buff_head wait;		/* taken from the station, not in a ring yet; in order */
	u16 next_sn, depth, out;		/* OUT: this tid's frames in a normal queue */
	bool more, hold, starting, on, broken, closing, bar;	/* starting: agreed upon, but older frames are still out. broken: no more until the station has closed it */
	u8 q, bar_tries, agg_n, agg_entry;	/* agg_n: frames of the last aggregate whose block ack hasn't come */
	u64 late_ns;
};

struct dvm {
	struct ieee80211_hw *hw;
	struct pci_dev *pdev;
	struct iwn_softc sc;
	struct ieee80211_supported_band band[2];
	struct ieee80211_channel chan[2][40];
	struct slot slots[IWN5000_NTXQUEUES][IWN_TX_RING_COUNT];
	u64 moved_ns[IWN5000_NTXQUEUES];	/* when a frame was last put into the empty ring or came out of it */
	struct tid t[TIDS];
	struct sk_buff_head urgent;		/* management and the like, to be sent before all others */
	struct sk_buff_head got, done;		/* for the station: received; sent, or not */
	struct napi_struct napi;
	struct delayed_work tick, scan_work;
	struct a9k_rates rates;
	struct table table, before;
	struct ieee80211_vif *vif;
	struct ieee80211_sta *sta;
	struct { u16 freq; bool ht; int ht40; } home;
	struct { int aifs, cw_min, cw_max, txop; } edca[QUEUES];
	u8 bssid[6], key[16], key_id;
	u8 many[4][16], many_on;		/* the keys of frames for many, and a bit for each there is */
	bool key_on, short_slot;
	struct { u64 tsf, ns; u8 htprot; bool erp, any; u16 interval; } beacon;
	u16 aid, own_sn, aggr_off;
	int waiters;
	bool busy, up, muted, mastered, irq, assoc, napi_on, ticking, dead, again, pumping, traffic, slot_dirty, cooling, radio_off;
	u32 interrupts, interrupts_then;
	int rx_then, cmd_read;
	u8 blind, turn, nulls;			/* blind: looks in a row that found work without an interrupt */
	u64 heard_ns, wait_ns, stats_ns, cmd_ns, slow_ns;
	struct {
		struct ieee80211_scan_request *req;
		int at;
		bool abort, running, ended;
		u64 until_ns;
		uint8_t cmd[IWN_SCAN_MAXSZ];
	} scan;
	struct { u32 lost, rubbish, bad, full; } count;
};
static struct dvm *A;				/* one card per kext, as the station has it */
/* these outlive the card's driver: after a fault everything is set up anew */
static struct { u8 n; u64 ns, hot_ns; } faults;

/* ---- small things ---- */
static u64 ms_since(u64 ns) { return (rtw_os_now_ns() - ns) / 1000000; }
static u8 queue_of(u16 mac80211_ac) { static const u8 m[4] = { Q_VO, Q_VI, Q_BE, Q_BK }; return m[mac80211_ac & 3]; }
static bool five(u16 freq) { return freq > 5000; }
static u8 number(u16 freq) { return (u8)(freq > 5000 ? (freq - 5000) / 5 : freq == 2484 ? 14 : (freq - 2407) / 5); }
static bool there(void) { return !A->sc.gone && !A->dead; }
static void pump(void);
static void tell(void);

/* the card takes one configuration at a time. false: it isn't running */
static bool enter(void)
{
	A->waiters++;
	while (A->busy)
		rtw_os_sleep_us(1000);
	A->waiters--;
	if (!A->up || A->sc.stopping || !there())
		return false;
	A->busy = true;
	return true;
}
static void leave(void)
{
	A->busy = false;
	if (!A->up || A->sc.stopping)
		return;
	if (A->napi_on)
		napi_schedule(&A->napi);		/* what came meanwhile; it also lets the interrupts in again */
	pump();
}
/* a command that failed leaves the card in nobody knows what state */
static int must(int error, const char *what)
{
	if (error && error != ECANCELED && !A->sc.fatal && !A->sc.gone) {
		LOG("%s failed: %d\n", what, error);
		A->sc.fatal = true;
	}
	return error ? -EIO : 0;
}

/* ---- rates: what the rate control chose, as the list of attempts the card works through by itself ---- */
static void rate_code(const struct a9k_rate *r, u8 *plcp, u8 *rflags)
{
	u8 one = IWN_RFLAG_ANT(IWN_LSB(A->sc.txchainmask));
	if (r->ht) {
		*plcp = r->code & 0x7f;
		*rflags = (u8)(IWN_RFLAG_MCS | (r->ht40 ? IWN_RFLAG_HT40 : 0) | (r->sgi ? IWN_RFLAG_SGI : 0) | (*plcp > 7 ? IWN_RFLAG_ANT(A->sc.txchainmask) : one));
		return;
	}
	for (int i = 0; i <= IWN_RIDX_MAX; i++) {
		const struct iwn_rate *w = dvm_rate(i);
		if (w->plcp != 0xff && w->rate * 5u == r->kbps100) {
			*plcp = w->plcp;
			*rflags = (u8)(w->flags | one);
			return;
		}
	}
	*plcp = dvm_rate(IWN_RIDX_OFDM6)->plcp;
	*rflags = one;
}
static struct a9k_rate basic_rate(void)
{
	static const struct a9k_rate one = { 0x1b, .cck = true, .kbps100 = 10 }, six = { 0x0b, .kbps100 = 60 };
	return A->sta ? A->rates.basic : five(A->home.freq) ? six : one;
}
static void table_make(struct table *t, const struct a9k_choice *c)
{
	struct a9k_rate basic = basic_rate();
	int n = 0;
	memset(t, 0, sizeof *t);
	t->c = *c;
	for (int k = 0; k < 4; k++)
		for (int i = 0; i < c->tries[k] && n < 16; i++, n++) {
			rate_code(c->rate[k] == A9K_BASIC ? &basic : a9k_rate_at(&A->rates, c->rate[k]), &t->e[n].plcp, &t->e[n].rflags);
			t->e[n].series = (u8)k;
			t->e[n].nth = (u8)i;
		}
	for (; n < 16; n++) {
		rate_code(&basic, &t->e[n].plcp, &t->e[n].rflags);
		t->e[n].series = 0xff;
	}
	/* the firmware wants to know from where on there is one stream only; 16 makes it stop */
	for (n = 0; n < 16; n++)
		if ((t->e[n].rflags & IWN_RFLAG_MCS) && t->e[n].plcp > 7)
			t->mimo = (u8)min(n + 1, 15);
}
static int table_send(bool force, int async)
{
	struct iwn_cmd_link_quality lq;
	struct a9k_choice c;
	struct table t;
	int error;
	a9k_rates_pick(&A->rates, true, &c);
	table_make(&t, &c);
	if (!force && !memcmp(t.e, A->table.e, sizeof t.e))
		return 0;
	memset(&lq, 0, sizeof lq);
	lq.id = IWN_ID_BSS;
	lq.mimo = t.mimo;
	lq.antmsk_1stream = IWN_LSB(A->sc.txchainmask);
	lq.antmsk_2stream = A->sc.ntxchains > 1 ? A->sc.txchainmask : IWN_ANT_AB;
	lq.ampdu_max = IWN_AMPDU_MAX;
	lq.ampdu_threshold = 3;
	lq.ampdu_limit = htole16(4000);
	for (int i = 0; i < 16; i++) {
		lq.retry[i].plcp = t.e[i].plcp;
		lq.retry[i].rflags = t.e[i].rflags;
	}
	if ((error = iwn_cmd(&A->sc, IWN_CMD_LINK_QUALITY, &lq, sizeof lq, async)))
		return error;
	A->before = A->table;
	A->table = t;
	return 0;
}
/* FAILED attempts were made before the last one, at this rate */
static void rate_report(unsigned failed, u8 plcp, u8 rflags, bool arrived, unsigned frames, unsigned acked)
{
	unsigned at = min(failed, 15u);
	const struct table *t = &A->table;
	int k;
	if (t->e[at].plcp != plcp || t->e[at].rflags != rflags)
		t = &A->before;
	if (!A->sta || t->e[at].plcp != plcp || t->e[at].rflags != rflags)
		return;						/* from a list long gone */
	if ((k = t->e[at].series) != 0xff)
		return a9k_rates_report(&A->rates, &t->c, k, t->e[at].nth + !arrived, arrived, frames, acked);
	for (k = 3; k > 0 && !t->c.tries[k]; k--)		/* none of those chosen was good enough */
		;
	a9k_rates_report(&A->rates, &t->c, k, t->c.tries[k], false, frames, 0);
}

/* ---- a frame into a ring ---- */
static bool room(int qid, bool urgent)
{
	const struct tid *t = qid >= A->sc.first_agg_txq ? &A->t[qid - A->sc.first_agg_txq] : NULL;
	int most = t ? t->depth : DEPTH;
	return A->sc.txq[qid].queued < (urgent && !t ? 2 * DEPTH : most) && A->sc.txbufs > (urgent ? 0 : KEPT);
}

/* D, LEN: the frame as the station has it. The caller has looked for room() */
static bool place(int qid, const u8 *d, unsigned len, struct ieee80211_key_conf *key, struct sk_buff *skb, u8 kind)
{
	struct iwn_softc *sc = &A->sc;
	struct iwn_tx_ring *ring = &sc->txq[qid];
	int idx = ring->cur;
	struct iwn_tx_data *data = &ring->data[idx];
	struct iwn_tx_desc *desc = &ring->desc[idx];
	struct iwn_tx_cmd *cmd = dvm_tx_cmd(ring, idx);
	struct iwn_cmd_data *tx = (void *)cmd->data;
	struct slot *s = &A->slots[qid][idx];
	struct ieee80211_hdr *h = (void *)(uintptr_t)d;
	bool group = is_multicast_ether_addr(h->addr1), is_data = ieee80211_is_data(h->frame_control), qos = ieee80211_is_data_qos(h->frame_control);
	unsigned hl = kind == OWN_BAR ? 16 : ieee80211_hdrlen(h->frame_control), iv = key ? IEEE80211_CCMP_HDR_LEN : 0, pad = -hl & 3, first, rest;
	u32 flags = 0;
	u8 plcp, rflags, *p, tid = IWN_NONQOS_TID;
	u16 total;
	bool rated;
	if (len < hl || len - hl + iv > DVM_BUF_LEN || !sc->txbufs || s->used)
		return false;
	total = (u16)(len + iv);
	if (qos)
		tid = ieee80211_get_tid(h) & 15;
	if (kind == OWN_BAR)
		tid = d[17] >> 4;
	rated = is_data && !group;
	*s = (struct slot){ .used = true, .kind = kind, .tid = qos || kind == OWN_BAR ? tid : NO_TID, .sn = IEEE80211_SEQ_TO_SN(le16_to_cpu(h->seq_ctrl)),
		.noack = group || (qos && ((const u8 *)h)[hl - 2] & 0x60), .rated = rated };

	data->buf = sc->txbuf_free[--sc->txbufs];
	data->m = skb;
	p = (u8 *)sc->txbuf_dma[data->buf / 16].vaddr + data->buf % 16 * DVM_BUF_LEN;
	rest = len - hl + iv;
	if (key) {
		u64 pn = (u64)atomic64_inc_return(&key->tx_pn);
		p[0] = (u8)pn; p[1] = (u8)(pn >> 8); p[2] = 0; p[3] = (u8)(0x20 | key->keyidx << 6);
		p[4] = (u8)(pn >> 16); p[5] = (u8)(pn >> 24); p[6] = (u8)(pn >> 32); p[7] = (u8)(pn >> 40);
	}
	memcpy(p + iv, d + hl, len - hl);

	cmd->code = IWN_CMD_TX_DATA;
	cmd->flags = 0;
	cmd->qid = (uint8_t)qid;
	cmd->idx = (uint8_t)idx;
	memset(tx, 0, sizeof *tx + hl + pad);
	memcpy(tx + 1, d, hl);
	if (!s->noack)
		flags |= IWN_TX_NEED_ACK;
	if (kind == OWN_BAR)
		flags |= IWN_TX_IMM_BA;
	if (pad)
		flags |= IWN_TX_NEED_PADDING;
	if (rated) {
		flags |= IWN_TX_LINKQ;				/* the attempts of the list, from the first one on */
		plcp = A->table.e[0].plcp;
		rflags = A->table.e[0].rflags;
		if (A->beacon.erp && !(rflags & IWN_RFLAG_CCK))
			flags |= IWN_TX_NEED_PROTECTION;
	} else {
		struct a9k_rate basic = basic_rate();
		rate_code(&basic, &plcp, &rflags);
	}
	tx->id = rated || kind == OWN_BAR ? IWN_ID_BSS : sc->broadcast_id;
	if (key) {
		tx->security = IWN_CIPHER_CCMP;
		memcpy(tx->key, key->key, 16);
		if (qid >= sc->first_agg_txq)
			flags |= IWN_TX_AMPDU_CCMP;
	}
	if (ieee80211_is_mgmt(h->frame_control))
		tx->timeout = htole16(ieee80211_is_assoc_req(h->frame_control) || (h->frame_control & cpu_to_le16(0xfc)) == cpu_to_le16(0x20) ? 3 : 2);
	tx->len = htole16(total);
	tx->tid = tid;
	tx->rts_ntries = 60;
	tx->data_ntries = 15;
	tx->lifetime = htole32(IWN_LIFETIME_INFINITE);
	tx->plcp = plcp;
	tx->rflags = rflags;
	tx->loaddr = htole32(IWN_LOADDR(data->cmd_paddr + 4 + offsetof(struct iwn_cmd_data, scratch)));
	tx->hiaddr = (uint8_t)IWN_HIADDR(data->cmd_paddr + 4 + offsetof(struct iwn_cmd_data, scratch));
	tx->flags = htole32(flags);

	first = 4 + sizeof *tx + hl + pad;
	desc->nsegs = rest ? 2 : 1;
	desc->segs[0].addr = htole32(IWN_LOADDR(data->cmd_paddr));
	desc->segs[0].len = htole16((uint16_t)(IWN_HIADDR(data->cmd_paddr) | first << 4));
	if (rest) {
		u64 at = sc->txbuf_dma[data->buf / 16].paddr + (u64)(data->buf % 16 * DVM_BUF_LEN);
		desc->segs[1].addr = htole32(IWN_LOADDR(at));
		desc->segs[1].len = htole16((uint16_t)(IWN_HIADDR(at) | rest << 4));
	}
	if (qid < QUEUES && s->tid < NO_TID && kind == FROM_STATION)
		A->t[s->tid].out++;
	if (!ring->queued)
		A->moved_ns[qid] = rtw_os_now_ns();
	iwn5000_update_sched(sc, qid, idx, tx->id, (uint16_t)(total + (key ? 8 : 0)));
	ring->cur = (ring->cur + 1) % IWN_TX_RING_COUNT;
	ring->queued++;
	wmb();
	IWN_WRITE(sc, IWN_HBUS_TARG_WRPTR, qid << 8 | ring->cur);
	return true;
}

/* one of the station's frames is through with, for better or worse; the station hears of it in tell() */
static void through(struct sk_buff *s, bool acked, bool noack)
{
	struct ieee80211_tx_info *i = IEEE80211_SKB_CB(s);
	ieee80211_tx_info_clear_status(i);
	i->flags |= noack ? IEEE80211_TX_STAT_NOACK_TRANSMITTED : acked ? IEEE80211_TX_STAT_ACK : 0;
	skb_queue_tail(&A->done, s);
}
/* the oldest frame of a ring is out of it */
static void release(int qid, bool acked)
{
	struct iwn_tx_ring *ring = &A->sc.txq[qid];
	int idx = ring->read;
	struct slot s = A->slots[qid][idx];
	struct sk_buff *m = ring->data[idx].m;
	A->slots[qid][idx].used = false;
	ring->data[idx].m = NULL;
	iwn5000_reset_sched(&A->sc, qid, idx);
	dvm_tx_free(&A->sc, ring, idx);
	ring->read = (idx + 1) % IWN_TX_RING_COUNT;
	ring->queued--;
	A->moved_ns[qid] = rtw_os_now_ns();
	if (m)
		through(m, acked, s.noack);
	if (qid < QUEUES && s.kind == FROM_STATION && s.tid < NO_TID && A->t[s.tid].out)
		A->t[s.tid].out--;
	if (s.kind == OWN_NULL && acked) {
		A->heard_ns = rtw_os_now_ns();
		A->nulls = 0;
	}
	if (s.kind == OWN_BAR) {
		struct tid *t = &A->t[s.tid & 15];
		if (acked)
			t->bar_tries = 0;
		else if (t->on && ++t->bar_tries < BAR_TRIES)
			t->bar = true;
		else if (t->on)
			t->broken = true;
	}
}
static void tell(void)
{
	struct sk_buff *s;
	while ((s = skb_dequeue(&A->done)))
		ieee80211_tx_status_ni(A->hw, s);
}
void dvm_drop_frame(struct iwn_softc *sc, struct sk_buff *m)
{
	(void)sc;
	through(m, false, false);
}

/* ---- what the card reports: noted here, told later ---- */
static bool in_ring(int qid, int idx) { const struct iwn_tx_ring *r = &A->sc.txq[qid]; return ((idx - r->read) & 0xff) < r->queued; }

/* everything before SSN has arrived, or was given up */
static void window_to(int qid, u16 ssn, bool last_ok)
{
	struct iwn_tx_ring *ring = &A->sc.txq[qid];
	if (ring->queued && a9k_sn_diff(ssn, A->slots[qid][ring->read].sn) > ring->queued) {
		A->count.rubbish++;
		return;
	}
	while (ring->queued && A->slots[qid][ring->read].sn != ssn)
		release(qid, a9k_sn_diff(ssn, A->slots[qid][ring->read].sn) == 1 ? last_ok : true);
}

void dvm_got_tx_done(struct iwn_softc *sc, const struct iwn_rx_desc *desc, const struct iwn5000_tx_stat *stat, u32 len)
{
	int qid = desc->qid, idx = desc->idx;
	u32 n = stat->nframes, status, ssn;
	const u8 *words = (const u8 *)stat + offsetof(struct iwn5000_tx_stat, stat);
	bool ok, agg = qid >= sc->first_agg_txq;
	if (qid >= sc->ntxqs || (!agg && qid >= QUEUES) || !n || n > IWN_AMPDU_MAX || (n > 1 && !agg) || (u32)(words - (const u8 *)stat) + n * 4 + 4 > len ||
	    !in_ring(qid, idx) || !A->slots[qid][idx].used) {
		A->count.rubbish++;
		return;
	}
	if (agg) {
		struct tid *t = &A->t[qid - sc->first_agg_txq];
		if (!t->on)
			return;
		if (t->agg_n)					/* of the one before no block ack has come */
			rate_report(t->agg_entry & 15, A->table.e[t->agg_entry & 15].plcp, A->table.e[t->agg_entry & 15].rflags, false, t->agg_n, 0);
		t->agg_n = 0;
		if (n > 1) {
			t->agg_n = (u8)n;
			t->agg_entry = (u8)min((unsigned)stat->ackfailcnt, 15u);
			return;
		}
	}
	memcpy(&status, words, 4);
	memcpy(&ssn, words + n * 4, 4);
	status = letoh32(status) & 0xff;
	ok = status == 0x01 || status == 0x02;
	if (A->slots[qid][idx].rated)
		rate_report(stat->ackfailcnt, stat->rate, stat->rflags, ok, 1, ok);
	if (agg) {
		window_to(qid, letoh32(ssn) & 0xfff, ok);
		if (!ok)
			A->t[qid - sc->first_agg_txq].bar = true;	/* the access point waits for this one until it is told not to */
		return;
	}
	while (sc->txq[qid].read != idx) {			/* those before it were sent, their reports got lost */
		A->count.lost++;
		release(qid, false);
	}
	release(qid, ok);
}

void dvm_got_ba(struct iwn_softc *sc, const struct iwn_compressed_ba *ba)
{
	int qid = letoh16(ba->qid);
	struct tid *t;
	unsigned sent, acked;
	u64 map;
	if (ba->tid > 7 || qid != sc->first_agg_txq + ba->tid || qid >= sc->ntxqs || !A->t[ba->tid].on || !ether_addr_equal(ba->macaddr, A->bssid)) {
		A->count.rubbish++;
		return;
	}
	t = &A->t[ba->tid];
	memcpy(&map, &ba->bitmap, 8);
	sent = ba->nframes_sent;
	acked = ba->nframes_acked;
	if (!sent || sent > 64 || acked > sent) {
		sent = t->agg_n;
		acked = min((unsigned)__builtin_popcountll(map), sent);
	}
	if (t->agg_n && sent)
		rate_report(t->agg_entry & 15, A->table.e[t->agg_entry & 15].plcp, A->table.e[t->agg_entry & 15].rflags, true, sent, acked);
	t->agg_n = 0;
	A->heard_ns = rtw_os_now_ns();
	A->nulls = 0;
	window_to(qid, letoh16(ba->ssn) & 0xfff, true);
}

void dvm_got_scan_end(struct iwn_softc *sc)
{
	sc->sc_flags &= ~IWN_FLAG_SCANNING;
	A->scan.ended = true;
}
void dvm_got_beacon_missed(struct iwn_softc *sc, u32 consecutive) { (void)sc; (void)consecutive; }	/* (we count ourselves: tick()) */

/* what the station doesn't tell us of the access point stands in its beacons */
static void beacon(const u8 *d, u32 len)
{
	const u8 *e = d + 36, *end = d + len;
	u8 prot = 0;
	bool erp = false;
	if (len < 36)
		return;
	memcpy(&A->beacon.tsf, d + 24, 8);
	A->beacon.ns = rtw_os_now_ns();
	A->beacon.interval = (u16)(d[32] | d[33] << 8);
	for (; end - e >= 2 && end - e >= 2 + e[1]; e += 2 + e[1]) {
		if (e[0] == 42 && e[1] >= 1)
			erp = e[2] & 2;
		if (e[0] == 61 && e[1] >= 3)
			prot = e[4] & 3;
	}
	if (erp != A->beacon.erp || prot != A->beacon.htprot)
		A->slot_dirty = true;
	A->beacon.erp = erp;
	A->beacon.htprot = prot;
	A->beacon.any = true;
}

void dvm_got_frame(struct iwn_softc *sc, const u8 *d, u32 len, u32 flags)
{
	const struct iwn_rx_stat *stat = &sc->last_rx_stat;
	struct ieee80211_hdr *h = (void *)(uintptr_t)d;
	struct ieee80211_rx_status *st;
	struct sk_buff *s;
	u16 fc;
	if ((flags & IWN_RX_NOERROR) != IWN_RX_NOERROR || stat->cfg_phy_len > 20 || len < 10 || len > IWN_RBUF_SIZE || len < ieee80211_hdrlen(h->frame_control)) {
		A->count.bad++;
		return;
	}
	if (skb_queue_len(&A->got) >= RX_MOST || !(s = dev_alloc_skb(len))) {
		A->count.full++;
		return;
	}
	memcpy(skb_put(s, len), d, len);
	st = IEEE80211_SKB_RXCB(s);
	memset(st, 0, sizeof *st);
	st->band = letoh16(stat->flags) & IWN_STAT_FLAG_24GHZ ? NL80211_BAND_2GHZ : NL80211_BAND_5GHZ;
	st->freq = (u16)ieee80211_channel_to_frequency(stat->chan, st->band);
	st->signal = (s8)max(-110, min(0, iwn5000_get_rssi(stat)));
	st->chains = sc->rxchainmask;
	st->nss = 1;
	if (stat->rflags & IWN_RFLAG_MCS) {
		st->encoding = RX_ENC_HT;
		st->rate_idx = stat->rate & 0x7f;
		st->nss = (u8)((stat->rate >> 3 & 3) + 1);
		st->bw = stat->rflags & IWN_RFLAG_HT40 ? RATE_INFO_BW_40 : RATE_INFO_BW_20;
		st->enc_flags = stat->rflags & IWN_RFLAG_SGI ? RX_ENC_FLAG_SHORT_GI : 0;
	} else {
		static const u8 plcp[12] = { 10, 20, 55, 110, 0xd, 0xf, 0x5, 0x7, 0x9, 0xb, 0x1, 0x3 };
		int i = stat->rflags & IWN_RFLAG_CCK ? 0 : 4, last = i ? 11 : 3;
		while (i < last && plcp[i] != stat->rate)
			i++;
		st->rate_idx = (u8)(st->band == NL80211_BAND_2GHZ ? i : max(i - 4, 0));
	}
	if (len >= 28 && (h->addr1[0] & 1)) {		/* the card has no key for these, whatever it says of them */
		const u32 hl = ieee80211_hdrlen(h->frame_control);
		if (ieee80211_has_protected(h->frame_control) && len >= hl + 16 && A->many_on >> (d[hl + 3] >> 6) & 1 && dvm_ccmp_open(A->many[d[hl + 3] >> 6], s->data, len))
			st->flag |= RX_FLAG_DECRYPTED;
	} else if (ieee80211_has_protected(h->frame_control) && (flags & IWN_RX_CIPHER_MASK) == IWN_RX_CIPHER_CCMP &&
	    (flags & (IWN_RX_MPDU_DEC | IWN_RX_MPDU_MIC_OK)) == (IWN_RX_MPDU_DEC | IWN_RX_MPDU_MIC_OK))
		st->flag |= RX_FLAG_DECRYPTED;
	fc = le16_to_cpu(h->frame_control);
	if (len >= 24 && !is_zero_ether_addr(A->bssid) && ether_addr_equal(h->addr2, A->bssid)) {
		A->heard_ns = rtw_os_now_ns();
		A->nulls = 0;
		if ((fc & 0xfc) == 0x80)
			beacon(d, len);
	}
	skb_queue_tail(&A->got, s);
}

/* ---- sending ---- */
/* a frame that asks for a cipher whose key isn't there must not go out in clear text */
static bool may_go(struct sk_buff *s)
{
	return IEEE80211_SKB_CB(s)->control.hw_key ? A->key_on : !ieee80211_has_protected(((struct ieee80211_hdr *)(void *)s->data)->frame_control);
}
static bool own_frame(struct sk_buff *s)
{
	bool ok = s && A->up && !A->busy && room(Q_VO, true);
	if (ok) {
		((struct ieee80211_hdr *)(void *)s->data)->seq_ctrl = cpu_to_le16((u16)((A->own_sn++ & 0xfff) << 4));
		ok = place(Q_VO, s->data, s->len, NULL, NULL, OWN_NULL);
	}
	if (s)
		kfree_skb(s);
	return ok;
}
static void send_bar(u8 tid)
{
	struct tid *t = &A->t[tid];
	const struct iwn_tx_ring *ring = &A->sc.txq[A->sc.first_agg_txq + tid];
	u16 ctl = (u16)(0x0004 | tid << 12), sn = (u16)((ring->queued ? A->slots[ring->qid][ring->read].sn : t->next_sn) << 4);
	u8 b[24] = { 0x84 };				/* (as long as a header, which place() reads; the frame has 20) */
	memcpy(b + 4, A->bssid, 6);
	memcpy(b + 10, A->vif->addr, 6);
	b[16] = (u8)ctl; b[17] = (u8)(ctl >> 8);
	b[18] = (u8)sn; b[19] = (u8)(sn >> 8);
	if (place(t->q, b, 20, NULL, NULL, OWN_BAR))
		t->bar = false;
}

/* which tids the firmware may send as aggregates */
static int tid_open(u8 tid, bool open)
{
	struct iwn_node_info n;
	A->aggr_off = (u16)(open ? A->aggr_off & ~(1 << tid) : A->aggr_off | 1 << tid);
	memset(&n, 0, sizeof n);
	n.id = IWN_ID_BSS;
	n.control = IWN_NODE_UPDATE;
	n.flags = IWN_FLAG_SET_DISABLE_TID;
	n.disable_tid = htole16(A->aggr_off);
	return iwn5000_add_node(&A->sc, &n, 1);
}
static void session_on(u8 tid)
{
	struct iwn_softc *sc = &A->sc;
	struct tid *t = &A->t[tid];
	struct sk_buff *s = skb_peek(&t->wait);
	if (s)
		t->next_sn = IEEE80211_SEQ_TO_SN(le16_to_cpu(((struct ieee80211_hdr *)(void *)s->data)->seq_ctrl));
	t->starting = false;
	if (must(tid_open(tid, true), "block ack session") || must(iwn_nic_lock(sc), "block ack session"))
		return;
	iwn5000_ampdu_tx_start(sc, tid, t->next_sn);
	iwn_nic_unlock(sc);
	sc->agg_queue_mask |= 1 << (sc->first_agg_txq + tid);
	t->on = true;
	t->agg_n = t->bar_tries = 0;
	t->bar = true;				/* frames went out one by one since the request; it needn't wait for any of them */
}
static void session_off(u8 tid)
{
	struct iwn_softc *sc = &A->sc;
	struct tid *t = &A->t[tid];
	int qid = sc->first_agg_txq + tid;
	bool was = t->on;
	t->on = t->starting = t->bar = t->broken = t->closing = false;
	t->agg_n = 0;
	if (!was)
		return;
	while (sc->txq[qid].queued)
		release(qid, false);
	sc->agg_queue_mask &= ~(1 << qid);
	if (!A->up || !there())
		return;
	if (must(iwn_nic_lock(sc), "end of a block ack session"))
		return;
	iwn5000_ampdu_tx_stop(sc, tid, t->next_sn);
	iwn_nic_unlock(sc);
	must(tid_open(tid, false), "end of a block ack session");
}

/* something of this tid into its ring; false: nothing there, or no room */
static bool send_tid(u8 n)
{
	struct tid *t = &A->t[n];
	struct ieee80211_hdr *h;
	struct sk_buff *s;
	int qid;
	u16 sn;
	if (t->broken) {
		if (!t->closing && A->sta) {
			t->closing = true;
			ieee80211_stop_tx_ba_session(A->sta, n);
		}
		return false;
	}
	if (t->starting) {
		if (t->out)
			return false;			/* what is out singly would come after what goes out now */
		session_on(n);
		if (!t->on)
			return false;
	}
	if (t->bar && t->on && A->vif && room(t->q, true))
		send_bar(n);
	qid = t->on ? A->sc.first_agg_txq + n : t->q;
	if (!room(qid, false))
		return false;
	if (!(s = skb_peek(&t->wait))) {
		if (!t->txq || !t->more || t->hold || !A->sta)
			return false;
		if (!(s = ieee80211_tx_dequeue_ni(A->hw, t->txq))) {
			t->more = false;
			return false;
		}
		skb_queue_tail(&t->wait, s);
	}
	h = (void *)s->data;
	sn = IEEE80211_SEQ_TO_SN(le16_to_cpu(h->seq_ctrl));
	if (t->on && sn != t->next_sn) {		/* the ring's places are the sequence numbers: with a gap it can't go on */
		t->broken = true;
		return true;
	}
	skb_dequeue(&t->wait);
	if (!may_go(s) || !place(qid, s->data, s->len, IEEE80211_SKB_CB(s)->control.hw_key, s, FROM_STATION)) {
		ieee80211_free_txskb(A->hw, s);
		return true;
	}
	A->traffic = true;
	if (n == NO_TID)
		return true;
	t->next_sn = (sn + 1) & 0xfff;
	if (!t->on && A->sta && A->sta->deflink.ht_cap.ht_supported && t->q != Q_VO && n < 8 && ms_since(t->late_ns) >= 1000)
		ieee80211_start_tx_ba_session(A->sta, n, 0);
	return true;
}
static void pump(void)
{
	if (A->pumping) {
		A->again = true;
		return;
	}
	A->pumping = true;
	do {
		int idle = 0;
		A->again = false;
		/* a new channel: first somebody must be heard, else the firmware may not send there */
		if (A->wait_ns && (A->beacon.any || rtw_os_now_ns() >= A->wait_ns))
			A->wait_ns = 0;
		while (idle < TIDS + 1 && A->up && !A->busy && !A->muted && !A->wait_ns && !A->sc.fatal && !A->sc.stopping && there()) {
			u8 n = A->turn;
			struct sk_buff *s;
			A->turn = (u8)((A->turn + 1) % (TIDS + 1));
			if (n < TIDS) {
				idle = send_tid(n) ? 0 : idle + 1;
				continue;
			}
			idle++;
			while (room(Q_VO, true) && (s = skb_dequeue(&A->urgent)))
				if (!may_go(s) || !place(Q_VO, s->data, s->len, IEEE80211_SKB_CB(s)->control.hw_key, s, FROM_STATION))
					ieee80211_free_txskb(A->hw, s);
		}
		tell();
	} while (A->again);
	A->pumping = false;
}
/* what isn't in a ring yet goes back */
static void drop_waiting(void)
{
	struct sk_buff *s;
	for (int i = 0; i < TIDS; i++)
		while ((s = skb_dequeue(&A->t[i].wait)))
			through(s, false, false);
	while ((s = skb_dequeue(&A->urgent)))
		through(s, false, false);
}
static bool outstanding(void)
{
	for (int q = 0; q < A->sc.ntxqs; q++)
		if (q != DVM_CMD_QUEUE && A->sc.txq[q].queued)
			return true;
	for (int i = 0; i < TIDS; i++)
		if (skb_peek(&A->t[i].wait))
			return true;
	return skb_peek(&A->urgent) != NULL;
}
/* until the card has sent what it has. Gives the lock up */
static void drain(u32 ms)
{
	u64 since = rtw_os_now_ns();
	while (A->up && !A->muted && !A->sc.fatal && there() && outstanding() && ms_since(since) < ms) {
		rtw_os_sleep_us(1000);
		if (A->up && !A->busy)
			dvm_look(&A->sc);
		pump();
	}
}

/* ---- the channel and the access point ---- */
static u32 bss_flags(bool run)
{
	u32 f = (A->short_slot || five(A->home.freq) ? IWN_RXON_SHSLOT : 0) | (A->beacon.erp && !five(A->home.freq) ? IWN_RXON_TGG_PROT : 0);
	if (run && A->home.ht)
		f |= IWN_RXON_HT_PROTMODE((u32)A->beacon.htprot);
	if (A->home.ht40 < 0)
		f |= IWN_RXON_HT_HT40MINUS;
	if (A->home.ht40)
		f |= A->beacon.htprot == 2 ? IWN_RXON_HT_CHANMODE_PURE40 : IWN_RXON_HT_CHANMODE_MIXED2040;
	return f;
}
static void rxon_channel(bool run)
{
	struct iwn_rxon *r = &A->sc.rxon;
	u32 f = IWN_RXON_TSF | IWN_RXON_CTS_TO_SELF;
	if (!five(A->home.freq))
		f |= IWN_RXON_AUTO | IWN_RXON_24GHZ;
	r->flags = htole32(f | bss_flags(run));
	r->chan = number(A->home.freq);
	r->cck_mask = five(A->home.freq) ? 0 : 0x0f;
	r->ofdm_mask = 0x15;
	memcpy(r->bssid, A->bssid, 6);
	memcpy(r->wlap, r->myaddr, 6);
}
/* on the access point's channel, not connected; also how a connection ends */
static void listen_there(void)
{
	struct iwn_softc *sc = &A->sc;
	if (!A->home.freq || !enter())
		return;
	sc->associated = false;
	sc->calib.state = IWN_CALIB_STATE_INIT;
	A->assoc = false;
	iwn_set_led(sc, IWN_LED_LINK, 1, 0);
	sc->rxon.associd = 0;
	sc->rxon.filter &= ~htole32(IWN_FILTER_BSS);
	rxon_channel(false);
	if (!must(dvm_rxon(sc, five(A->home.freq)), "channel") && !is_zero_ether_addr(A->bssid)) {
		int tu = A->vif && A->vif->bss_conf.beacon_int ? A->vif->bss_conf.beacon_int : 100;
		A->wait_ns = rtw_os_now_ns() + (u64)min(tu, 200) * 1024000 * 3;
		A->beacon.any = false;
	}
	leave();
}
static int key_send(bool on)
{
	struct iwn_node_info n;
	memset(&n, 0, sizeof n);
	n.id = IWN_ID_BSS;
	n.control = IWN_NODE_UPDATE;
	n.flags = IWN_FLAG_SET_KEY;
	n.kflags = htole16((uint16_t)(on ? IWN_KFLAG_CCMP | IWN_KFLAG_MAP | IWN_KFLAG_KID(A->key_id) : IWN_KFLAG_INVALID));
	n.kid = on ? A->key_id : 0xff;
	if (on)
		memcpy(n.key, A->key, 16);
	return iwn5000_add_node(&A->sc, &n, 0);
}
static int connect_commands(void)
{
	struct iwn_softc *sc = &A->sc;
	const struct ieee80211_sta_ht_cap *h = &A->sta->deflink.ht_cap;
	struct iwn_cmd_timing tm;
	struct iwn_node_info n;
	int error, tu = A->vif->bss_conf.beacon_int ? A->vif->bss_conf.beacon_int : 100;
	u64 now = A->beacon.any ? A->beacon.tsf + (rtw_os_now_ns() - A->beacon.ns) / 1000 : 0, val = (u64)tu * 1024;
	memset(&tm, 0, sizeof tm);
	tm.tstamp = htole64(now);
	tm.bintval = htole16((uint16_t)tu);
	tm.lintval = htole16(10);
	tm.binitval = htole32((uint32_t)(val - now % val));
	if ((error = iwn_cmd(sc, IWN_CMD_TIMING, &tm, sizeof tm, 0)))
		return error;
	rxon_channel(true);
	sc->rxon.associd = htole16(A->aid);
	sc->rxon.filter |= htole32(IWN_FILTER_BSS);
	if ((error = dvm_rxon(sc, five(A->home.freq))))
		return error;
	memset(&n, 0, sizeof n);
	memcpy(n.macaddr, A->bssid, 6);
	n.id = IWN_ID_BSS;
	if (h->ht_supported) {
		n.htmask = htole32(IWN_AMDPU_SIZE_FACTOR_MASK | IWN_AMDPU_DENSITY_MASK);
		n.htflags = htole32(IWN_AMDPU_SIZE_FACTOR((u32)h->ampdu_factor & 3) | IWN_AMDPU_DENSITY((u32)h->ampdu_density & 7) | (A->home.ht40 ? IWN_40MHZ_ENABLE : 0));
	}
	A->aggr_off = 0;
	if ((error = iwn5000_add_node(sc, &n, 0)) || (error = table_send(true, 0)) || (A->key_on && (error = key_send(true))))
		return error;
	sc->associated = true;
	if ((error = iwn_init_sensitivity(sc)))
		return error;
	sc->calib.state = IWN_CALIB_STATE_ASSOC;
	sc->calib_cnt = 0;
	iwn_set_led(sc, IWN_LED_LINK, 0, 1);
	return 0;
}
static void connected(void)
{
	if (!A->sta || !A->vif || !A->home.freq || !enter())
		return;
	if (!must(connect_commands(), "association")) {
		A->assoc = true;
		A->stats_ns = A->heard_ns = rtw_os_now_ns();
		A->nulls = 0;
	}
	leave();
}

/* ---- the card as a whole ---- */
/* nothing moves any more when this returns, and every frame is on its way back to the station */
static void halt(void)
{
	A->up = false;
	iwn_hw_stop(&A->sc);
	A->sc.sc_flags &= ~IWN_FLAG_SCANNING;
	memset(A->slots, 0, sizeof A->slots);
	for (int i = 0; i < TIDS; i++) {
		struct tid *t = &A->t[i];
		t->out = 0;
		t->on = t->starting = t->broken = t->closing = t->bar = false;
	}
	A->assoc = false;
	drop_waiting();
}
/* a fault nobody can mend from here: the card is stopped, and the station, which asks rtw_firmware_silent(), sets everything up anew */
static void fault(const char *why)
{
	u64 ms = ms_since(faults.ns);
	if (A->dead)
		return;
	faults.n -= (u8)min((u64)faults.n, ms / FAULT_MS);
	if (faults.n < 255)
		faults.n++;
	faults.ns = rtw_os_now_ns();
	LOG("%s: the card is stopped and set up anew (%u)\n", why, faults.n);
	halt();
	A->dead = true;
	tell();
}
/* stopped because it must be (too hot, the radio switched off), until tick() sees that it may run again */
static void pause(void)
{
	bool was = A->assoc;
	halt();
	tell();
	if (was && A->vif)
		ieee80211_connection_loss(A->vif);
}

static irqreturn_t interrupt(int irq, void *arg)
{
	(void)irq; (void)arg;
	if (!A)
		return IRQ_NONE;
	A->interrupts++;
	if (A->busy) {				/* somebody waits for just this */
		if (there())
			dvm_look(&A->sc);
		return IRQ_HANDLED;
	}
	if (!A->up || !there())
		return IRQ_NONE;
	IWN_WRITE(&A->sc, IWN_INT_MASK, 0);
	napi_schedule(&A->napi);
	return IRQ_HANDLED;
}
static int poll(struct napi_struct *n, int budget)
{
	struct sk_buff *s;
	int got = 0;
	if (A->up && !A->busy) {
		dvm_look(&A->sc);
		if (A->sc.fatal || A->sc.gone || A->sc.too_hot || A->sc.radio_off)
			mod_delayed_work(NULL, &A->tick, 0);
		if (A->scan.ended)
			mod_delayed_work(NULL, &A->scan_work, 0);
		pump();
	}
	while (A->up && got < budget && (s = skb_dequeue(&A->got))) {
		ieee80211_rx_napi(A->hw, NULL, s, &A->napi);
		got++;
	}
	if (got < budget && napi_complete_done(n, got) && A->up && !A->busy && there())
		IWN_WRITE(&A->sc, IWN_INT_MASK, A->sc.int_mask);
	return got;
}

static void null_frame(void) { own_frame(ieee80211_nullfunc_get(A->hw, A->vif, -1, false)); }

/* slot time and protection changed while we are connected */
static void slot_update(void)
{
	struct iwn_softc *sc = &A->sc;
	struct iwn_rxon *r = &sc->rxon;
	struct iwn_rxon_assoc a;
	u32 flags = letoh32(r->flags) & ~(u32)(IWN_RXON_HT_HT40MINUS | IWN_RXON_SHSLOT | IWN_RXON_TGG_PROT | IWN_RXON_HT_PROTMODE(3) | IWN_RXON_HT_CHANMODE_PURE40 | IWN_RXON_HT_CHANMODE_MIXED2040);
	A->slot_dirty = false;
	flags |= bss_flags(true);
	if (flags == letoh32(r->flags))
		return;
	r->flags = htole32(flags);
	memset(&a, 0, sizeof a);
	a.flags = r->flags;
	a.filter = r->filter;
	a.ofdm_mask = r->ofdm_mask;
	a.cck_mask = r->cck_mask;
	a.ht_single_mask = r->ht_single_mask;
	a.ht_dual_mask = r->ht_dual_mask;
	a.ht_triple_mask = r->ht_triple_mask;
	a.rxchain = r->rxchain;
	a.acquisition = r->acquisition;
	must(iwn_cmd(sc, IWN_CMD_RXON_ASSOC, &a, sizeof a, 1), "protection");
	rtw_os_delay_us(100);
	must(iwn5000_set_txpower(sc, 1), "protection");
	rtw_os_delay_us(100);
	must(iwn_set_pslevel(sc, 0, 0, 1), "protection");
}

/* has the card gone through the whole ring? -1: it doesn't say */
static int sent_all(int q)
{
	struct iwn_softc *sc = &A->sc;
	u32 at;
	if (!sc->txq[q].queued)
		return 1;
	if (iwn_nic_lock(sc))
		return -1;
	at = iwn_prph_read(sc, IWN5000_SCHED_QUEUE_RDPTR(q));
	iwn_nic_unlock(sc);
	return (at & 0xff) == (u32)sc->txq[q].cur;
}
/* its reports for them got lost */
static u32 give_back(int q)
{
	struct iwn_tx_ring *ring = &A->sc.txq[q];
	u32 n = (u32)ring->queued;
	A->count.lost += n;
	if (n && q >= A->sc.first_agg_txq)
		A->t[q - A->sc.first_agg_txq].bar = true;
	while (ring->queued)
		release(q, false);
	return n;
}
/* rings that stand still: the card has sent everything and its reports got lost, or it doesn't send */
static bool stuck(void)
{
	struct iwn_softc *sc = &A->sc;
	const struct iwn_tx_ring *cmd = &sc->txq[DVM_CMD_QUEUE];
	if (!cmd->queued || cmd->read != A->cmd_read) {
		A->cmd_read = cmd->read;
		A->cmd_ns = rtw_os_now_ns();
	} else if (ms_since(A->cmd_ns) >= 2000) {
		fault("a command is never answered");
		return true;
	}
	if (A->scan.running)
		return false;
	for (int q = 0; q < sc->ntxqs; q++) {
		if (q == DVM_CMD_QUEUE || !sc->txq[q].queued || ms_since(A->moved_ns[q]) < STUCK_MS)
			continue;
		if (sent_all(q) != 1) {
			fault("sending stands still");
			return true;
		}
		give_back(q);
	}
	return false;
}

static void tick(struct work_struct *w)
{
	struct iwn_softc *sc = &A->sc;
	bool off;
	u32 v;
	(void)w;
	if (!A->ticking || A->dead)
		return;
	/* messages that get lost altogether: then the rings are looked at often enough to do without */
	if (A->interrupts != A->interrupts_then)
		A->blind = 0;
	else if (sc->rxq.cur != A->rx_then && A->blind < 255)
		A->blind++;
	A->interrupts_then = A->interrupts;
	A->rx_then = sc->rxq.cur;
	ieee80211_queue_delayed_work(A->hw, &A->tick, A->up && A->blind >= 3 ? POLL_MS : TICK_MS);
	if (A->busy)
		return;
	if (A->cooling) {
		if (ms_since(faults.hot_ns) >= HOT_MS)
			A->dead = true;
		return;
	}
	v = IWN_READ(sc, IWN_GP_CNTRL);
	if (sc->gone || v == 0xffffffff) {
		sc->gone = true;
		return fault("it answers nothing but ones");
	}
	off = !(v & IWN_GP_CNTRL_RFKILL);
	if (off != A->radio_off) {
		A->radio_off = off;
		LOG("the radio is switched %s\n", off ? "off" : "on");
		wiphy_rfkill_set_hw_state(A->hw->wiphy, off);
		if (!off && !A->up) {
			A->dead = true;
			return;
		}
		if (off && A->up)
			return pause();
	}
	if (!A->up)
		return;
	if (sc->fatal)
		return fault("the firmware has stopped");
	if (sc->too_hot) {
		LOG("the card is too hot and pauses\n");
		faults.hot_ns = rtw_os_now_ns();
		A->cooling = true;
		return pause();
	}
	napi_schedule(&A->napi);
	rtw_os_kick();
	if (ms_since(A->slow_ns) < TICK_MS - 10)
		return;
	A->slow_ns = rtw_os_now_ns();
	if (stuck())
		return;
	for (int i = 0; i < TIDS; i++)
		A->t[i].more = A->t[i].txq != NULL;
	if (A->assoc) {
		a9k_rates_update(&A->rates, rtw_os_now_ns() / 1000000);
		if (A->traffic)
			must(table_send(false, 1), "rates");
		A->traffic = false;
		if (A->slot_dirty)
			slot_update();
		if (ms_since(A->stats_ns) >= STATS_MS) {	/* the answer starts the calibration of what the temperature changed */
			uint32_t flags = 0;
			A->stats_ns = rtw_os_now_ns();
			must(iwn_cmd(sc, IWN_CMD_GET_STATISTICS, &flags, sizeof flags, 1), "statistics");
		}
	}
	pump();
	if (A->assoc && !A->scan.req && A->vif && ms_since(A->heard_ns) >= SILENT_MS) {
		if (A->nulls++ < 5) {
			null_frame();
		} else {
			A->nulls = 0;
			A->heard_ns = rtw_os_now_ns();
			ieee80211_beacon_loss(A->vif);
		}
	}
}

/* ---- scanning: the firmware does it, one list of channels of one kind per command ---- */
static bool passive(const struct ieee80211_channel *c) { return (c->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR)) || !A->scan.req->req.n_ssids; }
/* 0: the card is on it. ENOENT: no channels left */
static int scan_command(void)
{
	struct iwn_softc *sc = &A->sc;
	struct cfg80211_scan_request *r = &A->scan.req->req;
	const struct ieee80211_scan_ies *ie = &A->scan.req->ies;
	struct iwn_scan_hdr *hdr = (void *)A->scan.cmd;
	struct iwn_cmd_data *tx = (void *)(hdr + 1);
	struct iwn_scan_essid *essid = (void *)(tx + 1);
	struct iwn_scan_chan *chan;
	u8 *frame = (u8 *)(essid + 20), *p = frame, *end = A->scan.cmd + sizeof A->scan.cmd;
	const struct ieee80211_channel *c;
	int band, named = 0, n = 0, error, tu = A->vif && A->vif->bss_conf.beacon_int ? A->vif->bss_conf.beacon_int : 100;
	bool quiet, high;
	u32 all_ms = 0;
	u16 chain;
	while (A->scan.at < r->n_channels && ((c = r->channels[A->scan.at])->flags & IEEE80211_CHAN_DISABLED))
		A->scan.at++;
	if (A->scan.at >= r->n_channels)
		return ENOENT;
	c = r->channels[A->scan.at];
	high = five(c->center_freq);
	quiet = passive(c);
	band = high ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	memset(A->scan.cmd, 0, sizeof A->scan.cmd);
	hdr->quiet_time = htole16(10);
	hdr->quiet_threshold = htole16(1);
	if (A->assoc) {					/* back to the access point in between */
		hdr->max_out = htole32(200 * 1024);
		hdr->pause_scan = htole32((uint32_t)(((100 / tu) << 22) | ((100 % tu) * 1024)));
	}
	chain = (u16)(IWN_RXCHAIN_VALID(sc->rxchainmask) | IWN_RXCHAIN_FORCE_MIMO_SEL(sc->rxchainmask) | IWN_RXCHAIN_DRIVER_FORCE | IWN_RXCHAIN_FORCE_SEL(sc->rxchainmask));
	hdr->rxchain = htole16(chain);
	hdr->filter = htole32(IWN_FILTER_MULTICAST | IWN_FILTER_BEACON);
	tx->flags = htole32(IWN_TX_AUTO_SEQ);
	tx->id = sc->broadcast_id;
	tx->lifetime = htole32(IWN_LIFETIME_INFINITE);
	if (high) {
		tx->plcp = dvm_rate(IWN_RIDX_OFDM6)->plcp;
	} else {
		hdr->flags = htole32(IWN_RXON_24GHZ | IWN_RXON_AUTO);
		tx->plcp = dvm_rate(IWN_RIDX_CCK1)->plcp;
		tx->rflags = IWN_RFLAG_CCK;
	}
	tx->rflags |= IWN_RFLAG_ANT(IWN_LSB(sc->txchainmask));
	if (!quiet)
		for (int i = 0; i < r->n_ssids && named < 20; i++)
			if (r->ssids[i].ssid_len) {		/* one without a name is asked for in any case */
				essid[named].id = 0;
				essid[named].len = r->ssids[i].ssid_len;
				memcpy(essid[named++].data, r->ssids[i].ssid, r->ssids[i].ssid_len);
			}
	p[0] = 0x40;
	memset(p + 4, 0xff, 6);
	memcpy(p + 10, sc->rxon.myaddr, 6);
	memset(p + 16, 0xff, 6);
	p += 24;
	*p++ = 0;						/* no name; the firmware puts in the others */
	*p++ = 0;
	if (ie->len[band] + ie->common_ie_len <= (size_t)(end - p) / 2) {
		if (ie->len[band])
			memcpy(p, ie->ies[band], ie->len[band]);
		p += ie->len[band];
		if (ie->common_ie_len)
			memcpy(p, ie->common_ies, ie->common_ie_len);
		p += ie->common_ie_len;
	}
	tx->len = htole16((uint16_t)(p - frame));
	/* "never" instead of "off": some versions of the firmware stop at a zero, others take it as a switch (iwn(4)) */
	hdr->crc_threshold = !quiet ? IWN_GOOD_CRC_TH_DEFAULT : (sc->tlv_feature_flags & IWN_UCODE_TLV_FLAGS_NEWSCAN) ? IWN_GOOD_CRC_TH_DISABLED : IWN_GOOD_CRC_TH_NEVER;
	chan = (void *)p;
	for (; A->scan.at < r->n_channels && (u8 *)(chan + 1) <= end; A->scan.at++) {
		int active, listen;
		c = r->channels[A->scan.at];
		if (c->flags & IEEE80211_CHAN_DISABLED)
			continue;
		if (five(c->center_freq) != high || passive(c) != quiet)
			break;
		active = high ? 20 + 2 * (named + 1) : 30 + 3 * (named + 1);
		listen = high ? 110 : 120;
		if (A->assoc)
			listen = min(listen, min(100, tu * 85 / 100));
		if (listen <= active)
			listen = active + 1;
		chan->flags = htole32((uint32_t)(quiet ? IWN_CHAN_PASSIVE : IWN_CHAN_ACTIVE | IWN_CHAN_NPBREQS(named)));
		chan->chan = htole16(number((u16)c->center_freq));
		chan->rf_gain = high ? 0x3b : 0x28;
		chan->dsp_gain = 0x6e;
		chan->active = htole16((uint16_t)active);
		chan->passive = htole16((uint16_t)listen);
		all_ms += (u32)listen + (A->assoc ? 250 : 20);
		chan++;
		n++;
	}
	hdr->nchan = (uint8_t)n;
	hdr->len = htole16((uint16_t)((u8 *)chan - A->scan.cmd));
	A->scan.ended = false;
	if ((error = iwn_cmd(sc, IWN_CMD_SCAN, A->scan.cmd, (int)((u8 *)chan - A->scan.cmd), 1)))
		return error;
	sc->sc_flags |= IWN_FLAG_SCANNING;
	A->scan.running = true;
	A->scan.until_ns = rtw_os_now_ns() + (u64)(all_ms + SCAN_OVER_MS) * 1000000;
	return 0;
}
static void scan_end(bool aborted)
{
	struct cfg80211_scan_info i = { .aborted = aborted };
	A->scan.req = NULL;
	A->scan.running = A->scan.ended = A->scan.abort = false;
	A->sc.sc_flags &= ~IWN_FLAG_SCANNING;
	A->heard_ns = rtw_os_now_ns();
	A->nulls = 0;
	if (A->up && !A->assoc)
		iwn_set_led(&A->sc, IWN_LED_LINK, 1, 0);
	ieee80211_scan_completed(A->hw, &i);
	pump();
}
static void scan_step(struct work_struct *w)
{
	int error;
	(void)w;
	if (!A->scan.req)
		return;
	if (!A->up)
		return scan_end(true);
	if (A->busy) {
		ieee80211_queue_delayed_work(A->hw, &A->scan_work, 5);
		return;
	}
	if (A->scan.running && !A->scan.ended) {
		if (rtw_os_now_ns() < A->scan.until_ns) {
			if (A->scan.abort && A->scan.until_ns > rtw_os_now_ns() + ABORT_MS * 1000000ull) {
				A->scan.until_ns = rtw_os_now_ns() + ABORT_MS * 1000000ull;
				must(iwn_cmd(&A->sc, IWN_CMD_SCAN_ABORT, NULL, 0, 1), "end of a scan");
			}
			ieee80211_queue_delayed_work(A->hw, &A->scan_work, 50);
			return;
		}
		LOG("a scan has no end\n");
		A->sc.fatal = true;				/* tick() does the rest */
		return scan_end(true);
	}
	A->scan.running = false;
	if (A->scan.abort)
		return scan_end(true);
	if ((error = scan_command()))
		return scan_end(error != ENOENT);
	if (!A->assoc)
		iwn_set_led(&A->sc, IWN_LED_LINK, 10, 10);
	ieee80211_queue_delayed_work(A->hw, &A->scan_work, 50);
}

/* ---- what the station calls ---- */
static void op_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *control, struct sk_buff *s)
{
	struct ieee80211_hdr *h = (void *)s->data;
	(void)control;
	if (!A->up || A->muted) {
		ieee80211_free_txskb(hw, s);
		return;
	}
	/* one with a number of a tid's own goes with that tid, or the numbers would be out of order */
	if (ieee80211_is_data_qos(h->frame_control) && !is_multicast_ether_addr(h->addr1))
		skb_queue_tail(&A->t[ieee80211_get_tid(h) & 15].wait, s);
	else
		skb_queue_tail(&A->urgent, s);
	pump();
}
static void op_wake(struct ieee80211_hw *hw, struct ieee80211_txq *txq)
{
	u8 tid = txq->tid < NO_TID ? txq->tid : NO_TID;
	(void)hw;
	A->t[tid].txq = txq;
	A->t[tid].q = queue_of(txq->ac);
	A->t[tid].more = true;
	pump();
}
static int edca_send(void)
{
	struct iwn_edca_params e;
	memset(&e, 0, sizeof e);
	e.flags = htole32(IWN_EDCA_UPDATE);
	for (int i = 0; i < QUEUES; i++) {
		e.ac[i].aifsn = (uint8_t)A->edca[i].aifs;
		e.ac[i].cwmin = htole16((uint16_t)A->edca[i].cw_min);
		e.ac[i].cwmax = htole16((uint16_t)A->edca[i].cw_max);
		e.ac[i].txoplimit = htole16((uint16_t)A->edca[i].txop);
	}
	return must(iwn_cmd(&A->sc, IWN_CMD_EDCA_PARAMS, &e, sizeof e, 1), "queue settings");
}
static void begin(void)
{
	A->ticking = true;
	ieee80211_queue_delayed_work(A->hw, &A->tick, TICK_MS);
}
static int op_start(struct ieee80211_hw *hw)
{
	struct iwn_softc *sc = &A->sc;
	int error;
	(void)hw;
	if (IWN_READ(sc, IWN_GP_CNTRL) == 0xffffffff)
		return -EIO;
	sc->gone = A->dead = false;
	if (faults.n > FAULTS && ms_since(faults.ns) < (u64)(faults.n - FAULTS) * FAULT_MS) {
		LOG("too many faults (%u), the card is left alone for a while\n", faults.n);
		return -EIO;
	}
	A->muted = A->radio_off = A->cooling = A->assoc = A->slot_dirty = false;
	if (faults.hot_ns && ms_since(faults.hot_ns) < HOT_MS) {
		A->cooling = true;
		begin();
		return 0;
	}
	sc->stopping = false;
	A->busy = true;
	rtw_os_bus_master(A->pdev->os, true);
	A->mastered = true;
	memset(A->slots, 0, sizeof A->slots);
	error = dvm_hw_up(sc);
	A->busy = false;
	if (sc->stopping)
		return -EIO;
	if (error) {
		iwn_hw_stop(sc);
		rtw_os_bus_master(A->pdev->os, false);
		A->mastered = false;
		if (error == EPERM && !sc->gone) {		/* the switch on the case: tick() waits for it */
			A->radio_off = true;
			wiphy_rfkill_set_hw_state(A->hw->wiphy, true);
			begin();
			return 0;
		}
		LOG("the card doesn't start: %d\n", error);
		return -EIO;
	}
	wiphy_rfkill_set_hw_state(A->hw->wiphy, false);
	A->up = true;
	A->interrupts_then = A->interrupts;
	A->rx_then = sc->rxq.cur;
	A->cmd_read = -1;
	A->blind = 0;
	A->slow_ns = A->stats_ns = rtw_os_now_ns();
	napi_enable(&A->napi);
	A->napi_on = true;
	edca_send();
	begin();
	napi_schedule(&A->napi);
	return 0;
}
static void op_stop(struct ieee80211_hw *hw, bool suspend)
{
	(void)hw; (void)suspend;
	A->ticking = false;
	A->sc.stopping = true;
	while (A->busy || A->waiters)
		rtw_os_sleep_us(1000);
	if (A->up)
		halt();
	else
		drop_waiting();
	if (A->scan.req)
		scan_end(true);
	tell();
	if (A->napi_on)
		napi_disable(&A->napi);
	A->napi_on = false;
	skb_queue_purge(&A->got);
	cancel_delayed_work(&A->tick);
	cancel_delayed_work(&A->scan_work);
	if (A->mastered)
		rtw_os_bus_master(A->pdev->os, false);
	A->mastered = false;
}
static int op_add_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct iwn_softc *sc = &A->sc;
	int error = 0;
	(void)hw;
	A->vif = vif;
	if (!memcmp(sc->myaddr, vif->addr, 6))
		return 0;
	memcpy(sc->myaddr, vif->addr, 6);			/* (dvm_hw_up() takes it from here) */
	if (!enter())
		return 0;
	memcpy(sc->rxon.myaddr, vif->addr, 6);
	memcpy(sc->rxon.wlap, vif->addr, 6);
	error = must(dvm_rxon(sc, sc->rxon.chan > 14), "address");
	leave();
	return error;
}
static void op_remove_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	(void)hw; (void)vif;
	drop_waiting();
	tell();
	A->vif = NULL;
}
static void op_filter(struct ieee80211_hw *hw, unsigned changed, unsigned *flags, u64 mc) { (void)hw; (void)changed; (void)mc; *flags &= FIF_ALLMULTI; }
static int op_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif, unsigned link, u16 ac, const struct ieee80211_tx_queue_params *p)
{
	int q = queue_of(ac);
	(void)hw; (void)vif; (void)link;
	A->edca[q].aifs = p->aifs;
	A->edca[q].cw_min = p->cw_min;
	A->edca[q].cw_max = p->cw_max;
	A->edca[q].txop = p->txop * 32;
	return A->up && !A->busy ? edca_send() : 0;
}
static void op_link_info(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *c, u64 changed)
{
	(void)hw; (void)vif;
	if (changed & BSS_CHANGED_ERP_SLOT) {
		A->short_slot = c->use_short_slot;
		A->slot_dirty = true;				/* tick(), if we are connected */
	}
	if (changed & BSS_CHANGED_BSSID) {
		memset(A->bssid, 0, 6);
		if (c->bssid)
			memcpy(A->bssid, c->bssid, 6);
		memset(&A->beacon, 0, sizeof A->beacon);
		listen_there();
	}
}
static void rates(struct ieee80211_sta *sta)
{
	int band = five(A->home.freq) ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ, shift = band == NL80211_BAND_5GHZ ? 4 : 0;
	u32 legacy = sta->deflink.supp_rates[band] << shift, basic = A->vif ? A->vif->bss_conf.basic_rates << shift : 0;
	const struct ieee80211_sta_ht_cap *h = &sta->deflink.ht_cap;
	bool wide = A->home.ht40 && sta->deflink.bandwidth >= IEEE80211_STA_RX_BW_40;
	u8 mcs[3] = { 0 };
	for (int i = 0; i < 3 && h->ht_supported; i++)
		mcs[i] = i < A->sc.ntxchains ? h->mcs.rx_mask[i] : 0;
	if (!legacy)
		legacy = shift ? 0xff0 : 0xfff;
	if (!basic)
		basic = shift ? 0x150 : 0x00f;
	a9k_rates_init(&A->rates, (u16)legacy, (u16)basic, mcs, wide, wide ? h->cap & IEEE80211_HT_CAP_SGI_40 : h->cap & IEEE80211_HT_CAP_SGI_20);
	memset(&A->table, 0, sizeof A->table);
	memset(&A->before, 0, sizeof A->before);
}
static void op_vif_cfg(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 changed)
{
	(void)hw;
	if (!(changed & BSS_CHANGED_ASSOC))
		return;
	A->aid = vif->cfg.assoc ? vif->cfg.aid & 0x3fff : 0;
	if (vif->cfg.assoc) {
		connected();
	} else {
		for (u8 i = 0; i < 8; i++)
			session_off(i);
		listen_there();
	}
}
/* nothing of this access point may reach the next one: no key, no block ack session, no number */
static void forget_station(void)
{
	A->sta = NULL;
	A->key_on = false;
	memset(A->key, 0, sizeof A->key);
	memset(A->many, 0, sizeof A->many);
	A->many_on = 0;
	for (int i = 0; i < TIDS; i++) {
		struct tid *t = &A->t[i];
		t->txq = NULL;
		t->more = t->hold = t->starting = t->on = t->broken = t->closing = t->bar = false;
		t->q = Q_BE;
		t->late_ns = 0;
	}
}
static int op_sta_state(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, enum ieee80211_sta_state from, enum ieee80211_sta_state to)
{
	(void)hw; (void)vif; (void)from;
	if (to == IEEE80211_STA_NOTEXIST) {
		for (int i = 0; i < TIDS; i++) {
			A->t[i].txq = NULL;
			A->t[i].more = false;
		}
		drop_waiting();
		drain(DRAIN_MS);				/* what the card still has names this access point */
		for (u8 i = 0; i < 8; i++)
			session_off(i);
		forget_station();
		tell();
		return 0;
	}
	A->sta = sta;
	if (to == IEEE80211_STA_NONE || to == IEEE80211_STA_ASSOC)
		rates(sta);
	return 0;
}

static int op_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd, struct ieee80211_vif *vif, struct ieee80211_sta *sta, struct ieee80211_key_conf *k)
{
	int error = 0;
	(void)hw; (void)vif; (void)sta;
	if (k->cipher != WLAN_CIPHER_SUITE_CCMP || k->keylen != 16)
		return -EOPNOTSUPP;
	/* the card knows one key per station it talks to; frames for many are opened in dvm_got_frame() */
	if (!(k->flags & IEEE80211_KEY_FLAG_PAIRWISE)) {
		if ((u8)k->keyidx > 3)
			return -EINVAL;
		k->hw_key_idx = 0;
		A->many_on &= (u8)~(1u << k->keyidx);
		memset(A->many[k->keyidx], 0, 16);
		if (cmd == SET_KEY) {
			memcpy(A->many[k->keyidx], k->key, 16);
			A->many_on |= (u8)(1u << k->keyidx);
		}
		return 0;
	}
	/* what waits under the old key must not go out under none, or a new one. (What is in a ring carries its own) */
	if (A->key_on) {
		drop_waiting();
		tell();
	}
	A->key_on = cmd == SET_KEY;
	A->key_id = (u8)k->keyidx;
	memcpy(A->key, k->key, 16);
	if (cmd != SET_KEY)
		memset(A->key, 0, 16);
	k->hw_key_idx = 0;
	if (A->assoc && enter()) {
		error = must(key_send(A->key_on), "key");
		leave();
	}
	if (error)
		A->key_on = false;
	return cmd == SET_KEY ? error : 0;
}

static int op_ampdu(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_ampdu_params *p)
{
	u8 tid = p->tid & 15;
	struct tid *t = &A->t[tid];
	struct iwn_node_info n;
	int error;
	(void)hw;
	switch (p->action) {
	case IEEE80211_AMPDU_RX_START:
	case IEEE80211_AMPDU_RX_STOP:
		if (!enter())
			return -EIO;
		memset(&n, 0, sizeof n);
		n.id = IWN_ID_BSS;
		n.control = IWN_NODE_UPDATE;
		if (p->action == IEEE80211_AMPDU_RX_START) {
			n.flags = IWN_FLAG_SET_ADDBA;
			n.addba_tid = tid;
			n.addba_ssn = htole16(p->ssn);
		} else {
			n.flags = IWN_FLAG_SET_DELBA;
			n.delba_tid = tid;
		}
		error = must(iwn5000_add_node(&A->sc, &n, 1), "the access point's block ack session");
		leave();
		return error;
	case IEEE80211_AMPDU_TX_START:
		/* The request names the next number as the first one of the session: frames with lower numbers still under way would come
		 * after it, and the access point throws those away */
		if (tid > 7 || !A->up)
			return -EINVAL;
		t->hold = true;
		for (int i = 0; i < DRAIN_MS && A->up && (t->out || skb_peek(&t->wait)); i++) {
			rtw_os_sleep_us(1000);
			if (A->up && !A->busy)
				dvm_look(&A->sc);
			pump();
		}
		t->hold = false;
		if (!A->up)
			return -EIO;
		if (t->out || skb_peek(&t->wait)) {	/* a slow link: no request now, asked for again with a later frame */
			t->late_ns = rtw_os_now_ns();
			return -EAGAIN;
		}
		t->next_sn = p->ssn & 0xfff;
		return 0;
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		if (!A->up || !A->sta)			/* the answer was still waiting to be read when the card stopped */
			return -EIO;
		t->depth = p->buf_size && p->buf_size < 64 ? p->buf_size : AGG_DEPTH;
		t->starting = true;				/* send_tid(), once the frames sent singly are through */
		pump();
		return 0;
	case IEEE80211_AMPDU_TX_STOP_CONT:
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		if (tid < 8)
			session_off(tid);
		ieee80211_stop_tx_ba_cb_irqsafe(vif, p->sta->addr, p->tid);
		pump();
		return 0;
	default:
		return 0;
	}
}

static void op_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u32 queues, bool drop)
{
	(void)hw; (void)vif; (void)queues;
	if (drop) {
		drop_waiting();
		tell();
		return;
	}
	drain(200);
}

static int op_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_scan_request *r)
{
	(void)vif;
	if (!A->up || A->scan.req)
		return -EBUSY;
	A->scan.req = r;
	A->scan.at = 0;
	A->scan.running = A->scan.ended = A->scan.abort = false;
	ieee80211_queue_delayed_work(hw, &A->scan_work, 0);
	return 0;
}
static void op_cancel_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	(void)hw; (void)vif;
	A->scan.abort = true;
	if (A->scan.req)
		mod_delayed_work(NULL, &A->scan_work, 0);
}
/* the switch on the case, while nobody uses the card; else tick() looks */
static void op_rfkill(struct ieee80211_hw *hw)
{
	u32 v;
	bool off;
	if (A->ticking || A->busy || !there() || (v = IWN_READ(&A->sc, IWN_GP_CNTRL)) == 0xffffffff)
		return;
	off = !(v & IWN_GP_CNTRL_RFKILL);
	if (off != A->radio_off)
		wiphy_rfkill_set_hw_state(hw->wiphy, off);
	A->radio_off = off;
}

static int home(struct ieee80211_chanctx_conf *c)
{
	const struct cfg80211_chan_def *d = &c->def;
	A->home.freq = (u16)d->chan->center_freq;		/* the card goes there when it hears the access point's address */
	A->home.ht = d->width != NL80211_CHAN_WIDTH_20_NOHT;
	A->home.ht40 = d->width != NL80211_CHAN_WIDTH_40 ? 0 : d->center_freq1 > d->chan->center_freq ? 1 : -1;
	return 0;
}
static int op_add_ctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c) { (void)hw; (void)c; return 0; }
static void op_remove_ctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c) { (void)hw; (void)c; }
static void op_change_ctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c, u32 changed)
{
	(void)hw; (void)changed;
	home(c);
	if (A->sta)
		rates(A->sta);
	A->slot_dirty = true;
}
static int op_assign(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *l, struct ieee80211_chanctx_conf *c) { (void)hw; (void)vif; (void)l; return home(c); }
static void op_unassign(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *l, struct ieee80211_chanctx_conf *c)
{
	(void)hw; (void)vif; (void)l; (void)c;
	A->home.freq = 0;
}
static void op_statistics(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, struct station_info *i)
{
	const struct a9k_rate *r = a9k_rate_at(&A->rates, A->rates.best);
	(void)hw; (void)vif; (void)sta;
	if (r->ht) {
		i->txrate.flags = RATE_INFO_FLAGS_MCS | (r->sgi ? RATE_INFO_FLAGS_SHORT_GI : 0);
		i->txrate.mcs = r->code & 0x7f;
		i->txrate.nss = (u8)((r->code >> 3 & 3) + 1);
		i->txrate.bw = r->ht40 ? RATE_INFO_BW_40 : RATE_INFO_BW_20;
	} else
		i->txrate.legacy = r->kbps100;
	i->filled |= BIT_ULL(NL80211_STA_INFO_TX_BITRATE);
}

static const struct ieee80211_ops ops = {
	.tx = op_tx, .wake_tx_queue = op_wake, .start = op_start, .stop = op_stop, .add_interface = op_add_interface, .remove_interface = op_remove_interface,
	.configure_filter = op_filter, .vif_cfg_changed = op_vif_cfg, .link_info_changed = op_link_info, .conf_tx = op_conf_tx, .sta_state = op_sta_state,
	.set_key = op_set_key, .ampdu_action = op_ampdu, .flush = op_flush, .hw_scan = op_scan, .cancel_hw_scan = op_cancel_scan,
	.add_chanctx = op_add_ctx, .remove_chanctx = op_remove_ctx, .change_chanctx = op_change_ctx, .assign_vif_chanctx = op_assign,
	.unassign_vif_chanctx = op_unassign, .sta_statistics = op_statistics, .rfkill_poll = op_rfkill,
};

/* ---- the world's rules: the station's table first, then what the card's own memory forbids ---- */
static void world(struct wiphy *w, struct regulatory_request *q)
{
	(void)q;
	for (int b = 0; b < 2; b++) {
		struct ieee80211_supported_band *band = w->bands[b ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ];
		for (int i = 0; band && i < band->n_channels; i++) {
			struct ieee80211_channel *c = &band->channels[i];
			if (c->max_reg_power & 0x100)
				c->flags |= IEEE80211_CHAN_NO_IR;
			if (c->max_reg_power & 0x200)
				c->flags |= IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR;
			c->max_power = min(c->max_power, c->max_reg_power & 0xff);
		}
	}
}

static struct ieee80211_rate bitrates[12] = {
	{ .bitrate = 10 }, { .bitrate = 20 }, { .bitrate = 55 }, { .bitrate = 110 }, { .bitrate = 60 }, { .bitrate = 90 }, { .bitrate = 120 }, { .bitrate = 180 },
	{ .bitrate = 240 }, { .bitrate = 360 }, { .bitrate = 480 }, { .bitrate = 540 },
};
static int bands(void)
{
	struct iwn_softc *sc = &A->sc;
	int all = 0;
	for (int b = 0; b < 2; b++) {
		struct ieee80211_supported_band *band = &A->band[b];
		struct ieee80211_sta_ht_cap *h = &band->ht_cap;
		bool wide = false;
		band->band = b ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
		band->channels = A->chan[b];
		band->bitrates = bitrates + (b ? 4 : 0);
		band->n_bitrates = b ? 8 : 12;
		for (int n = b ? 15 : 1; n < (b ? 200 : 15) && band->n_channels < 40; n++) {
			struct ieee80211_channel *x = &A->chan[b][band->n_channels];
			u8 f = sc->chan_flags[n];
			int dbm = sc->maxpwr[n] > 0 ? sc->maxpwr[n] : 0;
			if (!(f & DVM_CH_VALID))
				continue;
			x->band = band->band;
			x->center_freq = (u16)ieee80211_channel_to_frequency(n, band->band);
			x->hw_value = (u16)n;
			/* what the card's ROM says; world() puts it on top of the table's */
			x->max_reg_power = dbm | (f & DVM_CH_PASSIVE ? 0x100 : 0) | (f & DVM_CH_RADAR ? 0x200 : 0);
			x->max_power = dbm;
			x->flags = (f & DVM_CH_HT40UP ? 0 : IEEE80211_CHAN_NO_HT40PLUS) | (f & DVM_CH_HT40DOWN ? 0 : IEEE80211_CHAN_NO_HT40MINUS);
			wide |= (f & (DVM_CH_HT40UP | DVM_CH_HT40DOWN)) != 0;
			band->n_channels++;
		}
		if (sc->sc_flags & IWN_FLAG_HAS_11N) {
			h->ht_supported = true;
			h->cap = (u16)((wide ? IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_40 : 0) | IEEE80211_HT_CAP_SGI_20 |
				       0x000c /* no power save with one antenna */ | (b ? 0 : IEEE80211_HT_CAP_DSSSCCK40));
			h->ampdu_factor = 3;
			h->ampdu_density = 5;
			for (int i = 0; i < sc->nrxchains && i < 3; i++)
				h->mcs.rx_mask[i] = 0xff;
			h->mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
			if (sc->ntxchains != sc->nrxchains)
				h->mcs.tx_params |= (u8)(0x02 | (sc->ntxchains - 1) << 2);
		}
		if (band->n_channels)
			A->hw->wiphy->bands[band->band] = band;
		all += band->n_channels;
	}
	return all ? 0 : -EIO;
}

static void clean_up(void)
{
	struct ieee80211_hw *hw = A->hw;
	rtw_os_bus_master(A->pdev->os, false);
	if (A->irq)
		devm_free_irq(&A->pdev->dev, A->pdev->irq, A);
	dvm_hw_free(&A->sc);
	A = NULL;
	ieee80211_free_hw(hw);
}
/* where the PCI Express capability is, or 0 */
static int express(void *os)
{
	int at = (int)(rtw_os_cfg_read(os, 0x34, 1) & 0xfc);
	for (int i = 0; i < 48 && at >= 0x40; i++) {
		u32 v = rtw_os_cfg_read(os, at, 2);
		if ((v & 0xff) == 0x10)
			return at;
		if ((v & 0xff) == 0xff)
			return 0;
		at = (int)(v >> 8 & 0xfc);
	}
	return 0;
}

static int probe_card(struct pci_dev *pdev, const struct pci_device_id *id)
{
	static const struct ieee80211_iface_limit limit = { 1, BIT(NL80211_IFTYPE_STATION) };
	static const struct ieee80211_iface_combination combination = { &limit, 1, 1, 1 };
	static const struct { int aifs, lo, hi, txop; } usual[QUEUES] = { { 3, 15, 1023, 0 }, { 7, 15, 1023, 0 }, { 2, 7, 15, 3008 }, { 2, 3, 7, 1504 } };
	struct iwn_softc *sc;
	struct ieee80211_hw *hw;
	int ret;
	(void)id;
	if (A)
		return -EBUSY;
	if (!(hw = ieee80211_alloc_hw(sizeof *A, &ops)))
		return -ENOMEM;
	A = hw->priv;
	A->hw = hw;
	A->pdev = pdev;
	sc = &A->sc;
	sc->os = pdev->os;
	sc->drv = A;
	sc->pid = pdev->device;
	sc->regs = rtw_os_bar(pdev->os);
	sc->sc_cap_off = express(pdev->os);
	skb_queue_head_init(&A->got);
	skb_queue_head_init(&A->done);
	skb_queue_head_init(&A->urgent);
	for (int i = 0; i < TIDS; i++)
		skb_queue_head_init(&A->t[i].wait);
	pci_set_drvdata(pdev, hw);
	if (!sc->regs || !sc->sc_cap_off || (ret = dvm_hw_probe(sc))) {
		LOG("the card %04x doesn't let itself be set up\n", pdev->device);
		clean_up();
		return -EIO;
	}
	LOG("card %04x, type %d, antennas %x/%x, ROM %.4s, %02x:%02x:%02x:%02x:%02x:%02x\n", pdev->device, sc->hw_type, sc->txchainmask, sc->rxchainmask,
	    sc->eeprom_domain, sc->myaddr[0], sc->myaddr[1], sc->myaddr[2], sc->myaddr[3], sc->myaddr[4], sc->myaddr[5]);
	for (int q = 0; q < QUEUES; q++) {
		A->edca[q].aifs = usual[q].aifs; A->edca[q].cw_min = usual[q].lo; A->edca[q].cw_max = usual[q].hi; A->edca[q].txop = usual[q].txop;
	}
	if ((ret = bands()))
		goto fail;
	INIT_DELAYED_WORK(&A->tick, tick);
	INIT_DELAYED_WORK(&A->scan_work, scan_step);
	netif_napi_add(NULL, &A->napi, poll);
	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, REPORTS_TX_ACK_STATUS);
	ieee80211_hw_set(hw, HAS_RATE_CONTROL);
	ieee80211_hw_set(hw, CONNECTION_MONITOR);		/* tick() */
	if (sc->sc_flags & IWN_FLAG_HAS_11N)
		ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	hw->queues = 4;
	hw->max_rx_aggregation_subframes = hw->max_tx_aggregation_subframes = 64;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION);
	hw->wiphy->available_antennas_tx = sc->txchainmask;
	hw->wiphy->available_antennas_rx = sc->rxchainmask;
	hw->wiphy->max_scan_ssids = 4;
	hw->wiphy->max_scan_ie_len = 512;
	hw->wiphy->iface_combinations = &combination;
	hw->wiphy->n_iface_combinations = 1;
	hw->wiphy->reg_notifier = world;
	memcpy(hw->wiphy->perm_addr, sc->myaddr, 6);
	strscpy(hw->wiphy->fw_version, sc->fwname, sizeof hw->wiphy->fw_version);
	if ((ret = devm_request_threaded_irq(&pdev->dev, pdev->irq, interrupt, NULL, 0, "dvm", A)))
		goto fail;
	A->irq = true;
	if ((ret = ieee80211_register_hw(hw)))
		goto fail;
	return 0;
fail:	LOG("not set up: %d\n", ret);
	clean_up();
	return ret;
}
static void remove_card(struct pci_dev *pdev)
{
	(void)pdev;
	if (!A)
		return;
	ieee80211_unregister_hw(A->hw);
	op_stop(A->hw, false);
	cancel_delayed_work_sync(&A->tick);
	cancel_delayed_work_sync(&A->scan_work);
	clean_up();
}
static void shutdown_card(struct pci_dev *pdev)
{
	(void)pdev;
	if (A)
		op_stop(A->hw, false);
}

/* the station gives the card up and frees everything it had lent us, without another word: nothing of it may be touched afterwards */
void dvm_given_up(struct ieee80211_hw *hw);
void dvm_given_up(struct ieee80211_hw *hw)
{
	if (!A || hw != A->hw)
		return;
	op_stop(hw, false);
	A->dead = true;
	A->scan.req = NULL;
	A->vif = NULL;
	forget_station();
}

/* ---- what the station asks about the card ---- */
void rtw_watch_start(struct ieee80211_hw *hw);
bool rtw_firmware_silent(struct ieee80211_hw *hw);
bool rtw_firmware_scans(struct ieee80211_hw *hw);
u8 rtw_command_number(struct ieee80211_hw *hw);
bool rtw_address_told(u8 since);
bool rtw_address_speaks(void);
bool rtw_mute(struct ieee80211_hw *hw);
bool rtw_tx_idle(struct ieee80211_hw *hw);
u32 rtw_take_back(struct ieee80211_hw *hw);
void rtw_watch_start(struct ieee80211_hw *hw) { (void)hw; }
bool rtw_firmware_silent(struct ieee80211_hw *hw) { (void)hw; return A && (A->dead || A->sc.gone); }
bool rtw_firmware_scans(struct ieee80211_hw *hw) { return hw->ops->hw_scan != NULL; }
u8 rtw_command_number(struct ieee80211_hw *hw) { (void)hw; return 0; }
bool rtw_address_told(u8 since) { (void)since; return true; }			/* op_set_key() waits for the card's answer */
bool rtw_address_speaks(void) { return true; }
bool rtw_mute(struct ieee80211_hw *hw)
{
	(void)hw;
	A->muted = true;					/* a frame in a ring brings its own key along: it can't go out under another */
	return A->up && there();
}
bool rtw_tx_idle(struct ieee80211_hw *hw)
{
	(void)hw;
	for (int q = 0; q < A->sc.ntxqs && A->up && there(); q++)
		if (q != DVM_CMD_QUEUE && sent_all(q) == 0)
			return false;
	return true;
}
u32 rtw_take_back(struct ieee80211_hw *hw)
{
	u32 n = 0;
	(void)hw;
	if (!A->up || A->busy || !there())
		return 0;
	dvm_look(&A->sc);
	for (int q = 0; q < A->sc.ntxqs; q++)
		if (q != DVM_CMD_QUEUE && sent_all(q) == 1)
			n += give_back(q);
	pump();
	return n;
}

/* ---- the cards ---- */
static const struct pci_device_id cards[] = {
	{ PCI_DEVICE(0x8086, 0x0887) }, { PCI_DEVICE(0x8086, 0x0888) },		/* Centrino Wireless-N 2230 */
	{ PCI_DEVICE(0x8086, 0x088e) }, { PCI_DEVICE(0x8086, 0x088f) },		/* Centrino Advanced-N 6235 */
	{ PCI_DEVICE(0x8086, 0x0894) }, { PCI_DEVICE(0x8086, 0x0895) }, {}	/* Centrino Wireless-N 105 */
};
static const struct pci_driver driver = { .name = "dvm", .id_table = cards, .probe = probe_card, .remove = remove_card, .shutdown = shutdown_card };
extern const struct pci_driver *const dvm_pci_driver_any;
const struct pci_driver *const dvm_pci_driver_any = &driver;
