/*
 * ath9k_drv.c: the driver for Atheros's 802.11n cards of the AR9300 family (AR9485, QCA9565 and relatives): the rings, sending, receiving,
 * scanning, keys, block ack on the sender's side and the regular care of the chip. Below it Atheros's hardware layer (ath9k_hal.h), above
 * it the station all our Wi-Fi drivers share (../rtw89/rtw89_sta.c), which speaks to it through mac80211's interface.
 *
 * Everything here runs under the station's one lock. Frames are copied into buffers that stay mapped for good, both ways: the card gets no
 * address of anything that is ever freed while it runs.
 *
 * Left out of the first version: sharing the antenna with Bluetooth, power save, protection of 802.11b neighbours by CTS.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../rtw89/rtw89_80211.h"
#include "ath9k_hal.h"
#include "ath9k_rate.h"

#define LOG(f, a...) rtw_os_log("ath9k: " f, ##a)

enum {
	BUFS = 272, KEPT = 16,			/* the last KEPT buffers are for management and keys only */
	BUF_SIZE = 2048, RX_SIZE = 4096, CHUNK = 32768, RX_HIGH = 16, RX_LOW = 128, RX_ALL = RX_HIGH + RX_LOW,
	TS_ENTRIES = 512, AGGR_MOST = 32, AGGR_QUEUED = 2, TRIES = 10, TIDS = 17, NO_TID = 16, GROUP_SLOTS = 4, PAIR_SLOT = 4,
	TICK_MS = 100, STUCK_MS = 2000, SILENT_MS = 2000, CAL_MS = 30000, FAULT_MS = 10000,
	SCAN_ACTIVE_MS = 40, SCAN_PASSIVE_MS = 110,
};
enum { FROM_STATION, OWN_NULL, OWN_PROBE, OWN_BAR };

struct buf {
	struct buf *next;
	struct sk_buff *skb;			/* the station's, to be reported; NULL for our own */
	u8 kind, tid, tries, *va;
	bool counted, secret, noack;		/* counted: in the tid's window. secret: encrypted by the card */
	u16 len, air, sn;
	u32 bus, desc_bus;
	void *desc;
};
struct list { struct buf *first, *last; };
struct ppdu { struct buf *first; u8 n; bool aggr; u16 id; struct a9k_choice c; u64 since; };	/* what gets one report. SINCE: when it was queued, or the one before it was done */
struct queue { int hw; struct ppdu p[A9K_FIFO]; u8 head, n, aggrs; struct list pending; u8 turn; int aifs, cw_min, cw_max, txop; };
struct tid {
	struct ieee80211_txq *txq;
	struct list waiting;			/* by sequence number: to be sent again, or taken and not sent yet */
	struct a9k_window w;
	u16 next_sn;
	bool on, more, bar, hold;		/* hold: nothing new until what is under way is through */
	u64 late_ns;				/* when that took too long for a session, last time */
	u8 bar_tries, ac;
};
struct rx_buf { u8 *va; u32 bus; };
struct rx_ring { struct rx_buf b[RX_LOW]; u16 size, depth, head, in; };	/* the card has IN of them from HEAD on */

struct ath9k {
	struct ieee80211_hw *hw;
	struct pci_dev *pdev;
	struct a9k_hal *hal;
	struct a9k_info info;
	struct ieee80211_supported_band band[2];
	struct ieee80211_channel chan[2][40];
	void *dma[64];
	int n_dma;
	struct buf bufs[BUFS], *free;
	u16 n_free, id;
	struct queue q[A9K_QUEUES];
	struct tid t[TIDS];
	struct rx_ring rx[2];			/* high priority, low priority */
	struct napi_struct napi;
	struct delayed_work tick, scan_work;
	struct a9k_rates rates;
	struct ieee80211_vif *vif;
	struct ieee80211_sta *sta;
	struct { u16 freq; bool ht; int ht40; int max_dbm; } home, now;
	struct { u8 key[16], mac[6]; bool on; } keys[PAIR_SLOT + 1];
	u8 bssid[6];
	u16 aid, own_sn;
	bool up, muted, gone, mastered, irq, assoc, all_beacons, short_slot, cal_done, restarting, fatal, look_far, napi_on;
	u8 pumping, again, futile;		/* futile: restarts since a frame was last reported sent */
	u8 faults;				/* faults the chip reported, one restart each; one is forgotten every FAULT_MS */
	u64 fault_ns;
	s8 signal;
	u64 heard_ns, cal_ns;
	u8 nulls;
	struct { struct ieee80211_scan_request *req; u32 at; u8 step; bool abort; } scan;
	struct { u32 resets, lost, rubbish, bad; } count;
	struct list done;			/* their reports to the station wait until the rings are in order */
};
static struct ath9k *A;				/* one card per kext, as the station has it */

/* ---- what the hardware layer asks of us ---- */
uint32_t a9k_os_read32(void *os, unsigned off) { return readl((u8 *)rtw_os_bar(os) + off); }
void a9k_os_write32(void *os, unsigned off, uint32_t v) { writel(v, (u8 *)rtw_os_bar(os) + off); }
void *a9k_os_zalloc(size_t n) { return rtw_kzalloc(n); }
void a9k_os_free(void *p) { kfree(p); }
void a9k_os_vlog(const char *what, const char *f, __builtin_va_list ap)
{
	char s[160];
	if (!A || !A->info.mac_version)
		return;			/* while it looks for the card's calibration it tells every place it tries */
	vsnprintf(s, sizeof s, f, ap);
	rtw_os_log("ath9k: %s%s%s", what ? what : "", what ? ": " : "", s);
}
void ath9k_os_broken(const char *what) { LOG("the hardware layer contradicts itself: %s\n", what); }
void ath9k_os_delay_us(unsigned us) { rtw_os_delay_us(us); }

/* ---- small things ---- */
static u64 ms_since(u64 ns) { return (rtw_os_now_ns() - ns) / 1000000; }
static void put_last(struct list *l, struct buf *b)
{
	b->next = NULL;
	if (l->first)
		l->last->next = b;
	else
		l->first = b;
	l->last = b;
}
static struct buf *take_first(struct list *l)
{
	struct buf *b = l->first;
	if (b)
		l->first = b->next;
	return b;
}
static void put_by_sn(struct tid *t, struct buf *b)
{
	struct buf **at = &t->waiting.first;
	while (*at && a9k_sn_diff(b->sn, (*at)->sn) < 2048)
		at = &(*at)->next;
	b->next = *at;
	*at = b;
	if (!b->next)
		t->waiting.last = b;
}
static u8 ac_of(u16 mac80211_ac) { static const u8 m[4] = { A9K_AC_VO, A9K_AC_VI, A9K_AC_BE, A9K_AC_BK }; return m[mac80211_ac & 3]; }

/* ---- a frame for the card ---- */
static struct buf *buf_get(bool urgent)
{
	struct buf *b = A->free;
	if (!b || (!urgent && A->n_free <= KEPT))
		return NULL;
	A->free = b->next;
	A->n_free--;
	b->next = NULL;
	b->skb = NULL;
	b->kind = FROM_STATION;
	b->tries = 0;
	b->tid = NO_TID;
	b->counted = b->secret = b->noack = false;
	return b;
}
static void buf_put(struct buf *b) { b->next = A->free; A->free = b; A->n_free++; }

