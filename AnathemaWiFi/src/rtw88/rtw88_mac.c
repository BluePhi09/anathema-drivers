/*
 * rtw88_mac.c: between the station code (../rtw89/rtw89_sta.c, compiled a second time for this backend) and Realtek's rtw88, which is
 * written for older calls: one channel instead of channel contexts, a station that is added once it is associated, queues that are
 * stopped per access category, CCMP headers made by the host, and a scan the host runs channel by channel where the firmware can't.
 * Only the station code's types in here (RTW88_EXTRA_C): what needs Realtek's is in rtw88_card.c.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW88_EXTRA_C
#error compile this one with -DRTW88_EXTRA_C
#endif

#define OURS BIT(31)			/* in a packet's flags: made here, the station code doesn't count it */
#define DWELL_PROBE 60			/* ms on a channel: an answer to a probe request comes within some 20 */
#define DWELL_LISTEN 110		/* a beacon comes every 102.4 */
#define ALL_AC (BIT(IEEE80211_NUM_ACS) - 1)

static struct {
	const struct rtw88_mac_ops *ops;	/* Realtek's */
	struct ieee80211_hw *hw;
	struct ieee80211_sta *added;		/* the station while Realtek's code knows it; its drv_priv is empty before */
	u32 stopped, wake;			/* bits of access categories */
	struct work_struct wake_work;
	struct ieee80211_scan_request *req; struct ieee80211_vif *scan_vif; u32 scan_at; bool scanning;
	struct wiphy_delayed_work scan; struct cfg80211_chan_def home;
} M;

/* ---- the lock Realtek's code holds while it sleeps ---- */
void mutex_lock(struct rtw88_mutex *m)
{
	void *me = rtw_os_self();
	WARN_ON(m->owner == me);
	while (m->owner)
		rtw_os_wait(m, 100 * NSEC_PER_MSEC);
	m->owner = me;
}
void mutex_unlock(struct rtw88_mutex *m) { m->owner = NULL; rtw_os_wake(m); }

/* ---- frames ---- */
/* The card encrypts and makes the MIC, but the CCMP header with the packet number has to be there (802.11-2024, 12.5.2.2) */
static bool ccmp_header(struct sk_buff *s)
{
	struct ieee80211_key_conf *k = IEEE80211_SKB_CB(s)->control.hw_key;
	unsigned int h;
	u64 pn;
	u8 *p;
	if (!k || k->cipher != WLAN_CIPHER_SUITE_CCMP || !(k->flags & IEEE80211_KEY_FLAG_GENERATE_IV))
		return true;
	if (WARN_ON(skb_headroom(s) < M.hw->extra_tx_headroom + 8))	/* the station code leaves 32 */
		return false;
	h = ieee80211_get_hdrlen_from_skb(s);
	p = skb_push(s, 8);
	memmove(p, p + 8, h);
	p += h;
	pn = atomic64_inc_return(&k->tx_pn);
	p[0] = (u8)pn;
	p[1] = (u8)(pn >> 8);
	p[2] = 0;
	p[3] = (u8)(0x20 | k->keyidx << 6);
	for (int i = 4; i < 8; i++)
		p[i] = (u8)(pn >> 8 * (i - 2));
	return true;
}

void rtw88_tx_status(struct ieee80211_hw *hw, struct sk_buff *s)
{
	if (IEEE80211_SKB_CB(s)->flags & OURS)
		kfree_skb(s);
	else
		ieee80211_tx_status_ni(hw, s);
}
void rtw88_free_txskb(struct ieee80211_hw *hw, struct sk_buff *s)
{
	if (IEEE80211_SKB_CB(s)->flags & OURS)
		kfree_skb(s);
	else
		ieee80211_free_txskb(hw, s);
}

struct sk_buff *ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *q)
{
	struct sk_buff *s;
	while (!(M.stopped & BIT(q->ac)) && (s = ieee80211_tx_dequeue_ni(hw, q))) {
		if (ccmp_header(s))
			return s;
		ieee80211_free_txskb(hw, s);
	}
	return NULL;
}

void ieee80211_stop_queue(struct ieee80211_hw *hw, int ac)
{
	(void)hw;
	M.stopped |= BIT(ac);
	M.wake &= ~BIT(ac);
}

/* Not at once: rtw_pci_tx_isr() clears its own note that the ring is full AFTER this call. Frames sent from in here could fill
 * the ring again, that note would be lost, and nobody would wake the queue any more */
void ieee80211_wake_queue(struct ieee80211_hw *hw, int ac)
{
	(void)hw;
	M.wake |= BIT(ac);
	schedule_work(&M.wake_work);
}

