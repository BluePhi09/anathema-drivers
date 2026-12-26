/*
 * ath10k_mac.c: between the station code (../rtw89/rtw89_sta.c, compiled again for this backend) and ath10k, which is written for the older
 * bss_info_changed(), for queues that are stopped per interface, and for received frames whose CCMP header and MIC the card may keep.
 * Only the station code's types in here (ATH10K_EXTRA_C): what needs ath10k's is in ath10k_card.c.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ATH10K_EXTRA_C
#error compile this one with -DATH10K_EXTRA_C
#endif
#include "ath10k_card.h"

#define CCMP_HDR 8
#define MIC 8
#define AMSDU_MAX 11454			/* 802.11-2024, table 9-34: no A-MSDU is longer */

static struct {
	const struct ath10k_mac_ops *ops;	/* ath10k's */
	struct ieee80211_hw *hw;
	struct ieee80211_sta *sta;		/* while ath10k knows it */
	struct ieee80211_chanctx_conf *ctx;
	struct work_struct wake_work;
	bool wake;
	struct sk_buff_head part;		/* what came so far of an A-MSDU */
	bool said_no_pn;
	struct ath10k_mac_count n;
} M;

const struct ath10k_mac_count *ath10k_mac_counts(void) { return &M.n; }

/* ---- received frames ---- */
static void refuse(struct sk_buff *s) { M.n.refused++; kfree_skb(s); }

static void give_up_parts(void)
{
	if (skb_queue_empty(&M.part))
		return;
	M.n.torn++;
	skb_queue_purge(&M.part);
}

/* what the card checked and cut off: the station code trims 8 bytes of every protected frame and looks at RX_FLAG_DECRYPTED, not at them */
static bool add_tail(struct sk_buff *s)
{
	u32 f = IEEE80211_SKB_RXCB(s)->flag;
	if (!(f & RX_FLAG_DECRYPTED) || !(f & RX_FLAG_MIC_STRIPPED))
		return true;
	if (skb_tailroom(s) < MIC)
		return false;
	memset(skb_put(s, MIC), 0, MIC);
	return true;
}

/*
 * The card takes A-MSDUs apart and gives every part a header of its own, all with one packet number and one sequence number: the station
 * code would take the second for a repetition. So the parts become one A-MSDU again. Its own test then sees the first part's addresses as
 * they were on the air (a frame made into an A-MSDU by changing one unprotected bit starts with aa:aa:03, and all of it is dropped).
 */
static struct sk_buff *whole(void)
{
	struct sk_buff *first = skb_peek(&M.part), *p, *out;
	struct ieee80211_hdr *h = (void *)first->data;
	bool prot = ieee80211_has_protected(h->frame_control);
	u32 hl = ieee80211_hdrlen(h->frame_control), front = hl + (prot ? CCMP_HDR : 0), len = front + MIC;

	if (!ieee80211_is_data_qos(h->frame_control) || first->len < front || (prot && !(IEEE80211_SKB_RXCB(first)->flag & RX_FLAG_DECRYPTED)))
		return NULL;
	if (prot && first->data[hl + 3] >> 6)		/* A-MSDUs come with the pairwise key, number 0, whatever the parts' addresses are */
		return NULL;
	skb_queue_walk(&M.part, p) {
		struct ieee80211_hdr *q = (void *)p->data;
		if (p->len < front || q->frame_control != h->frame_control || q->seq_ctrl != h->seq_ctrl || !ether_addr_equal(q->addr2, h->addr2) ||
		    memcmp(p->data + hl, first->data + hl, front - hl))
			return NULL;
		len += ALIGN(14 + p->len - front, 4);
	}
	if (len > AMSDU_MAX + front + MIC || !(out = dev_alloc_skb(len)))
		return NULL;
	memcpy(out->cb, first->cb, sizeof(struct ieee80211_rx_status));
	skb_put_data(out, first->data, front);
	h = (void *)out->data;
	if (M.sta)
		memcpy(h->addr1, M.sta->vif->addr, 6);	/* (without a station nobody wants the frame) */
	memcpy(h->addr3, h->addr2, 6);
	out->data[24] |= 0x80;				/* QoS control: A-MSDU */
	skb_queue_walk(&M.part, p) {
		struct ieee80211_hdr *q = (void *)p->data;
		u32 n = p->len - front, pad = ALIGN(14 + n, 4) - 14 - n;
		u8 *at = skb_put(out, 14);
		memcpy(at, q->addr1, 6);
		memcpy(at + 6, q->addr3, 6);
		at[12] = (u8)(n >> 8);
		at[13] = (u8)n;
		skb_put_data(out, p->data + front, n);
		if (pad)
			memset(skb_put(out, pad), 0, pad);
	}
	IEEE80211_SKB_RXCB(out)->flag &= ~(u32)(RX_FLAG_AMSDU_MORE | RX_FLAG_ALLOW_SAME_PN);
	return out;
}