/* header, filler up to four bytes, packet number for the cipher, the rest */
static bool fill(struct buf *b, struct sk_buff *skb, struct ieee80211_key_conf *key)
{
	struct ieee80211_hdr *h = (void *)skb->data;
	u16 fc = le16_to_cpu(h->frame_control);
	unsigned hl = ieee80211_hdrlen(h->frame_control), pad = hl & 3, iv = key ? 8 : 0;
	if (skb->len < hl || hl + pad + iv + (skb->len - hl) > BUF_SIZE)
		return false;
	memcpy(b->va, skb->data, hl);
	memset(b->va + hl, 0, pad);
	if (key) {
		u64 pn = (u64)atomic64_inc_return(&key->tx_pn);
		u8 *p = b->va + hl + pad;
		p[0] = (u8)pn; p[1] = (u8)(pn >> 8); p[2] = 0; p[3] = (u8)(0x20 | key->keyidx << 6);
		p[4] = (u8)(pn >> 16); p[5] = (u8)(pn >> 24); p[6] = (u8)(pn >> 32); p[7] = (u8)(pn >> 40);
	}
	memcpy(b->va + hl + pad + iv, skb->data + hl, skb->len - hl);
	b->len = (u16)(skb->len + pad + iv);
	b->air = (u16)(skb->len + iv + (key ? 8 : 0) + 4);
	b->secret = key != NULL;
	b->noack = is_multicast_ether_addr(h->addr1);
	b->sn = IEEE80211_SEQ_TO_SN(le16_to_cpu(h->seq_ctrl));
	if (ieee80211_is_data_qos(h->frame_control) && !b->noack && !(fc & 0x0040))
		b->tid = ieee80211_get_tid(h) & 15;
	return true;
}

/* one of the station's frames is through with, for better or worse: its place in the window goes; the station hears of it in tell() */
static void finish(struct buf *b, bool acked)
{
	if (b->counted) {
		struct tid *t = &A->t[b->tid];
		a9k_window_done(&t->w, b->sn);
		if (!acked && t->on)
			t->bar = true;			/* the access point waits for this one until it is told not to */
	}
	b->tries = acked;
	put_last(&A->done, b);
}
static void tell(void)
{
	struct buf *b;
	while ((b = take_first(&A->done))) {
		struct sk_buff *s = b->skb;
		bool acked = b->tries, noack = b->noack;
		buf_put(b);
		if (s) {
			struct ieee80211_tx_info *i = IEEE80211_SKB_CB(s);
			ieee80211_tx_info_clear_status(i);
			i->flags |= noack ? IEEE80211_TX_STAT_NOACK_TRANSMITTED : acked ? IEEE80211_TX_STAT_ACK : 0;
			ieee80211_tx_status_ni(A->hw, s);
		}
	}
}

/* ---- sending ---- */
static void basic_code(struct a9k_choice *c) { *c = (struct a9k_choice){ { A9K_BASIC, A9K_BASIC, A9K_BASIC, A9K_BASIC }, { 10, 0, 0, 0 } }; }
static struct a9k_rate plain_rate(void)
{
	static const struct a9k_rate one = { 0x1b, .cck = true, .kbps100 = 10 }, six = { 0x0b, .kbps100 = 60 };
	if (A->scan.req || !A->sta)
		return A->now.freq < 5000 ? one : six;
	return A->rates.basic;
}

/* N frames from FIRST on, as one: into the descriptors and to the card. DELIMS only for aggregates */
static void send_ppdu(u8 ac, struct buf *first, u8 n, const struct a9k_choice *c, const u8 *delims, u32 aggr_len)
{
	struct queue *q = &A->q[ac];
	struct ppdu *p = &q->p[(q->head + q->n) % A9K_FIFO];
	struct a9k_series s[4] = { 0 };
	struct a9k_rate plain = plain_rate();
	int i = 0;
	for (int k = 0; k < 4; k++) {
		const struct a9k_rate *r = c->rate[k] == A9K_BASIC ? &plain : a9k_rate_at(&A->rates, c->rate[k]);
		if (!c->tries[k])
			continue;
		s[k] = (struct a9k_series){ .tries = first->noack ? 1 : c->tries[k], .code = r->code, .ht40 = r->ht40, .sgi = r->sgi,
			/* long ones and second attempts ask first: what gets lost is then short */
			.rts = n > 1 && (k || aggr_len > 8000), .us = (u16)a9k_rate_us(r, aggr_len ? aggr_len : first->air) };
	}
	*p = (struct ppdu){ .first = first, .n = n, .aggr = n > 1, .id = ++A->id, .c = *c, .since = rtw_os_now_ns() };
	for (struct buf *b = first; b; b = b->next, i++) {
		struct ieee80211_hdr *h = (void *)b->va;
		struct a9k_frame f = { .buf = b->bus, .buf_len = b->len, .air_len = b->air, .id = p->id, .queue = (u8)q->hw, .type = A9K_FRAME_NORMAL,
			.key = b->secret ? PAIR_SLOT : A9K_NO_KEY, .noack = b->noack, .rts_code = A->sta ? A->rates.rts_code : plain.code };
		if (n > 1) {
			f.place = i == 0 ? A9K_AGGR_FIRST : b->next ? A9K_AGGR_MIDDLE : A9K_AGGR_LAST;
			f.delims = delims[i];
			f.aggr_len = aggr_len;
		}
		if (b->tries)
			h->frame_control |= cpu_to_le16(0x0800);
		a9k_hal_tx_desc(A->hal, b->desc, first->desc, &f, s);
		a9k_hal_tx_link(A->hal, b->desc, b->next ? b->next->desc_bus : 0);
	}
	q->n++;
	q->aggrs += n > 1;
	a9k_hal_tx_put(A->hal, q->hw, first->desc_bus);
}

static bool own_frame(struct sk_buff *skb, u8 kind, u8 ac)
{
	struct buf *b = skb ? buf_get(true) : NULL;
	if (b) {
		struct ieee80211_hdr *h = (void *)skb->data;
		if (kind != OWN_BAR)
			h->seq_ctrl = cpu_to_le16((u16)((A->own_sn++ & 0xfff) << 4));
		if (!fill(b, skb, NULL)) {
			buf_put(b);
			b = NULL;
		} else {
			b->kind = kind;
			b->tid = NO_TID;
			put_last(&A->q[ac].pending, b);
		}
	}
	if (skb)
		kfree_skb(skb);
	return b != NULL;
}

static bool send_bar(u8 tid)
{
	struct tid *t = &A->t[tid];
	struct buf *b = buf_get(true);
	struct a9k_choice c;
	u16 v;
	if (!b)
		return false;
	memset(b->va, 0, 20);
	b->va[0] = 0x84;
	memcpy(b->va + 4, A->bssid, 6);
	memcpy(b->va + 10, A->vif->addr, 6);
	v = (u16)(0x0004 | tid << 12);
	b->va[16] = (u8)v; b->va[17] = (u8)(v >> 8);
	v = (u16)((t->w.open ? t->w.base : t->next_sn) << 4);
	b->va[18] = (u8)v; b->va[19] = (u8)(v >> 8);
	b->len = 20;
	b->air = 24;
	b->kind = OWN_BAR;
	b->tid = tid;
	t->bar = false;
	basic_code(&c);
	send_ppdu(t->ac, b, 1, &c, NULL, 0);
	return true;
}

/* the station's next frame of this tid */
static struct buf *fetch(struct tid *t)
{
	struct ieee80211_tx_info *i;
	struct sk_buff *s;
	struct buf *b;
	while (t->txq && t->more && A->sta && !t->hold) {
		if (t->on && !a9k_window_room(&t->w, t->next_sn))
			return NULL;
		if (!(b = buf_get(false)))
			return NULL;
		if (!(s = ieee80211_tx_dequeue_ni(A->hw, t->txq))) {
			buf_put(b);
			t->more = false;
			return NULL;
		}
		i = IEEE80211_SKB_CB(s);
		/* a frame that asks for a cipher whose key isn't in the card must not go out in clear text */
		if ((i->control.hw_key && !A->keys[PAIR_SLOT].on) ||
		    (!i->control.hw_key && ieee80211_has_protected(((struct ieee80211_hdr *)(void *)s->data)->frame_control)) || !fill(b, s, i->control.hw_key)) {
			buf_put(b);
			ieee80211_free_txskb(A->hw, s);
			continue;
		}
		b->skb = s;
		if (b->tid < NO_TID) {
			struct tid *own = &A->t[b->tid];
			own->next_sn = (b->sn + 1) & 0xfff;
			if (own->on) {
				a9k_window_add(&own->w, b->sn);
				b->counted = true;
			}
		}
		return b;
	}
	return NULL;
}