static void wake_worker(struct work_struct *w)
{
	u32 acs = M.wake;
	(void)w;
	M.wake = 0;
	M.stopped &= ~acs;
	for (unsigned i = 0; M.added && i < IEEE80211_NUM_TIDS; i++) {
		struct ieee80211_txq *q = M.added->txq[i];
		if (q && (acs & BIT(q->ac)) && !skb_queue_empty(&q->q))
			M.ops->wake_tx_queue(M.hw, q);
	}
}

static void op_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *c, struct sk_buff *s)
{
	struct ieee80211_tx_control known = { M.added };		/* (NULL: Realtek's code takes the interface's numbers) */
	(void)c;
	if (ccmp_header(s))
		M.ops->tx(hw, &known, s);
	else
		rtw88_free_txskb(hw, s);
}
static void op_wake_tx_queue(struct ieee80211_hw *hw, struct ieee80211_txq *q)
{
	if (M.added && q->sta == M.added)
		M.ops->wake_tx_queue(hw, q);
}

/* ---- the station ---- */
struct ieee80211_sta *rtw88_station(void) { return M.added; }

void rtw88_station_lost(void) { M.added = NULL; }

static int op_sta_state(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, enum ieee80211_sta_state from,
    enum ieee80211_sta_state to)
{
	if (from == IEEE80211_STA_NOTEXIST && to > from) {
		struct ieee80211_prep_tx_info i = { 0 };
		M.ops->mgd_prepare_tx(hw, vif, &i);
	}
	if (to >= IEEE80211_STA_ASSOC && !M.added) {
		int ret = M.ops->sta_add(hw, vif, sta);			/* its rates and widths are known only now */
		if (ret)
			return ret;
		M.added = sta;
	} else if (to < IEEE80211_STA_ASSOC && M.added) {
		M.ops->sta_remove(hw, vif, sta);
		M.added = NULL;
	}
	return 0;
}

static void op_vif_cfg_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 changed)
{
	if ((changed & BSS_CHANGED_ASSOC) && vif->cfg.assoc)
		changed |= BSS_CHANGED_BEACON_INT;
	M.ops->bss_info_changed(hw, vif, &vif->bss_conf, changed);
}
static void op_link_info_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *c, u64 changed)
{
	M.ops->bss_info_changed(hw, vif, c, changed);
}

/* ---- the channel ---- */
static int tune(const struct cfg80211_chan_def *d)
{
	M.hw->conf.chandef = *d;
	return M.ops->config(M.hw, -1, IEEE80211_CONF_CHANGE_CHANNEL);
}
static int op_add_chanctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c) { (void)hw; (void)c; return 0; }
static void op_remove_chanctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c) { (void)hw; (void)c; }
static void op_change_chanctx(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *c, u32 changed)
{ (void)hw; if (changed & IEEE80211_CHANCTX_CHANGE_WIDTH) tune(&c->def); }
static int op_assign_chanctx(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *b, struct ieee80211_chanctx_conf *c)
{ (void)hw; (void)vif; (void)b; return tune(&c->def); }
static void op_unassign_chanctx(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *b, struct ieee80211_chanctx_conf *c)
{ (void)hw; (void)vif; (void)b; (void)c; }		/* it stays there until the next network or scan */

static struct cfg80211_chan_def narrow(struct ieee80211_channel *c)
{
	return (struct cfg80211_chan_def){ .chan = c, .width = NL80211_CHAN_WIDTH_20_NOHT, .center_freq1 = c->center_freq };
}

/* ---- a scan without the firmware's help ---- */
static void send_ours(struct sk_buff *s)
{
	struct ieee80211_tx_control c = { M.added };
	struct ieee80211_tx_info *i;
	if (!s)
		return;
	i = IEEE80211_SKB_CB(s);
	memset(i, 0, sizeof *i);
	i->flags = OURS;
	i->control.vif = M.scan_vif;
	i->band = (u8)M.hw->conf.chandef.chan->band;
	M.ops->tx(M.hw, &c, s);
}

/* the access point keeps our frames while we are away (802.11-2024, 11.2.3.2: the power management bit) */
static void tell_away(bool away)
{
	struct sk_buff *s;
	if (!M.added || !M.scan_vif->cfg.assoc)
		return;
	if ((s = ieee80211_nullfunc_get(M.hw, M.scan_vif, -1, M.added->wme)) && away)
		((struct ieee80211_hdr *)(void *)s->data)->frame_control |= IEEE80211_FCTL_PM;
	send_ours(s);
	M.ops->flush(M.hw, M.scan_vif, ALL_AC, false);
}

static void probe(const struct ieee80211_scan_request *r, const struct ieee80211_channel *c)
{
	for (int i = 0; i < r->req.n_ssids; i++) {
		struct sk_buff *s = ieee80211_probereq_get(M.hw, M.scan_vif->addr, r->req.ssids[i].ssid, r->req.ssids[i].ssid_len, r->ies.len[c->band]);
		if (s && r->ies.len[c->band])
			skb_put_data(s, r->ies.ies[c->band], (unsigned int)r->ies.len[c->band]);
		send_ours(s);
	}
}