void ath10k_rx(struct ieee80211_hw *hw, struct ieee80211_sta *sta, struct sk_buff *s, struct napi_struct *n)
{
	struct ieee80211_hdr *h = (void *)s->data;
	u32 f = IEEE80211_SKB_RXCB(s)->flag, hl;
	(void)sta;
	if (f & RX_FLAG_ONLY_MONITOR) {			/* the firmware sends the same frame by the other way as well */
		kfree_skb(s);
		return;
	}
	if (s->len < 24 || s->len < (hl = ieee80211_hdrlen(h->frame_control))) {
		refuse(s);
		return;
	}
	if (!ieee80211_is_data(h->frame_control)) {
		ieee80211_rx_napi(hw, NULL, s, n);
		return;
	}
	if (ieee80211_has_protected(h->frame_control)) {
		const u8 *iv = s->data + hl;
		if (s->len < hl + CCMP_HDR) {
			refuse(s);
			return;
		}
		/* A group key's frame can hold a part addressed to us alone, and ath10k writes that address over the frame's own: with the
		 * group key's packet number it would shut out what comes after it with the pairwise key, which always is number 0 */
		if (!(h->addr1[0] & 1) && iv[3] >> 6) {
			refuse(s);
			return;
		}
		/* zeros, or something else in its place: a CCMP header always has the bit 0x20 [12.5.2.2], and LLC, which follows, has not */
		if ((f & RX_FLAG_DECRYPTED) && (!(iv[3] & 0x20) || !(iv[0] | iv[1] | iv[4] | iv[5] | iv[6] | iv[7]))) {
			if (!M.said_no_pn)
				rtw_os_log("ath10k: a decrypted frame without a packet number: such frames are dropped\n");
			M.said_no_pn = true;
			refuse(s);
			return;
		}
	}
	if (!(f & RX_FLAG_ALLOW_SAME_PN))
		give_up_parts();			/* a new frame: the rest of the last one never came */
	else if (skb_queue_empty(&M.part)) {
		refuse(s);				/* a part without its beginning */
		return;
	}
	if ((f & RX_FLAG_AMSDU_MORE) || !skb_queue_empty(&M.part)) {
		struct sk_buff *all;
		__skb_queue_tail(&M.part, s);
		if (f & RX_FLAG_AMSDU_MORE)
			return;
		all = whole();
		if (!all) {
			give_up_parts();
			return;
		}
		skb_queue_purge(&M.part);
		M.n.amsdu++;
		s = all;
	}
	if (!add_tail(s)) {
		refuse(s);
		return;
	}
	ieee80211_rx_napi(hw, NULL, s, n);
}

/* ---- frames to send ---- */
void ieee80211_tx_status_ext(struct ieee80211_hw *hw, struct ieee80211_tx_status *st)
{
	if (st->skb)
		ieee80211_tx_status_ni(hw, st->skb);
}

/* one interface, so its queue and the one for other channels stand still together */
void ieee80211_stop_queue(struct ieee80211_hw *hw, int q)
{
	(void)q;
	M.wake = false;
	ieee80211_stop_queues(hw);
}
/* not at once: ath10k calls this in the middle of its own work and with its locks, and the station code would send from in here */
void ieee80211_wake_queue(struct ieee80211_hw *hw, int q)
{
	(void)hw;
	if (q == M.hw->offchannel_tx_hw_queue)
		return;					/* the interface's comes right with it */
	M.wake = true;
	schedule_work(&M.wake_work);
}
static void wake_worker(struct work_struct *w)
{
	(void)w;
	if (!M.wake)
		return;
	M.wake = false;
	ieee80211_wake_queues(M.hw);
}

static void op_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *c, struct sk_buff *s)
{
	struct ieee80211_tx_control known = { M.sta };
	(void)c;
	M.ops->tx(hw, &known, s);
}
/* mac80211 puts the queue on its list before it wakes the driver, and ath10k takes from that list */
static void op_wake_tx_queue(struct ieee80211_hw *hw, struct ieee80211_txq *q)
{
	ieee80211_schedule_txq(hw, q);
	if (M.sta && q->sta == M.sta)
		M.ops->wake_tx_queue(hw, q);
}