/* something of this tid into its queue; false: nothing there, or no room */
static bool send_tid(u8 tid)
{
	struct tid *t = &A->t[tid];
	struct queue *q = &A->q[t->ac];
	struct buf *b, *end;
	struct a9k_choice c;
	u8 delims[AGGR_MOST], n = 1;
	u32 len, most;
	if (t->bar && t->on && A->sta)
		return send_bar(tid);
	if (!t->waiting.first && !(b = fetch(t)))
		return false;
	if (!t->waiting.first)
		put_by_sn(t, b);
	if (t->on && q->aggrs >= AGGR_QUEUED)
		return false;				/* more of it comes together meanwhile */
	b = take_first(&t->waiting);
	b->next = NULL;
	if (tid < NO_TID && !t->on && A->sta && A->sta->deflink.ht_cap.ht_supported && t->ac != A9K_AC_VO && ms_since(t->late_ns) >= 1000)
		ieee80211_start_tx_ba_session(A->sta, tid, 0);
	if (!t->on || !b->counted) {
		a9k_rates_pick(&A->rates, false, &c);
		if (b->noack)
			basic_code(&c);
		send_ppdu(t->ac, b, 1, &c, NULL, 0);
		return true;
	}
	a9k_rates_pick(&A->rates, true, &c);
	most = a9k_aggr_most(&A->rates, &c, A->sta->deflink.ht_cap.ampdu_factor);
	delims[0] = a9k_delims(&A->rates, &c, b->air, A->sta->deflink.ht_cap.ampdu_density, b->secret, A->info.rts_delims);
	len = a9k_aggr_part(b->air, delims[0], false);
	for (end = b; n < AGGR_MOST; n++) {
		struct buf *x = t->waiting.first;
		if (!x) {
			if (!(x = fetch(t)))
				break;
			put_by_sn(t, x);
			x = t->waiting.first;
		}
		/* the block ack covers 64 numbers from the first one on */
		if (!x->counted || a9k_sn_diff(x->sn, b->sn) >= 64 || len + a9k_aggr_part(x->air, 0, true) > most)
			break;
		delims[n] = a9k_delims(&A->rates, &c, x->air, A->sta->deflink.ht_cap.ampdu_density, x->secret, false);
		len += a9k_aggr_part(x->air, delims[n], false);
		take_first(&t->waiting);
		x->next = NULL;
		end->next = x;
		end = x;
	}
	if (n == 1) {
		send_ppdu(t->ac, b, 1, &c, NULL, 0);
		return true;
	}
	/* nothing comes behind the last one */
	len -= a9k_aggr_part(end->air, delims[n - 1], false) - a9k_aggr_part(end->air, 0, true);
	delims[n - 1] = 0;
	send_ppdu(t->ac, b, n, &c, delims, len);
	return true;
}

static void pump(void)
{
	if (A->pumping) {
		A->again = 1;
		return;
	}
	A->pumping = 1;
	do {
		A->again = 0;
		for (int ac = A9K_QUEUES - 1; ac >= 0 && A->up && !A->muted && !A->restarting; ac--) {
			struct queue *q = &A->q[ac];
			int idle = 0;
			while (q->n < A9K_FIFO && q->pending.first) {
				struct buf *b = take_first(&q->pending);
				struct a9k_choice c;
				b->next = NULL;
				basic_code(&c);
				send_ppdu((u8)ac, b, 1, &c, NULL, 0);
			}
			while (q->n < A9K_FIFO && idle < TIDS && !A->scan.req) {
				u8 tid = q->turn;
				q->turn = (u8)((q->turn + 1) % TIDS);
				idle = A->t[tid].ac == ac && send_tid(tid) ? 0 : idle + 1;
			}
		}
		tell();
	} while (A->again);
	A->pumping = 0;
}

/* a frame came back without an acknowledgement: again, or enough of it */
static void unanswered(struct buf *b)
{
	struct tid *t = &A->t[b->tid];
	if (b->kind == FROM_STATION && b->counted && t->on && ++b->tries < TRIES)
		put_by_sn(t, b);
	else
		finish(b, false);
}

static void ppdu_done(u8 ac, const struct a9k_tx_report *r)
{
	struct queue *q = &A->q[ac];
	struct ppdu p = q->p[q->head];
	struct buf *b = p.first, *next;
	unsigned acked = 0;
	bool ok = r && r->ok;
	q->head = (q->head + 1) % A9K_FIFO;
	q->n--;
	if (q->n)						/* its turn begins now: eight slow ones in a row take longer than STUCK_MS */
		q->p[q->head].since = rtw_os_now_ns();
	q->aggrs -= p.aggr;
	if (ok && p.aggr && (!r->ba || r->tid != b->tid))
		ok = false;					/* somebody else's block ack */
	for (; b; b = next) {
		bool got = ok && (!p.aggr || a9k_acked(r->seq, r->bitmap, b->sn));
		next = b->next;
		b->next = NULL;
		acked += got;
		if (b->kind == OWN_BAR && !got) {
			struct tid *t = &A->t[b->tid];
			if (t->on && (!r || ++t->bar_tries < 5))	/* (without a report nobody knows) */
				t->bar = true;
			else if (t->on && A->sta)
				ieee80211_stop_tx_ba_session(A->sta, b->tid);
		} else if (b->kind == OWN_BAR)
			A->t[b->tid].bar_tries = 0;
		if (b->kind == OWN_NULL && got) {
			A->heard_ns = rtw_os_now_ns();
			A->nulls = 0;
		}
		if (got || b->noack)
			finish(b, true);
		else
			unanswered(b);
	}
	if (r && !r->underrun && !r->expired)
		a9k_rates_report(&A->rates, &p.c, r->series, r->tries, ok, p.n, acked);
}

static void tx_reports(void)
{
	struct a9k_tx_report r;
	int got, nested = A->pumping;
	A->pumping = 1;						/* the station may ask for more while we count */
	while ((got = a9k_hal_tx_report(A->hal, &r))) {
		int ac, k;
		if (got < 0) {
			A->count.rubbish++;
			continue;
		}
		for (ac = 0; ac < A9K_QUEUES && A->q[ac].hw != r.queue; ac++)
			;
		if (ac == A9K_QUEUES)
			continue;
		for (k = 0; k < A->q[ac].n && A->q[ac].p[(A->q[ac].head + k) % A9K_FIFO].id != r.id; k++)
			;
		if (k == A->q[ac].n)
			continue;				/* of a time before a reset */
		A->futile = 0;
		for (; k; k--) {				/* those before it were sent, their reports got lost */
			A->count.lost++;
			ppdu_done((u8)ac, NULL);
		}
		ppdu_done((u8)ac, &r);
	}
	A->pumping = (u8)nested;
}