static void scan_end(bool aborted)
{
	struct cfg80211_scan_info info = { .aborted = aborted };
	if (!M.req)
		return;
	M.req = NULL;
	wiphy_delayed_work_cancel(M.hw->wiphy, &M.scan);
	if (M.scanning) {
		tune(&M.home);
		M.ops->sw_scan_complete(M.hw, M.scan_vif);
		tell_away(false);
		M.scanning = false;
	}
	ieee80211_scan_completed(M.hw, &info);
}

/* with the wiphy mutex, as everything that calls scan_end() */
static void scan_worker(struct wiphy *w, struct wiphy_work *x)
{
	const struct ieee80211_scan_request *r = M.req;
	struct cfg80211_chan_def d;
	bool ask;
	(void)x;
	if (!r)
		return;
	if (!M.scanning) {
		M.home = M.hw->conf.chandef;
		tell_away(true);
		M.ops->sw_scan_start(M.hw, M.scan_vif, M.scan_vif->addr);
		M.scanning = true;
	}
	if (M.scan_at >= r->req.n_channels) {
		scan_end(false);
		return;
	}
	d = narrow(r->req.channels[M.scan_at++]);
	ask = r->req.n_ssids && !(d.chan->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR));
	if (tune(&d)) {
		scan_end(true);
		return;
	}
	if (ask)
		probe(r, d.chan);
	wiphy_delayed_work_queue(w, &M.scan, ask ? DWELL_PROBE : DWELL_LISTEN);
}

static int op_hw_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_scan_request *r)
{
	int ret = M.ops->hw_scan(hw, vif, r);
	if (ret != 1)
		return ret;
	if (M.req)
		return -EBUSY;
	M.req = r;
	M.scan_vif = vif;
	M.scan_at = 0;
	wiphy_delayed_work_queue(hw->wiphy, &M.scan, 0);
	return 0;
}
static void op_cancel_hw_scan(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	if (M.req)
		scan_end(true);
	else
		M.ops->cancel_hw_scan(hw, vif);
}

/* ---- on and off ---- */
static void forget(void)
{
	rtw_work_cancel(&M.wake_work, false);
	rtw_work_cancel(&M.scan.work.w, false);
	M.stopped = M.wake = 0;
	M.added = NULL;
	M.req = NULL;
	M.scanning = false;
}
static int op_start(struct ieee80211_hw *hw)
{
	int ret;
	forget();
	for (int b = 0; b < 2 && !hw->conf.chandef.chan; b++)
		if (hw->wiphy->bands[b] && hw->wiphy->bands[b]->n_channels)
			hw->conf.chandef = narrow(&hw->wiphy->bands[b]->channels[0]);
	if (!hw->conf.chandef.chan)
		return -EINVAL;
	/* (mac80211 sets the channel after every start as well) */
	return (ret = M.ops->start(hw)) ? ret : tune(&hw->conf.chandef);
}
static void op_stop(struct ieee80211_hw *hw, bool suspend) { M.ops->stop(hw, suspend); forget(); }

struct ieee80211_hw *rtw88_alloc_hw(size_t priv, const struct rtw88_mac_ops *ops)
{
	static struct ieee80211_ops mine;
	memset(&M, 0, sizeof M);
	M.ops = ops;
	INIT_WORK(&M.wake_work, wake_worker);
	wiphy_delayed_work_init(&M.scan, scan_worker);
	mine = (struct ieee80211_ops){
		.tx = op_tx, .wake_tx_queue = op_wake_tx_queue, .start = op_start, .stop = op_stop, .config = ops->config,
		.add_interface = ops->add_interface, .remove_interface = ops->remove_interface, .configure_filter = ops->configure_filter,
		.vif_cfg_changed = op_vif_cfg_changed, .link_info_changed = op_link_info_changed, .conf_tx = ops->conf_tx,
		.sta_state = op_sta_state, .set_key = ops->set_key, .ampdu_action = ops->ampdu_action, .sta_statistics = ops->sta_statistics,
		.flush = ops->flush, .set_rts_threshold = ops->set_rts_threshold, .hw_scan = op_hw_scan, .cancel_hw_scan = op_cancel_hw_scan,
		.add_chanctx = op_add_chanctx, .remove_chanctx = op_remove_chanctx, .change_chanctx = op_change_chanctx,
		.assign_vif_chanctx = op_assign_chanctx, .unassign_vif_chanctx = op_unassign_chanctx,
	};
	return M.hw = ieee80211_alloc_hw(priv, &mine);
}