/* the firmware answers the access point itself and puts the frames in order (it says so: WMI_SERVICE_RX_FULL_REORDER) */
void ieee80211_start_rx_ba_session_offl(struct ieee80211_vif *v, const u8 *addr, u16 tid) { (void)v; (void)addr; (void)tid; M.n.rx_sessions++; }
void ieee80211_stop_rx_ba_session_offl(struct ieee80211_vif *v, const u8 *addr, u16 tid) { (void)v; (void)addr; (void)tid; }

/* ---- the station ---- */
struct ieee80211_sta *ath10k_station(void) { return M.sta; }
void ath10k_station_lost(void)
{
	M.sta = NULL;
	M.ctx = NULL;
	M.wake = false;
	give_up_parts();
}
void ieee80211_hw_restart_disconnect(struct ieee80211_vif *v) { (void)v; }	/* the station joins anew after every restart */

static int op_sta_state(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, enum ieee80211_sta_state from,
    enum ieee80211_sta_state to)
{
	int ret = M.ops->sta_state(hw, vif, sta, from, to);
	if (from == IEEE80211_STA_NOTEXIST && !ret)
		M.sta = sta;
	if (to == IEEE80211_STA_NOTEXIST) {
		M.sta = NULL;
		give_up_parts();
	}
	return ret;
}

static void bss(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *c, u64 changed)
{
	changed &= ~(u64)BSS_CHANGED_PS;			/* no power saving yet */
	if (changed)
		M.ops->bss_info_changed(hw, vif, c, changed);
}
static void op_vif_cfg_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 changed)
{
	if ((changed & BSS_CHANGED_ASSOC) && vif->cfg.assoc) {
		ath10k_network_told(&vif->bss_conf);
		changed |= BSS_CHANGED_BEACON_INT | BSS_CHANGED_BEACON_INFO | BSS_CHANGED_BASIC_RATES | BSS_CHANGED_ERP_CTS_PROT | BSS_CHANGED_ERP_PREAMBLE;
	}
	bss(hw, vif, &vif->bss_conf, changed);
}
static void op_link_info_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *c, u64 changed) { bss(hw, vif, c, changed); }

/* ---- the channel: ath10k counts the contexts through ath10k_contexts(), and on adding it wants only those from before ---- */
static int op_add_chanctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c)
{
	int ret = M.ops->add_chanctx(hw, c);
	if (!ret)
		M.ctx = c;
	return ret;
}
static void op_remove_chanctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c)
{
	M.ctx = NULL;
	M.ops->remove_chanctx(hw, c);
}
void ath10k_contexts(struct ieee80211_hw *hw, void (*f)(struct ieee80211_hw *, struct ieee80211_chanctx_conf *, void *), void *arg)
{
	if (M.ctx)
		f(hw, M.ctx, arg);
}

/* ---- on and off ---- */
static void forget(void)
{
	rtw_work_cancel(&M.wake_work, false);
	ath10k_station_lost();
}
static int op_start(struct ieee80211_hw *hw)
{
	int ret;
	forget();
	ath10k_before_start(hw);
	ret = M.ops->start(hw);
	return ret ? ret : ath10k_started(hw);
}
static void op_stop(struct ieee80211_hw *hw, bool suspend) { M.ops->stop(hw, suspend); forget(); }

struct ieee80211_hw *ath10k_alloc_hw(size_t priv, const struct ath10k_mac_ops *ops)
{
	static struct ieee80211_ops mine;
	memset(&M, 0, sizeof M);
	M.ops = ops;
	skb_queue_head_init(&M.part);
	INIT_WORK(&M.wake_work, wake_worker);
	mine = (struct ieee80211_ops){
		.tx = op_tx, .wake_tx_queue = op_wake_tx_queue, .start = op_start, .stop = op_stop, .config = ops->config,
		.add_interface = ops->add_interface, .remove_interface = ops->remove_interface, .configure_filter = ops->configure_filter,
		.vif_cfg_changed = op_vif_cfg_changed, .link_info_changed = op_link_info_changed, .conf_tx = ops->conf_tx,
		.sta_state = op_sta_state, .set_key = ops->set_key, .ampdu_action = ops->ampdu_action, .sta_statistics = ops->sta_statistics,
		.flush = ops->flush, .set_rts_threshold = ops->set_rts_threshold, .hw_scan = ops->hw_scan, .cancel_hw_scan = ops->cancel_hw_scan,
		.add_chanctx = op_add_chanctx, .remove_chanctx = op_remove_chanctx, .change_chanctx = ops->change_chanctx,
		.assign_vif_chanctx = ops->assign_vif_chanctx, .unassign_vif_chanctx = ops->unassign_vif_chanctx,
	};
	return M.hw = ieee80211_alloc_hw(priv, &mine);
}