/* ---- receiving ---- */
static void rx_frame(struct rx_buf *rb, const struct a9k_rx_report *r)
{
	u8 *d = rb->va + A9K_RX_HEAD;
	struct ieee80211_hdr *h = (void *)d;
	struct ieee80211_rx_status *st;
	struct sk_buff *s;
	unsigned hl, len = r->len;
	bool sealed;
	if (r->bad_crc || r->bad_other || r->more || len < 14 || len > RX_SIZE - A9K_RX_HEAD) {
		A->count.bad++;
		return;
	}
	hl = ieee80211_hdrlen(h->frame_control);
	/* a protected management frame is the station code's to open and to judge, whatever the card says about it */
	sealed = ieee80211_is_mgmt(h->frame_control) && ieee80211_has_protected(h->frame_control);
	if ((r->bad_mic && !sealed) || len < hl + 4) {
		A->count.bad++;
		return;
	}
	if ((hl & 3) && ieee80211_is_data(h->frame_control) && len >= hl + (hl & 3) + 4) {
		memmove(d + (hl & 3), d, hl);			/* the filler behind the header */
		d += hl & 3;
		len -= hl & 3;
		h = (void *)d;
	}
	if (!(s = dev_alloc_skb(len)))
		return;
	memcpy(skb_put(s, len), d, len);
	st = IEEE80211_SKB_RXCB(s);
	memset(st, 0, sizeof *st);
	st->freq = A->now.freq;
	st->band = A->now.freq < 5000 ? NL80211_BAND_2GHZ : NL80211_BAND_5GHZ;
	if (r->rssi != -128)					/* only the last frame of an aggregate has one */
		A->signal = (s8)max(-110, min(0, a9k_hal_noise(A->hal) + r->rssi));
	st->signal = A->signal;
	st->chains = A->info.rx_chains;
	if (r->code & 0x80) {
		st->encoding = RX_ENC_HT;
		st->rate_idx = r->code & 0x7f;
		st->nss = (u8)((r->code >> 3 & 3) + 1);
		st->bw = r->ht40 ? RATE_INFO_BW_40 : RATE_INFO_BW_20;
		st->enc_flags = r->sgi ? RX_ENC_FLAG_SHORT_GI : 0;
	} else {
		static const u8 code[12] = { 0x1b, 0x1a, 0x19, 0x18, 0x0b, 0x0f, 0x0a, 0x0e, 0x09, 0x0d, 0x08, 0x0c };
		u8 c = (r->code & 0x18) == 0x18 ? r->code & ~4 : r->code;
		int i = 0;
		while (i < 11 && code[i] != c)
			i++;
		st->rate_idx = (u8)(st->band == NL80211_BAND_2GHZ ? i : i > 4 ? i - 4 : 0);
		st->nss = 1;
	}
	if (ieee80211_is_data(h->frame_control) && ieee80211_has_protected(h->frame_control) && r->key != 0xff && !r->key_miss)
		st->flag |= RX_FLAG_DECRYPTED;
	if (len >= 20 && ether_addr_equal(h->addr2, A->bssid)) {
		A->heard_ns = rtw_os_now_ns();
		A->nulls = 0;
	}
	ieee80211_rx_napi(A->hw, NULL, s, &A->napi);
}

/* FAR: look at the whole ring for a finished buffer behind one whose report never came (tick), not only at the next */
static int rx_reports(int most, bool far)
{
	int n = 0;
	for (int low = 0; low < 2; low++) {
		struct rx_ring *g = &A->rx[low];
		while (g->in && n < most) {
			struct rx_buf *b = &g->b[g->head];
			struct a9k_rx_report r;
			bool have = a9k_hal_rx_report(A->hal, b->va, b->bus, &r);
			if (!have) {
				/* a buffer whose report never came would stop everything: is a later one done, and this one still not? */
				struct a9k_rx_report next;
				int k, last = far ? g->in : min(g->in, 2);
				for (k = 1; k < last && !a9k_hal_rx_report(A->hal, g->b[(g->head + k) % g->size].va, g->b[(g->head + k) % g->size].bus, &next); k++)
					;
				if (k >= last)
					break;
				have = a9k_hal_rx_report(A->hal, b->va, b->bus, &r);
			}
			if (have)
				rx_frame(b, &r);
			else
				A->count.lost++;
			n++;
			/* used up: to the end, with the next free one for the card */
			memset(b->va, 0, A9K_RX_HEAD);
			g->head = (g->head + 1) % g->size;
			g->in--;
			while (g->in < g->depth) {
				a9k_hal_rx_put(A->hal, low, g->b[(g->head + g->in) % g->size].bus);
				g->in++;
			}
		}
	}
	return n;
}

/* ---- the chip as a whole ---- */
static void hw_queues(void)
{
	for (int ac = 0; ac < A9K_QUEUES; ac++) {
		struct queue *q = &A->q[ac];
		if (!a9k_hal_queue_set(A->hal, q->hw, q->aifs, q->cw_min, q->cw_max, q->txop))
			LOG("queue %d not set\n", ac);
	}
}
static void hw_keys(void)
{
	for (unsigned i = 0; i <= PAIR_SLOT; i++)
		if (A->keys[i].on)
			a9k_hal_key_set(A->hal, i, A->keys[i].key, A->keys[i].mac);
}

/* every frame we have goes back to the station; the card is told nothing: it is quiet, or it is gone */
static void all_back(void)
{
	struct buf *b;
	A->pumping++;
	for (int ac = 0; ac < A9K_QUEUES; ac++) {
		while (A->q[ac].n)
			ppdu_done((u8)ac, NULL);
		while ((b = take_first(&A->q[ac].pending)))
			finish(b, false);
	}
	for (int i = 0; i < TIDS; i++)
		while ((b = take_first(&A->t[i].waiting)))
			finish(b, false);
	A->pumping--;
}

/* nothing moves any more when this returns; what had come in is with the station, what was going out is with us (KEEP) or given up */
static void quiet(bool keep)
{
	bool was = A->restarting;
	A->restarting = true;
	a9k_hal_int_off(A->hal);
	if (!a9k_hal_tx_stop(A->hal, ~0u))
		LOG("sending doesn't stop\n");
	tx_reports();
	A->pumping++;
	for (int ac = 0; ac < A9K_QUEUES; ac++)
		while (A->q[ac].n)
			ppdu_done((u8)ac, NULL);
	A->pumping--;
	if (!keep)
		all_back();
	if (!a9k_hal_rx_stop(A->hal))
		LOG("receiving doesn't stop\n");
	rx_reports(2 * RX_ALL, true);
	A->restarting = was;
}

/* from standing still to running, on the channel in A->now */
static int go(bool only_channel)
{
	int ret = a9k_hal_reset(A->hal, A->now.freq, A->now.ht, A->now.ht40, only_channel);
	if (ret && only_channel)
		ret = a9k_hal_reset(A->hal, A->now.freq, A->now.ht, A->now.ht40, false);
	if (ret) {
		LOG("reset on %u MHz failed: %d\n", A->now.freq, ret);
		return -EIO;
	}
	a9k_hal_power_limit(A->hal, A->now.max_dbm * 2);
	a9k_hal_rx_size(A->hal, RX_SIZE - A9K_RX_HEAD);
	a9k_hal_rx_enable(A->hal);
	for (int low = 0; low < 2; low++) {
		struct rx_ring *g = &A->rx[low];
		for (int i = 0; i < g->size; i++)
			memset(g->b[i].va, 0, A9K_RX_HEAD);
		g->head = g->in = 0;
		for (; g->in < g->depth; g->in++)
			a9k_hal_rx_put(A->hal, low, g->b[g->in].bus);
	}
	if (!A->mastered) {				/* only now does the chip know no address but ours */
		rtw_os_bus_master(A->pdev->os, true);
		A->mastered = true;
	}
	hw_queues();
	hw_keys();
	a9k_hal_bss(A->hal, A->bssid, A->aid);
	a9k_hal_slot(A->hal, A->short_slot || A->now.freq > 5000);
	a9k_hal_rx_filter(A->hal, A->all_beacons || A->scan.req);
	a9k_hal_rx_run(A->hal, A->scan.req != NULL);
	A->cal_done = false;
	a9k_hal_int_on(A->hal);
	return 0;
}
static void gone(const char *why)
{
	if (!A->gone)
		LOG("%s: the card is given up\n", why);
	/* one that is still there has frames to send and buffers to fill: it must not go on with them */
	if (!A->gone && a9k_hal_there(A->hal)) {
		a9k_hal_int_off(A->hal);
		a9k_hal_tx_stop(A->hal, ~0u);
		a9k_hal_rx_stop(A->hal);
		a9k_hal_off(A->hal);
	}
	A->gone = true;
	A->up = false;
}
static void restart(const char *why)
{
	if (!A->up || A->restarting)
		return;
	A->count.resets++;
	LOG("%s: the chip is set up anew (%u)\n", why, A->count.resets);
	quiet(true);
	if (!a9k_hal_there(A->hal) || go(false))
		gone(why);
	pump();
}
static int channel(u16 freq, bool ht, int ht40, int max_dbm)
{
	A->now.freq = freq;
	A->now.ht = ht;
	A->now.ht40 = ht40;
	A->now.max_dbm = max_dbm;
	if (!A->up)
		return 0;
	quiet(true);
	if (go(true)) {
		gone("channel");
		return -EIO;
	}
	return 0;
}
/* throw everything away that isn't on the air yet, and what is as well */
static void drop_all(const char *why)
{
	bool busy = false;
	if (A->up)
		tx_reports();
	for (int ac = 0; ac < A9K_QUEUES; ac++)
		busy |= A->q[ac].n != 0;
	if (busy && A->up) {
		quiet(false);
		if (!A->muted && go(false))
			gone(why);
	} else
		all_back();
	pump();
	tell();
}

static irqreturn_t interrupt(int irq, void *arg)
{
	u32 what;
	(void)irq; (void)arg;
	if (!A || !A->up)
		return IRQ_NONE;
	what = a9k_hal_int_take(A->hal);
	if (!what)
		return IRQ_NONE;
	if (what & A9K_INT_GONE) {
		gone("it answers nothing but ones");
		return IRQ_HANDLED;
	}
	if (what & A9K_INT_FATAL) {
		mod_delayed_work(NULL, &A->tick, 0);
		A->fatal = true;
	}
	/* off until the rings are read; switched on again it says at once what came meanwhile */
	a9k_hal_int_off(A->hal);
	napi_schedule(&A->napi);
	return IRQ_HANDLED;
}
static int poll(struct napi_struct *n, int budget)
{
	int got = 0;
	if (A->up) {
		got = rx_reports(budget, A->look_far);
		A->look_far = false;
		tx_reports();
		pump();
	}
	if (got < budget && napi_complete_done(n, got) && A->up)
		a9k_hal_int_on(A->hal);
	return got;
}

static bool outstanding(void)
{
	for (int ac = 0; ac < A9K_QUEUES; ac++)
		if (A->q[ac].n || A->q[ac].pending.first)
			return true;
	return false;
}

static void null_frame(bool pm)
{
	struct sk_buff *s = ieee80211_nullfunc_get(A->hw, A->vif, -1, false);
	if (s && pm)
		((struct ieee80211_hdr *)(void *)s->data)->frame_control |= cpu_to_le16(IEEE80211_FCTL_PM);
	own_frame(s, OWN_NULL, A9K_AC_VO);
	pump();
}

/* a fault the chip itself reports: set up anew, but not for ever, ten times a second */
static void faulty(const char *why)
{
	u64 ms = ms_since(A->fault_ns);
	A->faults -= (u8)min((u64)A->faults, ms / FAULT_MS);
	if (ms >= FAULT_MS)
		A->fault_ns = rtw_os_now_ns();
	if (++A->faults > 5)
		return gone(why);
	restart(why);
}

static void tick(struct work_struct *w)
{
	(void)w;
	if (!A->up)
		return;
	ieee80211_queue_delayed_work(A->hw, &A->tick, TICK_MS);
	if (!a9k_hal_there(A->hal))
		return gone("no answer");
	if (A->fatal) {
		A->fatal = false;
		return faulty("the chip reports a fatal fault");
	}
	/* a lost interrupt costs a tenth of a second, not the connection */
	A->look_far = true;
	napi_schedule(&A->napi);
	rtw_os_kick();
	tx_reports();
	a9k_rates_update(&A->rates, rtw_os_now_ns() / 1000000);
	for (int ac = 0; ac < A9K_QUEUES; ac++) {
		struct queue *q = &A->q[ac];
		if (!q->n || ms_since(q->p[q->head].since) < STUCK_MS)
			continue;
		if (a9k_hal_tx_pending(A->hal, q->hw)) {
			if (++A->futile > 4)
				return gone("sending stands still whatever we do");
			restart("sending stands still");
			return;
		}
		A->pumping++;
		while (q->n) {
			A->count.lost++;
			ppdu_done((u8)ac, NULL);
		}
		A->pumping--;
	}
	for (int i = 0; i < TIDS; i++)
		A->t[i].more = A->t[i].txq != NULL;
	pump();
	if (A->scan.req)
		return;
	a9k_hal_ani(A->hal);
	if (!A->cal_done || ms_since(A->cal_ns) >= CAL_MS) {
		bool lengthy = A->cal_done, done = false;
		if (!a9k_hal_calibrate(A->hal, lengthy, &done)) {
			A->cal_ns = rtw_os_now_ns();
			faulty("calibration failed");
			return;
		}
		if (done || lengthy) {
			A->cal_done = true;
			A->cal_ns = rtw_os_now_ns();
		}
	}
	if (A->assoc && ms_since(A->heard_ns) >= SILENT_MS) {
		if (A->nulls++ < 5) {
			null_frame(false);
		} else {
			A->nulls = 0;
			A->heard_ns = rtw_os_now_ns();
			ieee80211_beacon_loss(A->vif);
		}
	}
}

/* ---- scanning: the station cuts it into pieces short enough for the access point and holds its own frames meanwhile ---- */
enum { S_LEAVE, S_CHANNEL, S_AGAIN, S_NEXT };
static void probe(void)
{
	struct cfg80211_scan_request *r = &A->scan.req->req;
	struct ieee80211_scan_ies *ie = &A->scan.req->ies;
	int band = A->now.freq < 5000 ? NL80211_BAND_2GHZ : NL80211_BAND_5GHZ;
	for (int i = 0; i < r->n_ssids; i++) {
		size_t extra = ie->len[band] + ie->common_ie_len;
		struct sk_buff *s = ieee80211_probereq_get(A->hw, A->vif->addr, r->ssids[i].ssid, r->ssids[i].ssid_len, extra);
		if (!s)
			return;
		if (ie->len[band])
			memcpy(skb_put(s, (unsigned)ie->len[band]), ie->ies[band], ie->len[band]);
		if (ie->common_ie_len)
			memcpy(skb_put(s, (unsigned)ie->common_ie_len), ie->common_ies, ie->common_ie_len);
		own_frame(s, OWN_PROBE, A9K_AC_VO);
	}
	pump();
}
static void scan_end(bool aborted)
{
	struct cfg80211_scan_info i = { .aborted = aborted };
	A->scan.req = NULL;
	if (A->up && A->home.freq) {
		channel(A->home.freq, A->home.ht, A->home.ht40, A->home.max_dbm);
		if (A->assoc) {
			A->heard_ns = rtw_os_now_ns();
			A->nulls = 0;
			null_frame(false);
		}
	} else if (A->up)
		a9k_hal_rx_filter(A->hal, A->all_beacons);
	ieee80211_scan_completed(A->hw, &i);
	pump();
}
static void scan_step(struct work_struct *w)
{
	struct cfg80211_scan_request *r;
	struct ieee80211_channel *c;
	(void)w;
	if (!A->scan.req)
		return;
	if (!A->up || A->scan.abort)
		return scan_end(true);
	r = &A->scan.req->req;
	if (A->scan.step == S_LEAVE) {
		A->scan.step = S_CHANNEL;
		if (A->assoc) {					/* the access point keeps what it has for us */
			null_frame(true);
			ieee80211_queue_delayed_work(A->hw, &A->scan_work, 10);
			return;
		}
	}
	if (A->scan.step == S_NEXT) {
		A->scan.at++;
		A->scan.step = S_CHANNEL;
	}
	while (A->scan.at < r->n_channels && (r->channels[A->scan.at]->flags & IEEE80211_CHAN_DISABLED))
		A->scan.at++;
	if (A->scan.at >= r->n_channels)
		return scan_end(false);
	c = r->channels[A->scan.at];
	if (A->scan.step == S_CHANNEL && channel((u16)c->center_freq, true, 0, c->max_power))
		return scan_end(true);
	if ((c->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR)) || !r->n_ssids) {
		A->scan.step = S_NEXT;				/* here we only listen */
		ieee80211_queue_delayed_work(A->hw, &A->scan_work, SCAN_PASSIVE_MS);
		return;
	}
	probe();
	A->scan.step = A->scan.step == S_CHANNEL ? S_AGAIN : S_NEXT;
	ieee80211_queue_delayed_work(A->hw, &A->scan_work, SCAN_ACTIVE_MS / 2);
}

/* ---- what the station calls ---- */
static void op_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *control, struct sk_buff *s)
{
	const __le16 fc = ((struct ieee80211_hdr *)(void *)s->data)->frame_control;
	struct ieee80211_key_conf *key = IEEE80211_SKB_CB(s)->control.hw_key;
	struct buf *b = A->up && !A->muted ? buf_get(true) : NULL;
	(void)control;
	if (!b || (key && !A->keys[PAIR_SLOT].on) ||
	    (!key && ieee80211_has_protected(fc) && !ieee80211_is_mgmt(fc)) ||	/* (those come sealed) */
	    !fill(b, s, key)) {
		if (b)
			buf_put(b);
		ieee80211_free_txskb(hw, s);
		return;
	}
	b->skb = s;
	if (b->tid < NO_TID) {
		struct tid *t = &A->t[b->tid];
		t->next_sn = (b->sn + 1) & 0xfff;
		if (t->on && (!t->w.open || a9k_sn_diff(b->sn, t->w.base) < 64)) {
			a9k_window_add(&t->w, b->sn);
			b->counted = true;
		}
	}
	put_last(&A->q[A9K_AC_VO].pending, b);
	pump();
}
static void op_wake(struct ieee80211_hw *hw, struct ieee80211_txq *txq)
{
	u8 tid = txq->tid < NO_TID ? txq->tid : NO_TID;
	(void)hw;
	A->t[tid].txq = txq;
	A->t[tid].ac = ac_of(txq->ac);
	A->t[tid].more = true;
	pump();
}

static int op_start(struct ieee80211_hw *hw)
{
	int ret;
	if (A->gone || !a9k_hal_there(A->hal))
		return -EIO;
	A->muted = false;
	A->up = true;
	A->assoc = false;
	if (!A->now.freq) {
		struct ieee80211_supported_band *b = A->hw->wiphy->bands[NL80211_BAND_2GHZ] ? A->hw->wiphy->bands[NL80211_BAND_2GHZ] : A->hw->wiphy->bands[NL80211_BAND_5GHZ];
		A->now.freq = (u16)b->channels[0].center_freq;
		A->now.ht = true;
		A->now.max_dbm = b->channels[0].max_power;
	}
	A->futile = A->faults = 0;
	napi_enable(&A->napi);
	A->napi_on = true;
	if ((ret = go(false))) {
		A->up = A->napi_on = false;
		napi_disable(&A->napi);
		return ret;
	}
	ieee80211_queue_delayed_work(hw, &A->tick, TICK_MS);
	return 0;
}
static void op_stop(struct ieee80211_hw *hw, bool suspend)
{
	(void)hw; (void)suspend;
	if (A->scan.req) {
		struct cfg80211_scan_info i = { .aborted = true };
		A->scan.req = NULL;
		ieee80211_scan_completed(A->hw, &i);
	}
	if (A->up) {
		quiet(false);
		A->up = false;
		a9k_hal_off(A->hal);
	} else
		all_back();
	tell();
	if (A->napi_on)
		napi_disable(&A->napi);
	A->napi_on = false;
	cancel_delayed_work(&A->tick);
	cancel_delayed_work(&A->scan_work);
	if (A->mastered)
		rtw_os_bus_master(A->pdev->os, false);
	A->mastered = false;
}
static int op_add_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	(void)hw;
	A->vif = vif;
	a9k_hal_mac(A->hal, vif->addr);
	if (!A->up)
		return 0;
	quiet(false);
	return go(false);
}
static void op_remove_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	(void)hw; (void)vif;
	drop_all("interface");
	A->assoc = false;
	A->vif = NULL;
}
static void op_filter(struct ieee80211_hw *hw, unsigned changed, unsigned *flags, u64 mc)
{
	(void)hw; (void)changed; (void)mc;
	*flags &= FIF_ALLMULTI | FIF_BCN_PRBRESP_PROMISC | FIF_CONTROL;
	A->all_beacons = *flags & FIF_BCN_PRBRESP_PROMISC;
	if (A->up)
		a9k_hal_rx_filter(A->hal, A->all_beacons || A->scan.req);
}
static int op_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif, unsigned link, u16 ac, const struct ieee80211_tx_queue_params *p)
{
	struct queue *q = &A->q[ac_of(ac)];
	(void)hw; (void)vif; (void)link;
	q->aifs = p->aifs;
	q->cw_min = p->cw_min;
	q->cw_max = p->cw_max;
	q->txop = p->txop * 32;
	if (A->up && !a9k_hal_queue_set(A->hal, q->hw, q->aifs, q->cw_min, q->cw_max, q->txop))
		return -EIO;
	return 0;
}
static void bss(void)
{
	if (A->up)
		a9k_hal_bss(A->hal, A->bssid, A->aid);
}
static void op_link_info(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *c, u64 changed)
{
	(void)hw; (void)vif;
	if (changed & BSS_CHANGED_BSSID) {
		memset(A->bssid, 0, 6);
		if (c->bssid)
			memcpy(A->bssid, c->bssid, 6);
		bss();
	}
	if (changed & BSS_CHANGED_ERP_SLOT) {
		A->short_slot = c->use_short_slot;
		if (A->up)
			a9k_hal_slot(A->hal, A->short_slot || A->now.freq > 5000);
	}
}
static void op_vif_cfg(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 changed)
{
	(void)hw;
	if (!(changed & BSS_CHANGED_ASSOC))
		return;
	A->assoc = vif->cfg.assoc;
	A->aid = vif->cfg.assoc ? vif->cfg.aid : 0;
	A->heard_ns = rtw_os_now_ns();
	A->nulls = 0;
	bss();
}

static void rates(struct ieee80211_sta *sta)
{
	int band = A->now.freq < 5000 ? NL80211_BAND_2GHZ : NL80211_BAND_5GHZ, shift = band == NL80211_BAND_5GHZ ? 4 : 0;
	u32 legacy = sta->deflink.supp_rates[band] << shift, basic = A->vif ? A->vif->bss_conf.basic_rates << shift : 0;
	const struct ieee80211_sta_ht_cap *h = &sta->deflink.ht_cap;
	bool wide = A->home.ht40 && sta->deflink.bandwidth >= IEEE80211_STA_RX_BW_40;
	u8 mcs[3] = { 0 };
	for (int i = 0; i < 3 && h->ht_supported; i++)
		mcs[i] = i < __builtin_popcount(A->info.tx_chains) ? h->mcs.rx_mask[i] : 0;
	if (!legacy)
		legacy = shift ? 0xff0 : 0xfff;
	if (!basic)
		basic = shift ? 0x150 : 0x00f;
	a9k_rates_init(&A->rates, (u16)legacy, (u16)basic, mcs, wide, wide ? h->cap & IEEE80211_HT_CAP_SGI_40 : (h->cap & IEEE80211_HT_CAP_SGI_20) && A->info.ht20_sgi);
}
static int op_sta_state(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, enum ieee80211_sta_state from, enum ieee80211_sta_state to)
{
	(void)hw; (void)vif; (void)from;
	if (to == IEEE80211_STA_NOTEXIST) {
		drop_all("access point left");
		A->sta = NULL;
		memset(A->t, 0, sizeof A->t);
		for (int i = 0; i < TIDS; i++)
			A->t[i].ac = A9K_AC_BE;
		return 0;
	}
	A->sta = sta;
	if (to == IEEE80211_STA_NONE || to == IEEE80211_STA_ASSOC)
		rates(sta);
	return 0;
}

static int op_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd, struct ieee80211_vif *vif, struct ieee80211_sta *sta, struct ieee80211_key_conf *k)
{
	bool pair = k->flags & IEEE80211_KEY_FLAG_PAIRWISE;
	unsigned slot = pair ? PAIR_SLOT : k->keyidx & 3;
	(void)hw; (void)vif;
	if (k->cipher != WLAN_CIPHER_SUITE_CCMP || k->keylen != 16)
		return -EOPNOTSUPP;
	/* what waits under the old key must not go out under none, or a new one */
	if (pair && A->keys[slot].on)
		drop_all("key");
	if (cmd == DISABLE_KEY) {
		A->keys[slot].on = false;
		memset(A->keys[slot].key, 0, 16);
		if (!A->gone)
			a9k_hal_key_clear(A->hal, slot);
		return 0;
	}
	memcpy(A->keys[slot].key, k->key, 16);
	memcpy(A->keys[slot].mac, pair && sta ? sta->addr : A->bssid, 6);
	if (!pair)
		A->keys[slot].mac[0] |= 1;			/* found by its number, for frames to many */
	if (!a9k_hal_key_set(A->hal, slot, A->keys[slot].key, A->keys[slot].mac))
		return -EIO;
	A->keys[slot].on = true;
	k->hw_key_idx = (u8)slot;
	return 0;
}

/* does the card have frames of this tid, or do some wait to be sent */
static bool under_way(u8 tid)
{
	struct queue *q = &A->q[A->t[tid].ac];
	for (int k = 0; k < q->n; k++)
		if (q->p[(q->head + k) % A9K_FIFO].first->tid == tid)
			return true;
	return A->t[tid].waiting.first != NULL;
}
static int op_ampdu(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_ampdu_params *p)
{
	struct tid *t = &A->t[p->tid & 15];
	struct buf *b;
	(void)hw;
	switch (p->action) {
	case IEEE80211_AMPDU_TX_START:
		/* The request names the next number as the first one of the session and goes out through a faster queue: frames with lower
		 * numbers still under way would come after it, and the access point throws those away */
		t->hold = true;
		for (int i = 0; i < 500 && A->up && under_way(p->tid & 15); i++) {
			rtw_os_sleep_us(1000);
			if (A->up)
				tx_reports();
			pump();
		}
		t->hold = false;
		if (under_way(p->tid & 15)) {		/* a slow link: no request now, asked for again with a later frame */
			t->late_ns = rtw_os_now_ns();
			return -EAGAIN;
		}
		return 0;
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		/* (four places less: the station's own frames with keys count in the same numbers) */
		t->w = (struct a9k_window){ .size = (u16)(p->buf_size > 64 || !p->buf_size ? 60 : p->buf_size > 8 ? p->buf_size - 4 : p->buf_size) };
		t->on = true;
		t->bar = true;			/* frames went out one by one since the request; it needn't wait for any of them */
		t->bar_tries = 0;
		pump();
		return 0;
	case IEEE80211_AMPDU_TX_STOP_CONT:
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		t->on = t->bar = false;
		t->w.open = 0;
		A->pumping++;
		if (p->action != IEEE80211_AMPDU_TX_STOP_CONT)
			while ((b = take_first(&t->waiting)))
				finish(b, false);
		for (b = t->waiting.first; b; b = b->next)
			b->counted = false;
		A->pumping--;
		ieee80211_stop_tx_ba_cb_irqsafe(vif, p->sta->addr, p->tid);
		pump();
		return 0;
	default:
		return 0;
	}
}

static void op_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u32 queues, bool drop)
{
	u64 since = rtw_os_now_ns();
	(void)hw; (void)vif; (void)queues;
	if (drop)
		return drop_all("flush");
	while (A->up && !A->muted && ms_since(since) < 200) {
		bool more = outstanding();
		for (int i = 0; i < TIDS; i++)
			more |= A->t[i].waiting.first != NULL;
		if (!more)
			return;
		rtw_os_sleep_us(1000);
		if (A->up)
			tx_reports();
		pump();
	}
}

static int op_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_scan_request *r)
{
	(void)vif;
	if (!A->up || A->scan.req || outstanding())
		return -EBUSY;
	A->scan.req = r;
	A->scan.at = 0;
	A->scan.step = S_LEAVE;
	A->scan.abort = false;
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

static int home(struct ieee80211_chanctx_conf *c)
{
	const struct cfg80211_chan_def *d = &c->def;
	A->home.freq = (u16)d->chan->center_freq;
	A->home.ht = d->width != NL80211_CHAN_WIDTH_20_NOHT;
	A->home.ht40 = d->width != NL80211_CHAN_WIDTH_40 ? 0 : d->center_freq1 > d->chan->center_freq ? 1 : -1;
	A->home.max_dbm = d->chan->max_power;
	return A->scan.req ? 0 : channel(A->home.freq, A->home.ht, A->home.ht40, A->home.max_dbm);
}
static int op_add_ctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c) { (void)hw; (void)c; return 0; }
static void op_remove_ctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c) { (void)hw; (void)c; }
static void op_change_ctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c, u32 changed)
{
	(void)hw; (void)changed;
	home(c);
	if (A->sta)
		rates(A->sta);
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
	.unassign_vif_chanctx = op_unassign, .sta_statistics = op_statistics,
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
	struct a9k_channel *c = rtw_kzalloc(sizeof *c * 80);
	int n = c ? a9k_hal_channels(A->hal, c, 80) : 0, all = 0;
	for (int b = 0; b < 2; b++) {
		struct ieee80211_supported_band *band = &A->band[b];
		struct ieee80211_sta_ht_cap *h = &band->ht_cap;
		bool wide = false;
		band->band = b ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
		band->channels = A->chan[b];
		band->bitrates = bitrates + (b ? 4 : 0);
		band->n_bitrates = b ? 8 : 12;
		for (int i = 0; i < n; i++) {
			struct ieee80211_channel *x = &A->chan[b][band->n_channels];
			if ((c[i].freq > 5000) != b || band->n_channels == 40)
				continue;
			x->band = band->band;
			x->center_freq = c[i].freq;
			x->hw_value = (u16)(b ? (c[i].freq - 5000) / 5 : c[i].freq == 2484 ? 14 : (c[i].freq - 2407) / 5);
			/* what the card itself says; world() puts it on top of the table's */
			x->max_reg_power = (c[i].max_dbm > 0 ? c[i].max_dbm : 0) | (c[i].passive ? 0x100 : 0) | (c[i].radar ? 0x200 : 0);
			x->max_power = c[i].max_dbm;
			x->flags = (c[i].ht40_up ? 0 : IEEE80211_CHAN_NO_HT40PLUS) | (c[i].ht40_down ? 0 : IEEE80211_CHAN_NO_HT40MINUS);
			wide |= c[i].ht40_up || c[i].ht40_down;
			band->n_channels++;
		}
		if (A->info.ht) {
			h->ht_supported = true;
			h->cap = (u16)((wide ? IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_40 : 0) | (A->info.ht20_sgi ? IEEE80211_HT_CAP_SGI_20 : 0) |
				       (A->info.rx_stbc ? 1 << IEEE80211_HT_CAP_RX_STBC_SHIFT : 0) | (b ? 0 : IEEE80211_HT_CAP_DSSSCCK40));
			h->ampdu_factor = 3;
			h->ampdu_density = 6;
			for (int i = 0; i < __builtin_popcount(A->info.rx_chains) && i < 3; i++)
				h->mcs.rx_mask[i] = 0xff;
			h->mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
		}
		if (band->n_channels)
			A->hw->wiphy->bands[band->band] = band;
		all += band->n_channels;
	}
	kfree(c);
	return all ? 0 : -EIO;
}

/* memory for the card: in pieces of more than a page (a single page may come from above 4 GB whatever one asks for), each looked at */
static u8 *chunk(size_t n, u32 *bus)
{
	u64 at = 0;
	u8 *p;
	if (A->n_dma == ARRAY_SIZE(A->dma) || !(p = rtw_os_dma_alloc(n, &at, &A->dma[A->n_dma])))
		return NULL;
	A->n_dma++;
	if (at + n > 0x100000000ull || (at & 127)) {
		LOG("memory at 0x%llx is out of the card's reach\n", (unsigned long long)at);
		return NULL;
	}
	*bus = (u32)at;
	return p;
}
static bool memory(void)
{
	u32 bus = 0, left = 0;
	u8 *p = NULL;
	for (int i = 0; i < BUFS; i++, p += BUF_SIZE, bus += BUF_SIZE, left -= BUF_SIZE) {
		if (!left && !(left = CHUNK, p = chunk(CHUNK, &bus)))
			return false;
		A->bufs[i].va = p;
		A->bufs[i].bus = bus;
	}
	left = 0;
	for (int i = 0; i < BUFS; i++, p += A9K_DESC_STRIDE, bus += A9K_DESC_STRIDE, left -= A9K_DESC_STRIDE) {
		if (!left && !(left = CHUNK, p = chunk(CHUNK, &bus)))
			return false;
		A->bufs[i].desc = p;
		A->bufs[i].desc_bus = bus;
		buf_put(&A->bufs[i]);
	}
	left = 0;
	for (int i = 0; i < RX_ALL; i++, p += RX_SIZE, bus += RX_SIZE, left -= RX_SIZE) {
		struct rx_ring *g = &A->rx[i >= RX_HIGH];
		if (!left && !(left = CHUNK, p = chunk(CHUNK, &bus)))
			return false;
		g->b[g->size++] = (struct rx_buf){ p, bus };
	}
	for (int low = 0; low < 2; low++)
		A->rx[low].depth = min(A->info.rx_depth[low], A->rx[low].size);
	if (!(p = chunk(CHUNK, &bus)))
		return false;
	a9k_hal_status_ring(A->hal, p, bus, TS_ENTRIES);
	return true;
}

static void clean_up(void)
{
	struct ieee80211_hw *hw = A->hw;
	if (A->mastered || A->hal)
		rtw_os_bus_master(A->pdev->os, false);
	if (A->irq)
		devm_free_irq(&A->pdev->dev, A->pdev->irq, A);
	if (A->hal)
		a9k_hal_detach(A->hal);
	while (A->n_dma)
		rtw_os_dma_free(A->dma[--A->n_dma]);
	A = NULL;
	ieee80211_free_hw(hw);
}

static int probe_card(struct pci_dev *pdev, const struct pci_device_id *id)
{
	static const struct ieee80211_iface_limit limit = { 1, BIT(NL80211_IFTYPE_STATION) };
	static const struct ieee80211_iface_combination combination = { &limit, 1, 1, 1 };
	static const struct { int aifs, lo, hi, txop; } usual[A9K_QUEUES] = { { 3, 15, 1023, 0 }, { 7, 15, 1023, 0 }, { 2, 7, 15, 3008 }, { 2, 3, 7, 1504 } };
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
	A->signal = -95;
	pci_set_drvdata(pdev, hw);
	if ((ret = a9k_hal_attach(&A->hal, pdev->os, pdev->device, &A->info))) {
		LOG("the chip doesn't let itself be set up: %d%s\n", ret, ret == -1003 ? " (no calibration data could be read)" : "");
		A->hal = NULL;
		clean_up();
		return -EIO;
	}
	LOG("AR9300 family, card %04x, chip %x revision %x, chains %x/%x, %02x:%02x:%02x:%02x:%02x:%02x\n", pdev->device, A->info.mac_version, A->info.mac_revision,
	    A->info.tx_chains, A->info.rx_chains, A->info.mac[0], A->info.mac[1], A->info.mac[2], A->info.mac[3], A->info.mac[4], A->info.mac[5]);
	for (int i = 0; i < TIDS; i++)
		A->t[i].ac = A9K_AC_BE;
	for (int ac = 0; ac < A9K_QUEUES; ac++) {
		struct queue *q = &A->q[ac];
		if ((q->hw = a9k_hal_queue(A->hal, ac)) < 0)
			goto no;
		q->aifs = usual[ac].aifs; q->cw_min = usual[ac].lo; q->cw_max = usual[ac].hi; q->txop = usual[ac].txop;
	}
	ret = -ENOMEM;
	if (!memory())
		goto fail;
	if ((ret = bands()))
		goto fail;
	INIT_DELAYED_WORK(&A->tick, tick);
	INIT_DELAYED_WORK(&A->scan_work, scan_step);
	netif_napi_add(NULL, &A->napi, poll);
	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, RX_INCLUDES_FCS);
	ieee80211_hw_set(hw, REPORTS_TX_ACK_STATUS);
	ieee80211_hw_set(hw, HAS_RATE_CONTROL);
	ieee80211_hw_set(hw, CONNECTION_MONITOR);		/* each_second() */
	if (A->info.ht)
		ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	hw->queues = 4;
	hw->max_rx_aggregation_subframes = hw->max_tx_aggregation_subframes = 64;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION);
	hw->wiphy->available_antennas_tx = A->info.tx_chains;
	hw->wiphy->available_antennas_rx = A->info.rx_chains;
	hw->wiphy->max_scan_ssids = 4;
	hw->wiphy->max_scan_ie_len = 512;
	hw->wiphy->iface_combinations = &combination;
	hw->wiphy->n_iface_combinations = 1;
	hw->wiphy->reg_notifier = world;
	memcpy(hw->wiphy->perm_addr, A->info.mac, 6);
	strscpy(hw->wiphy->fw_version, "none", sizeof hw->wiphy->fw_version);
	if ((ret = devm_request_threaded_irq(&pdev->dev, pdev->irq, interrupt, NULL, 0, "ath9k", A)))
		goto fail;
	A->irq = true;
	if ((ret = ieee80211_register_hw(hw)))
		goto fail;
	return 0;
no:	ret = -EIO;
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
void ath9k_given_up(struct ieee80211_hw *hw);
void ath9k_given_up(struct ieee80211_hw *hw)
{
	if (!A || hw != A->hw)
		return;
	op_stop(hw, false);
	A->gone = true;
	A->scan.req = NULL;
	A->sta = NULL;
	A->vif = NULL;
	for (int i = 0; i < TIDS; i++)
		A->t[i].txq = NULL;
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
bool rtw_firmware_silent(struct ieee80211_hw *hw) { (void)hw; return A && A->gone; }	/* it has none; but it can stop answering */
bool rtw_firmware_scans(struct ieee80211_hw *hw) { return hw->ops->hw_scan != NULL; }
u8 rtw_command_number(struct ieee80211_hw *hw) { (void)hw; return 0; }
bool rtw_address_told(u8 since) { (void)since; return true; }			/* a key is a few registers: it counts at once */
bool rtw_address_speaks(void) { return true; }
bool rtw_mute(struct ieee80211_hw *hw)
{
	(void)hw;
	A->muted = true;
	if (A->up)
		a9k_hal_tx_stop(A->hal, ~0u);
	return A->up && a9k_hal_there(A->hal);
}
bool rtw_tx_idle(struct ieee80211_hw *hw)
{
	(void)hw;
	for (int ac = 0; ac < A9K_QUEUES && A->up; ac++)
		if (a9k_hal_tx_pending(A->hal, A->q[ac].hw))
			return false;
	return true;
}
u32 rtw_take_back(struct ieee80211_hw *hw)
{
	u32 n = 0;
	(void)hw;
	if (!A->up)
		return 0;
	tx_reports();
	A->pumping++;
	for (int ac = 0; ac < A9K_QUEUES; ac++)
		while (A->q[ac].n && !a9k_hal_tx_pending(A->hal, A->q[ac].hw)) {
			n += A->q[ac].p[A->q[ac].head].n;
			ppdu_done((u8)ac, NULL);
		}
	A->pumping--;
	pump();
	return n;
}

/* ---- the cards ---- */
static const struct pci_device_id cards[] = {
	{ PCI_DEVICE(0x168c, 0x0030) }, { PCI_DEVICE(0x168c, 0x0032) }, { PCI_DEVICE(0x168c, 0x0033) },
	{ PCI_DEVICE(0x168c, 0x0034) }, { PCI_DEVICE(0x168c, 0x0036) }, { PCI_DEVICE(0x168c, 0x0037) }, {}
};
static const struct pci_driver driver = { .name = "ath9k", .id_table = cards, .probe = probe_card, .remove = remove_card, .shutdown = shutdown_card };
extern const struct pci_driver *const ath9k_pci_driver_any;
const struct pci_driver *const ath9k_pci_driver_any = &driver;
