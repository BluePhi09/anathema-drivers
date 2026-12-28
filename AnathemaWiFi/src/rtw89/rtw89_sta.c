/*
 * rtw89_sta.c: the wireless stack rtw89 expects around it, for exactly one thing: a station with one access point. It calls
 * the driver's struct ieee80211_ops in the order the driver relies on and has the ieee80211_* functions the driver calls.
 * From IEEE 802.11-2024 (clauses in brackets), from the way rtw89 uses each name, and our other backends.
 *
 * The rule of this file: nothing goes on the air outside this project's world table (../world/world_channels.h).
 *  - ieee80211_register_hw() writes the table into the driver's channel list before anything can transmit;
 *  - a scan asks for channels of the table only, and listening-only channels are scanned by a request without any probe;
 *  - a join is refused unless every 20 MHz piece of its channel is in the table, and it needs a beacon heard there;
 *  - a frame is handed to the driver only while the card is on such a joined channel (tx_allowed());
 *  - while joined, a scan begins only when every frame has left the card, and nothing is handed to it until the scan is back
 *    (scan_pass()): the card tells that it leaves its channel after the fact, too late to hold back what it has already.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "rtw89_80211.h"
#include "rtw89_sta.h"
#include "../wpa/ccmp_replay.h"
#include "../wpa/replay_row.h"
#include "../mlme/reorder.h"
#include "../mlme/tx_meter.h"
#include "../wpa/pmf.h"
#include "../crypto/ccmp.h"
#include "../world/world_channels.h"

#define NTIDS 8				/* TIDs 8 to 15 need a traffic agreement [10.2], which nobody asks for */
#define REORDER ANX_REORDER_MAX		/* the largest block ack window an HE station may offer */
#define QUEUE_MAX 512			/* frames waiting for the driver */
#define CARD_MAX 1024			/* more than the driver's rings hold */
#define SEEN_MAX 256			/* networks remembered; a block of flats has more than 100 */
void rtw_want_start(bool want); void rtw_watch_start(struct ieee80211_hw *hw); bool rtw_firmware_silent(struct ieee80211_hw *hw); bool rtw_firmware_scans(struct ieee80211_hw *hw);	/* rtw89_watch.c */
u8 rtw_command_number(struct ieee80211_hw *hw); bool rtw_address_told(u8 since); bool rtw_address_speaks(void); bool rtw_mute(struct ieee80211_hw *hw); bool rtw_tx_idle(struct ieee80211_hw *hw); u32 rtw_take_back(struct ieee80211_hw *hw);	/* the same */
#ifndef rtw_given_up			/* the other drivers have their own */
void rtw_given_up(struct ieee80211_hw *hw, struct ieee80211_sta *sta);		/* the same */
#endif

enum { BA_NONE, BA_WANTED, BA_ASKED, BA_ON, BA_STOPPING, BA_NEVER };
struct rx_ba { struct anx_reorder r; struct sk_buff *slot[REORDER]; u64 pn[REORDER]; u16 bar; bool bar_on; u8 behind; };	/* BAR: see bar() */
struct mlme { struct sk_buff_head q; struct wiphy_work work; };

static struct sta_ctx {
	struct rtw_sta_events ev; void *evctx;
	struct pci_dev pdev; const struct pci_driver *drv;
	struct ieee80211_hw *hw; size_t priv_size; bool registered, started, joined, authorized, assoc, dead;
	struct ieee80211_vif *vif; struct ieee80211_sta *sta; struct ieee80211_chanctx_conf *ctx;
	enum ieee80211_sta_state state;
	u8 zero_mac[8];
	/* transmission */
	struct list_head sched[IEEE80211_NUM_ACS]; u16 round[IEEE80211_NUM_ACS], txq_round[NTIDS + 1];
	bool stopped, was_full; u32 queued; u16 seq_tid[NTIDS], seq_other;
	struct { u8 state, token, tries; u64 asked, late; } tx_ba[NTIDS]; struct wiphy_delayed_work ba_work;
	bool older_first;					/* older_out() */
	/* keys */
	struct ieee80211_key_conf *ptk, *gtk[4];
	bool secure, keyless;				/* had a pairwise key since it joined; it is gone or going: no data frame is sent */
	struct anx_ccmp_replay rx_ptk, rx_gtk[4];
	/* protected management frames (../wpa/pmf.h): judged here, before anybody acts on them. What there is to say goes out in sa_worker() */
	struct anx_pmf pmf; struct wiphy_delayed_work sa_work;
	struct { bool reply, ask; u8 reply_body[4], ask_body[4]; } sa;
	/* reception */
	struct rx_ba rx_ba[NTIDS]; struct wiphy_delayed_work reorder_work; u16 last_sc[NTIDS + 1];
	struct mlme mlme;
	/* scan */
	struct ieee80211_scan_request *scan; struct cfg80211_ssid scan_ssid; u8 scan_ies[2][160];
	struct { struct ieee80211_channel *ch; bool probe; } todo[64]; u32 ntodo, todo_at, scan_tries, pieces;	/* channels of this scan, and the next */
	bool scanning, scan_abort, hold; struct wiphy_delayed_work scan_work;
	u32 in_flight; struct sk_buff_head held;		/* frames the driver has; those that wait for the end of a hold */
	struct anx_tx_meter meter; bool capped;			/* how many of them it may have; more are waiting for that */
	bool changing;						/* a new pairwise key: what waits here goes out under that one */
	struct { u32 done, still, idle; } look;			/* look_after() */
	struct { u32 n, still, idle; } wait;		/* settle() */
	struct { bool heard; u32 quiet; } ap;		/* listen_for_ap() */
	u64 silent_at; struct anx_replay_row row; bool numbers_lost;	/* replay_row.h */
	bool want_start;
	/* what the last beacons said about narrow resource units (cfg80211_bss_iter) */
	struct seen { u8 bssid[6]; u16 freq; u8 ext[2 + 16]; u8 ext_len; u64 at; } seen[SEEN_MAX]; u32 nseen;
	struct rtw_sta_state st; bool rfkill;
} S;

/* ---- the world table ---- */
#define FREE(c, p) { c, 0, p },
#define LISTEN(c, p) { c, IEEE80211_CHAN_NO_IR, p },
#define RADAR(c, p) { c, IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR, p },
static const struct { u8 ch, flags, dbm; } world[] = { ANX_WORLD_CHANNELS(FREE, LISTEN, RADAR) };

static int world_find(int ch)
{
	for (unsigned i = 0; i < ARRAY_SIZE(world); i++)
		if (world[i].ch == ch)
			return (int)i;
	return -1;
}

int rtw_sta_channel_rule(int ch)
{
	int i = world_find(ch);
	return i < 0 ? 0 : world[i].flags ? 1 : 2;
}

static void world_apply(struct wiphy *w)
{
	for (int b = 0; b < NUM_NL80211_BANDS; b++)
		for (int i = 0; w->bands[b] && i < w->bands[b]->n_channels; i++) {
			struct ieee80211_channel *c = &w->bands[b]->channels[i];
			int e = b == NL80211_BAND_2GHZ || b == NL80211_BAND_5GHZ ? world_find(c->hw_value) : -1;
			c->flags &= IEEE80211_CHAN_NO_HT40PLUS | IEEE80211_CHAN_NO_HT40MINUS;
			c->flags |= e < 0 ? IEEE80211_CHAN_DISABLED : world[e].flags;
			c->max_power = c->max_reg_power = e < 0 ? 0 : world[e].dbm;
		}
}

/* the channel with this centre if it may be used */
static struct ieee80211_channel *channel_at(u32 mhz)
{
	for (int b = 0; b <= NL80211_BAND_5GHZ; b++)
		for (int i = 0; S.hw->wiphy->bands[b] && i < S.hw->wiphy->bands[b]->n_channels; i++) {
			struct ieee80211_channel *c = &S.hw->wiphy->bands[b]->channels[i];
			if (c->center_freq == mhz)
				return c->flags & IEEE80211_CHAN_DISABLED || world_find(c->hw_value) < 0 ? NULL : c;
		}
	return NULL;
}

static bool range_allowed(u32 center, u32 mhz)
{
	for (u32 f = center - mhz / 2 + 10; f < center + mhz / 2; f += 20)
		if (!channel_at(f))
			return false;
	return true;
}

static u32 width_mhz(enum nl80211_chan_width w)
{
	return w == NL80211_CHAN_WIDTH_160 ? 160 : w == NL80211_CHAN_WIDTH_80 ? 80 : w == NL80211_CHAN_WIDTH_40 ? 40 : 20;
}

static bool tx_allowed(void)
{
	return S.started && S.joined && S.ctx && !S.dead && range_allowed(S.ctx->def.center_freq1, width_mhz(S.ctx->def.width));
}

/* ---- numbers of the standard ---- */
int ieee80211_channel_to_frequency(int ch, enum nl80211_band band)
{
	if (ch <= 0)
		return 0;
	switch (band) {
	case NL80211_BAND_2GHZ: return ch == 14 ? 2484 : ch < 14 ? 2407 + 5 * ch : 0;
	case NL80211_BAND_5GHZ: return ch >= 182 && ch <= 196 ? 4000 + 5 * ch : 5000 + 5 * ch;
	case NL80211_BAND_6GHZ: return ch == 2 ? 5935 : ch <= 233 ? 5950 + 5 * ch : 0;
	default: return 0;
	}
}

int ieee80211_frequency_to_channel(int f)
{
	if (f == 2484)
		return 14;
	if (f < 2484)
		return (f - 2407) / 5;
	if (f >= 4910 && f <= 4980)
		return (f - 4000) / 5;
	if (f < 5925)
		return (f - 5000) / 5;
	return f == 5935 ? 2 : (f - 5950) / 5;
}

unsigned int ieee80211_hdrlen(__le16 fc)
{
	if (ieee80211_is_data(fc))
		return 24 + (ieee80211_has_a4(fc) ? 6 : 0) + (ieee80211_is_data_qos(fc) ? (fc & IEEE80211_FCTL_ORDER ? 6 : 2) : 0);
	if ((fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_CTL)
		return (fc & 0x00e0) == 0x00c0 ? 10 : 16;	/* CTS and Ack have one address */
	return ieee80211_is_mgmt(fc) && (fc & IEEE80211_FCTL_ORDER) ? 28 : 24;
}

const struct element *cfg80211_find_elem(u8 id, const u8 *ies, int len)
{
	const struct element *e;
	for_each_element_id(e, id, ies, len)
		return e;
	return NULL;
}

/* an element of the 255 kind, by its extension number; DATA behind it */
static const u8 *find_ext(u8 ext, const u8 *ies, int len, unsigned *n)
{
	const struct element *e;
	for_each_element_id(e, 255, ies, len)
		if (e->datalen >= 1 && e->data[0] == ext) {
			*n = e->datalen - 1u;
			return e->data + 1;
		}
	return NULL;
}

int cfg80211_get_ies_channel_number(const u8 *ies, size_t n, enum nl80211_band band)
{
	const struct element *e = NULL;
	if (band == NL80211_BAND_2GHZ && (e = cfg80211_find_elem(WLAN_EID_DS_PARAMS, ies, (int)n)) && e->datalen == 1)
		return e->data[0];
	e = cfg80211_find_elem(61, ies, (int)n);		/* HT Operation */
	return band != NL80211_BAND_6GHZ && e && e->datalen >= 22 ? e->data[0] : -1;
}

void cfg80211_chandef_create(struct cfg80211_chan_def *d, struct ieee80211_channel *c, enum nl80211_channel_type t)
{
	memset(d, 0, sizeof *d);
	d->chan = c;
	d->center_freq1 = c->center_freq;
	d->width = t == NL80211_CHAN_NO_HT ? NL80211_CHAN_WIDTH_20_NOHT : t == NL80211_CHAN_HT20 ? NL80211_CHAN_WIDTH_20 : NL80211_CHAN_WIDTH_40;
	if (t == NL80211_CHAN_HT40PLUS)
		d->center_freq1 += 10;
	else if (t == NL80211_CHAN_HT40MINUS)
		d->center_freq1 -= 10;
}

/* data bits per symbol = subcarriers x bits x code rate x streams, over the symbol's length [19.5, 21.5, 27.5] */
u32 cfg80211_calculate_bitrate(struct rate_info *r)
{
	static const u8 per12[] = { 6, 12, 18, 24, 36, 48, 54, 60, 72, 80, 90, 100 };	/* bits per subcarrier, in twelfths */
	static const u16 ru[] = { 24, 48, 102, 234, 468, 980, 1960 };
	u32 nsd, ns, mcs = r->mcs, nss = r->nss ? r->nss : 1;
	if (r->flags & RATE_INFO_FLAGS_HE_MCS) {
		nsd = r->bw == RATE_INFO_BW_160 ? 1960 : r->bw == RATE_INFO_BW_80 ? 980 : r->bw == RATE_INFO_BW_40 ? 468 : 234;
		if (r->bw == RATE_INFO_BW_HE_RU)
			nsd = ru[min_t(u32, r->he_ru_alloc, 6)];
		ns = r->he_gi == NL80211_RATE_INFO_HE_GI_3_2 ? 16000 : r->he_gi == NL80211_RATE_INFO_HE_GI_1_6 ? 14400 : 13600;
	} else if (r->flags & (RATE_INFO_FLAGS_MCS | RATE_INFO_FLAGS_VHT_MCS)) {
		if (r->flags & RATE_INFO_FLAGS_MCS) {
			nss = mcs / 8 + 1;
			mcs %= 8;
		}
		nsd = r->bw == RATE_INFO_BW_160 ? 468 : r->bw == RATE_INFO_BW_80 ? 234 : r->bw == RATE_INFO_BW_40 ? 108 : 52;
		ns = r->flags & RATE_INFO_FLAGS_SHORT_GI ? 3600 : 4000;
	} else {
		return r->legacy;
	}
	if (mcs >= ARRAY_SIZE(per12))
		return 0;
	return (u32)((u64)nsd * nss * per12[mcs] * 10000 / 12 / ns / (r->he_dcm && (r->flags & RATE_INFO_FLAGS_HE_MCS) ? 2 : 1));
}

/* ---- the device ---- */
struct ieee80211_hw *ieee80211_alloc_hw(size_t priv, const struct ieee80211_ops *ops)
{
	struct ieee80211_hw *hw = kzalloc_obj(*hw);
	if (!hw)
		return NULL;
	hw->wiphy = kzalloc_obj(*hw->wiphy);
	hw->priv = rtw_kzalloc(priv);
	if (!hw->wiphy || !hw->priv) {
		kfree(hw->wiphy);
		kfree(hw->priv);
		kfree(hw);
		return NULL;
	}
	S.priv_size = priv;
	hw->wiphy->hw = hw;
	hw->wiphy->rts_threshold = ~0U;
	hw->ops = ops;
	rtw_wiphy = hw->wiphy;
	S.hw = hw;
	/* here, not when it registers: a driver that starts its firmware before that may already ask for frames */
	for (int i = 0; i < IEEE80211_NUM_ACS; i++)
		INIT_LIST_HEAD(&S.sched[i]);
	return hw;
}

void ieee80211_free_hw(struct ieee80211_hw *hw)
{
	if (S.hw == hw)
		S.hw = NULL;
	rtw_wiphy = NULL;
	rtw_works_forget(hw->priv, S.priv_size);
	kfree(hw->priv);
	kfree(hw->wiphy);
	kfree(hw);
}

static void ba_worker(struct wiphy *w, struct wiphy_work *x);
static void sa_worker(struct wiphy *w, struct wiphy_work *x);
static void reorder_timeout(struct wiphy *w, struct wiphy_work *x);
static void mlme_worker(struct wiphy *w, struct wiphy_work *x);
static void scan_worker(struct wiphy *w, struct wiphy_work *x);

/* A card whose memory is blank or damaged names no address of one station (all ones, all zeros, a group's): with it a network is
 * joined, but answers never arrive or go to everybody. It gets a made-up one, always the same on this machine (without a name of the
 * machine: until the kext is loaded again) */
static void station_address(u8 *a)
{
	static u8 made_up[6];
	if (!is_multicast_ether_addr(a) && !is_zero_ether_addr(a))
		return;
	if (is_zero_ether_addr(made_up)) {
		u32 r[2] = { get_random_u32(), get_random_u32() };
		if (!rtw_os_machine(made_up, 6))
			memcpy(made_up, r, 6);
		made_up[0] = (u8)((made_up[0] & 0xfc) | 2);	/* one station's, given locally */
	}
	rtw_os_log("AnathemaWiFi: the card's own address is unusable (%02x:%02x:%02x:%02x:%02x:%02x), it gets a made-up one\n",
	    a[0], a[1], a[2], a[3], a[4], a[5]);
	memcpy(a, made_up, 6);
}

int ieee80211_register_hw(struct ieee80211_hw *hw)
{
	struct regulatory_request r = { { '0', '0' }, NL80211_REGDOM_SET_BY_CORE };
	if (!rtw_firmware_scans(hw) || !(hw->ops->add_chanctx ? hw->ops->assign_vif_chanctx != NULL : hw->ops->config != NULL)) {
		rtw_os_log(RTW_LOG_NAME ": this firmware can't scan by itself: too old for this driver\n");
		return -EOPNOTSUPP;
	}
	station_address(hw->wiphy->perm_addr);
	world_apply(hw->wiphy);
	skb_queue_head_init(&S.mlme.q);
	wiphy_work_init(&S.mlme.work, mlme_worker);
	skb_queue_head_init(&S.held);
	wiphy_delayed_work_init(&S.scan_work, scan_worker);
	wiphy_delayed_work_init(&S.ba_work, ba_worker);
	wiphy_delayed_work_init(&S.sa_work, sa_worker);
	wiphy_delayed_work_init(&S.reorder_work, reorder_timeout);
	/* the driver's own policies only ever take channels away; power follows its worldwide table */
	if (hw->wiphy->reg_notifier)
		hw->wiphy->reg_notifier(hw->wiphy, &r);
	S.registered = true;
	return 0;
}

void ieee80211_unregister_hw(struct ieee80211_hw *hw)
{
	(void)hw;
	S.registered = false;
	rtw_work_cancel(&S.mlme.work.w, true);
	rtw_work_cancel(&S.scan_work.work.w, true);
	rtw_work_cancel(&S.ba_work.work.w, true);
	rtw_work_cancel(&S.sa_work.work.w, true);
	rtw_work_cancel(&S.reorder_work.work.w, true);
	skb_queue_purge(&S.mlme.q);
	skb_queue_purge(&S.held);
}

void ieee80211_restart_hw(struct ieee80211_hw *hw)
{
	(void)hw;
	S.dead = true;
	if (S.ev.fatal)
		S.ev.fatal(S.evctx);
}

void wiphy_rfkill_set_hw_state(struct wiphy *w, bool blocked)
{
	(void)w;
	if (S.rfkill != blocked && S.ev.radio_switch)
		S.ev.radio_switch(S.evctx, blocked);
	S.rfkill = blocked;
}

/* ---- who there is ---- */
struct ieee80211_sta *rtw_first_sta(struct ieee80211_hw *hw)
{
	(void)hw;
	return S.sta && S.state >= IEEE80211_STA_NONE ? S.sta : NULL;
}

struct ieee80211_sta *ieee80211_find_sta(struct ieee80211_vif *v, const u8 *addr)
{
	struct ieee80211_sta *s = rtw_first_sta(S.hw);
	(void)v;
	return s && ether_addr_equal(s->addr, addr) ? s : NULL;
}

void ieee80211_iterate_stations_atomic(struct ieee80211_hw *hw, void (*f)(void *, struct ieee80211_sta *), void *arg)
{
	struct ieee80211_sta *s = rtw_first_sta(hw);
	if (s)
		f(arg, s);
}

void ieee80211_iterate_active_interfaces_atomic(struct ieee80211_hw *hw, u32 fl, void (*fn)(void *, u8 *, struct ieee80211_vif *), void *arg)
{
	(void)hw; (void)fl;
	if (S.vif && S.started)
		fn(arg, S.vif->addr, S.vif);
}

void ieee80211_iter_keys_rcu(struct ieee80211_hw *hw, struct ieee80211_vif *vif, void (*it)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, struct ieee80211_key_conf *, void *), void *arg)
{
	(void)vif;
	if (S.ptk)
		it(hw, S.vif, S.sta, S.ptk, arg);
	for (int i = 0; i < 4; i++)
		if (S.gtk[i])
			it(hw, S.vif, NULL, S.gtk[i], arg);
}

void cfg80211_bss_iter(struct wiphy *w, struct cfg80211_chan_def *d, void (*it)(struct wiphy *, struct cfg80211_bss *, void *), void *arg)
{
	u64 mem[(sizeof(struct cfg80211_bss_ies) + 18 + 7) / 8];
	struct cfg80211_bss_ies *ies = (void *)mem;
	for (u32 i = 0; i < min_t(u32, S.nseen, SEEN_MAX); i++) {
		struct cfg80211_bss b = { .channel = channel_at(S.seen[i].freq), .ies = ies };
		u32 half = width_mhz(d->width) / 2;
		if (!b.channel || S.seen[i].freq < d->center_freq1 - half || S.seen[i].freq > d->center_freq1 + half)
			continue;
		memset(mem, 0, sizeof mem);
		ies->len = S.seen[i].ext_len;
		memcpy(ies->data, S.seen[i].ext, S.seen[i].ext_len);
		memcpy(b.bssid, S.seen[i].bssid, 6);
		it(w, &b, arg);
	}
}

/* ---- frames the driver asks for ---- */
static struct sk_buff *new_frame(unsigned n)
{
	struct sk_buff *s = dev_alloc_skb(S.hw->extra_tx_headroom + 32 + n);
	if (s)
		skb_reserve(s, S.hw->extra_tx_headroom + 32);
	return s;
}

static struct ieee80211_hdr_3addr *put_hdr(struct sk_buff *s, u16 fc, const u8 *a1, const u8 *a2, const u8 *a3)
{
	struct ieee80211_hdr_3addr *h = skb_put_zero(s, sizeof *h);
	h->frame_control = fc;
	ether_addr_copy(h->addr1, a1);
	ether_addr_copy(h->addr2, a2);
	ether_addr_copy(h->addr3, a3);
	return h;
}

struct sk_buff *ieee80211_probereq_get(struct ieee80211_hw *hw, const u8 *src, const u8 *ssid, size_t ssid_len, size_t tailroom)
{
	static const u8 all[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	struct sk_buff *s = new_frame((unsigned)(24 + 2 + ssid_len + tailroom + 512));
	(void)hw;
	if (!s || ssid_len > IEEE80211_MAX_SSID_LEN) {
		kfree_skb(s);
		return NULL;
	}
	put_hdr(s, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ, all, src, all);
	*(u8 *)skb_put(s, 1) = WLAN_EID_SSID;
	*(u8 *)skb_put(s, 1) = (u8)ssid_len;
	if (ssid_len)
		skb_put_data(s, ssid, ssid_len);
	return s;
}

struct sk_buff *ieee80211_nullfunc_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif, int link, bool qos)
{
	struct sk_buff *s = new_frame(26);
	(void)hw; (void)link;
	if (!s)
		return NULL;
	put_hdr(s, IEEE80211_FTYPE_DATA | IEEE80211_FCTL_TODS | (qos ? IEEE80211_STYPE_QOS_NULLFUNC : IEEE80211_STYPE_NULLFUNC),
	    vif->bss_conf.bssid, vif->addr, vif->bss_conf.bssid);
	if (qos) {
		u16 *q = skb_put_zero(s, 2);
		*q = 7;
		s->priority = 7;
	}
	return s;
}

struct sk_buff *ieee80211_pspoll_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct sk_buff *s = new_frame(16);
	u8 *p;
	(void)hw;
	if (!s)
		return NULL;
	p = skb_put_zero(s, 16);
	put_unaligned_le16(0x00a4, p);
	put_unaligned_le16(vif->cfg.aid | 0xc000, p + 2);
	ether_addr_copy(p + 4, vif->bss_conf.bssid);
	ether_addr_copy(p + 10, vif->addr);
	return s;
}

/* ---- transmission ---- */
static u8 tid_ac(u8 tid)
{
	static const u8 ac[8] = { IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_BK, IEEE80211_AC_BE,
		IEEE80211_AC_VI, IEEE80211_AC_VI, IEEE80211_AC_VO, IEEE80211_AC_VO };
	return ac[tid & 7];
}

static u16 *rounds(struct ieee80211_txq *q) { return &S.txq_round[q->sta ? q->tid : NTIDS]; }

void ieee80211_schedule_txq(struct ieee80211_hw *hw, struct ieee80211_txq *q)
{
	(void)hw;
	if (q->scheduled || skb_queue_empty(&q->q))
		return;
	q->scheduled = true;
	list_add_tail(&q->sched, &S.sched[q->ac]);
}

void ieee80211_txq_schedule_start(struct ieee80211_hw *hw, u8 ac) { (void)hw; S.round[ac]++; }

/* every queue comes once per round, else a driver that gives one back at once would never finish */
struct ieee80211_txq *ieee80211_next_txq(struct ieee80211_hw *hw, u8 ac)
{
	struct ieee80211_txq *q;
	(void)hw;
	if (S.stopped || S.hold || list_empty(&S.sched[ac]))
		return NULL;
	q = list_first_entry(&S.sched[ac], struct ieee80211_txq, sched);
	if (*rounds(q) == S.round[ac])
		return NULL;
	*rounds(q) = S.round[ac];
	list_del(&q->sched);
	q->scheduled = false;
	return q;
}

void ieee80211_return_txq(struct ieee80211_hw *hw, struct ieee80211_txq *q, bool force)
{
	(void)hw;
	if (q->scheduled || (!force && skb_queue_empty(&q->q)))
		return;
	q->scheduled = true;
	list_add_tail(&q->sched, &S.sched[q->ac]);
}

void ieee80211_txq_get_depth(struct ieee80211_txq *q, unsigned long *frames, unsigned long *bytes)
{
	struct sk_buff *s;
	if (frames)
		*frames = q->q.qlen;
	if (bytes) {
		*bytes = 0;
		skb_queue_walk(&q->q, s)
			*bytes += s->len;
	}
}

static void set_seq(struct sk_buff *s)
{
	struct ieee80211_hdr *h = (void *)s->data;
	u16 *n = ieee80211_is_data_qos(h->frame_control) && !(h->addr1[0] & 1) ? &S.seq_tid[ieee80211_get_tid(h) & 7] : &S.seq_other;
	h->seq_ctrl = (u16)(*n << 4);
	*n = (*n + 1) & IEEE80211_SN_MASK;
}

static void set_cb(struct sk_buff *s, struct ieee80211_key_conf *key)
{
	struct ieee80211_tx_info *i = IEEE80211_SKB_CB(s);
	struct ieee80211_hdr *h = (void *)s->data;
	i->control.vif = S.vif;
	i->control.hw_key = key;
	i->band = (u8)S.ctx->def.chan->band;
	i->hw_queue = tid_ac((u8)s->priority);
	if (key)
		h->frame_control |= IEEE80211_FCTL_PROTECTED;	/* the card itself appends the MIC ... */
	if (key && key->flags & IEEE80211_KEY_FLAG_GENERATE_IV) {	/* ... but the 8852A leaves the CCMP header to us (802.11, 12.5.3.2) */
		unsigned n = ieee80211_hdrlen(h->frame_control);
		u64 pn = (u64)atomic64_inc_return(&key->tx_pn);
		u8 *c = skb_push(s, 8);
		memmove(c, c + 8, n);
		c += n;
		c[0] = (u8)pn; c[1] = (u8)(pn >> 8); c[2] = 0; c[3] = (u8)(0x20 | key->keyidx << 6);
		for (int k = 4; k < 8; k++)
			c[k] = (u8)(pn >> 8 * (k - 2));
	}
}

static u64 now_ms(void) { return rtw_os_now_ns() / NSEC_PER_MSEC; }
static void one_more(void)
{
	if (!S.in_flight++)
		anx_tx_meter_begin(&S.meter, now_ms());
}

struct sk_buff *ieee80211_tx_dequeue_ni(struct ieee80211_hw *hw, struct ieee80211_txq *q)
{
	struct sk_buff *s;
	(void)hw;
	if (S.stopped || S.hold || S.keyless || S.changing || S.older_first || !tx_allowed())
		return NULL;
	if (S.in_flight >= S.meter.limit) {
		S.capped = true;				/* one_done() goes on */
		return NULL;
	}
	if (!(s = skb_dequeue(&q->q)))
		return NULL;
	S.queued--;
	one_more();
	set_cb(s, S.ptk);
	set_seq(s);
	if (S.was_full && S.queued < QUEUE_MAX / 2) {
		S.was_full = false;
		if (S.ev.tx_space)
			S.ev.tx_space(S.evctx);
	}
	return s;
}

void ieee80211_stop_queues(struct ieee80211_hw *hw) { (void)hw; S.stopped = true; }

void ieee80211_wake_queues(struct ieee80211_hw *hw)
{
	S.stopped = false;
	if (S.sta && S.started && !S.hold)
		for (int t = 0; t < NTIDS; t++)
			if (!skb_queue_empty(&S.sta->txq[t]->q))
				hw->ops->wake_tx_queue(hw, S.sta->txq[t]);
}

void ieee80211_free_txskb(struct ieee80211_hw *hw, struct sk_buff *s)
{
	(void)hw;
	S.in_flight--;
	kfree_skb(s);
}

void ieee80211_tx_status_ni(struct ieee80211_hw *hw, struct sk_buff *s)
{
	S.in_flight--;
	anx_tx_meter_done(&S.meter, 1, S.in_flight, now_ms());
	if (S.capped && S.in_flight < S.meter.limit && !S.stopped) {
		S.capped = false;
		ieee80211_wake_queues(hw);
	}
	if (IEEE80211_SKB_CB(s)->flags & (IEEE80211_TX_STAT_ACK | IEEE80211_TX_STAT_NOACK_TRANSMITTED))
		S.st.tx_ok++;
	else
		S.st.tx_fail++;
	kfree_skb(s);
}

/* straight to the driver, past the queues: management frames and EAPOL */
static int tx_now(struct sk_buff *s, struct ieee80211_key_conf *key)
{
	struct ieee80211_tx_control c = { S.sta };
	if (!tx_allowed() || !S.sta || S.state < IEEE80211_STA_NONE) {
		kfree_skb(s);
		return -ENOTCONN;
	}
	if (ieee80211_is_data(((struct ieee80211_hdr *)(void *)s->data)->frame_control) && S.keyless) {
		kfree_skb(s);
		return -ENOTCONN;
	}
	if (S.hold) {						/* send_held() does it */
		if (S.held.qlen >= 32) {
			kfree_skb(s);
			return -EBUSY;
		}
		skb_queue_tail(&S.held, s);
		return 0;
	}
	set_cb(s, key);
	set_seq(s);
	one_more();
	S.hw->ops->tx(S.hw, &c, s);
	return 0;
}

/* Once a millisecond while somebody waits for the card to send what it has, S.wait cleared before. When no report has come for a tenth of
 * a second and the card says as long that it has nothing left, the missing reports were lost: the frames come back without */
#define SETTLE 100
static void settle(void)
{
	if (S.wait.n != S.in_flight) {
		S.wait.n = S.in_flight;
		S.wait.still = S.wait.idle = 0;
	} else if (!S.in_flight || S.dead || ++S.wait.still < SETTLE || S.wait.still % 10) {
		return;
	} else if (!rtw_tx_idle(S.hw)) {
		S.wait.idle = 0;
	} else if (++S.wait.idle >= SETTLE / 10) {
		S.wait.idle = 0;
		rtw_os_log(RTW_LOG_NAME ": %u sent frames were never reported done\n", rtw_take_back(S.hw));
	}
}

/* Every second. Once the rings are full of frames whose reports were lost nothing goes any more, and so no report comes that would free
 * them. The card is asked: twice nothing left, and they come back; frames that stay for ten seconds are thrown away, and a card that
 * doesn't even do that starts anew */
#define STUCK 10
static void card_drop(void);
static void look_after(void)
{
	u32 done = (u32)(S.st.tx_ok + S.st.tx_fail);
	if (!S.in_flight || S.hold || S.changing || done != S.look.done) {
		S.look.done = done;
		S.look.still = S.look.idle = 0;
	} else if (++S.look.still, rtw_tx_idle(S.hw)) {
		if (++S.look.idle < 2)
			return;
		rtw_os_log(RTW_LOG_NAME ": %u sent frames were never reported done, the card goes on\n", rtw_take_back(S.hw));
	} else {
		S.look.idle = 0;
		if (S.look.still == STUCK) {
			card_drop();
		} else if (S.look.still == STUCK + 3) {
			rtw_os_log(RTW_LOG_NAME ": the card keeps %u frames and sends nothing\n", S.in_flight);
			ieee80211_restart_hw(S.hw);
		}
	}
}

/* true once the card has sent, or given up on, all it was given. Sleeps, a second at most */
static bool card_empty(void)
{
	memset(&S.wait, 0, sizeof S.wait);
	for (int i = 0; S.in_flight && i < 1000 && !S.dead; i++) {
		rtw_os_sleep_us(1000);
		settle();
	}
	return !S.in_flight;
}

/* the card throws away what it still has, and reports it */
static void card_drop(void) { if (!S.dead) S.hw->ops->flush(S.hw, S.vif, BIT(IEEE80211_NUM_ACS) - 1, true); }

/* From here on nothing goes to the card, and true once it has sent all it had */
static bool hold_begin(void)
{
	S.hold = true;
	if (card_empty())
		S.hw->ops->flush(S.hw, S.vif, BIT(IEEE80211_NUM_ACS) - 1, false);
	return !S.in_flight;
}

static void send_held(void);
static void hold_end(void)
{
	if (!S.hold)
		return;
	S.hold = false;
	send_held();
}

static void send_held(void)
{
	struct sk_buff *s;
	if (S.hold)
		return;
	while ((s = skb_dequeue(&S.held)))
		tx_now(s, IEEE80211_SKB_CB(s)->control.flags & IEEE80211_TX_CTRL_PORT_CTRL_PROTO ? S.ptk : NULL);
	if (!S.stopped)
		ieee80211_wake_queues(S.hw);
}

/* Every second. An access point that lost its power says nothing about it. Many firmwares count its beacons and report when they
 * stop; for the others (all of RTL8821C's, RTL8852A's) nobody would notice, and the link would stay up for ever. Any frame of it will do.
 * Whoever gets the report asks the access point before he leaves it. A firmware that counts gets half a minute, then it isn't believed any
 * more: one that lost its state in the middle of a scan stays on another channel, says nothing, and the link was up and dead for good */
#define QUIET 5
#define QUIET_FW 30
static void listen_for_ap(void)
{
	bool fw = ieee80211_hw_check(S.hw, CONNECTION_MONITOR) || (S.vif->driver_flags & IEEE80211_VIF_BEACON_FILTER);
	if (S.ap.heard || !S.assoc) {
		S.ap.heard = false;
		S.ap.quiet = 0;
	} else if (!S.scanning && ++S.ap.quiet >= (fw ? QUIET_FW : QUIET)) {	/* (nobody hears it from another channel) */
		S.ap.quiet = 0;						/* and again, should it stay */
		ieee80211_beacon_loss(S.vif);
	}
}

#ifndef RTW_CARD_SEALS_MGMT
#define RTW_CARD_SEALS_MGMT 0		/* 1: the card seals protected management frames itself, with the pairwise key it has */
#endif
static int tx_mgmt(u16 fc, const u8 *body, size_t len)
{
	struct sk_buff *s;
	if (!S.joined || len > 2000)
		return -ENOTCONN;
	if (!(s = new_frame((unsigned)(24 + len + ANX_CCMP_MORE))))
		return -ENOMEM;
	put_hdr(s, fc, S.sta->addr, S.vif->addr, S.sta->addr);
	skb_put_data(s, body, len);
	if (S.pmf.on && S.pmf.keyed && anx_pmf_is_robust(s->data, s->len)) {
		/* the card's own cipher is for data (IEEE80211_KEY_FLAG_SW_MGMT_TX). Without a key it isn't sent: never in clear.
		 * A card that numbers the data itself counts apart from tx_pn: no harm, a bit in the nonce tells the two kinds apart */
		if (!S.ptk) {
			kfree_skb(s);
			return -ENOTCONN;
		}
		if (RTW_CARD_SEALS_MGMT) {
			/* the packet number in front of the body, and the rest is the card's: its driver leaves room for the MIC */
			skb_put(s, 8);
			anx_ccmp_mgmt_number((u64)atomic64_inc_return(&S.ptk->tx_pn), s->data, 24 + len);
		} else {
			skb_put(s, ANX_CCMP_MORE);
			anx_ccmp_mgmt_seal(S.ptk->key, (u64)atomic64_inc_return(&S.ptk->tx_pn), s->data, 24 + len);
		}
	}
	s->priority = 7;
	return tx_now(s, NULL);
}

static int tx_eth(const u8 *eth, size_t len)
{
	struct sk_buff *s;
	struct ieee80211_hdr_3addr *h;
	u16 type = get_unaligned_be16(eth + 12);
	bool eapol = type == ETH_P_PAE;
	u8 tid = 0;
	if (len < 14 || len > 14 + 2304 - 8)
		return -EINVAL;
	if (!S.joined || !S.assoc || (!S.authorized && !eapol))
		return -ENOTCONN;
	if (!eapol && S.queued >= QUEUE_MAX && !S.changing) {	/* (what was handed over before the new key comes in whole: there may be EAPOL in it) */
		S.was_full = true;
		return -EBUSY;
	}
	if (eapol)
		tid = 7;
	else if (type == ETH_P_IP && len >= 34)
		tid = eth[15] >> 5;				/* the precedence bits of the TOS field */
	else if (type == ETH_P_IPV6 && len >= 54)
		tid = (eth[14] & 0x0f) >> 1;
	if (!(s = new_frame((unsigned)(26 + 8 + len - 14))))
		return -ENOMEM;
	h = put_hdr(s, IEEE80211_FTYPE_DATA | IEEE80211_FCTL_TODS | (S.sta->wme ? IEEE80211_STYPE_QOS_DATA : 0),
	    S.sta->addr, S.vif->addr, eth);
	(void)h;
	if (S.sta->wme) {
		u8 *q = skb_put_zero(s, 2);
		q[0] = tid;
	} else {
		tid = 0;
	}
	skb_put_data(s, rfc1042_header, 6);
	skb_put_data(s, eth + 12, 2);
	s->network = s->transport = (u16)(skb_tail_pointer(s) - s->head);
	if (type == ETH_P_IP && len >= 34)
		s->transport = (u16)(s->network + (eth[14] & 0x0f) * 4);
	skb_put_data(s, eth + 14, len - 14);
	s->protocol = get_unaligned_le16(eth + 12);
	s->priority = tid;
	if (eapol) {
		IEEE80211_SKB_CB(s)->control.flags = IEEE80211_TX_CTRL_PORT_CTRL_PROTO;
		return tx_now(s, S.ptk);
	}
	skb_queue_tail(&S.sta->txq[tid]->q, s);
	S.queued++;
	if (!S.stopped)
		S.hw->ops->wake_tx_queue(S.hw, S.sta->txq[tid]);
	return 0;
}

/* ---- block ack for what we send [10.25] ---- */
static void send_delba(u8 tid, bool initiator, u16 reason)
{
	u8 b[6] = { 3, 2 };
	put_unaligned_le16((u16)(tid << 12 | (initiator ? 0x800 : 0)), b + 2);
	put_unaligned_le16(reason, b + 4);
	tx_mgmt(IEEE80211_STYPE_ACTION, b, sizeof b);
}

static int ampdu(enum ieee80211_ampdu_mlme_action a, u8 tid, u16 ssn, u16 size, bool amsdu)
{
	struct ieee80211_ampdu_params p = { .action = a, .sta = S.sta, .tid = tid, .ssn = ssn, .buf_size = size, .amsdu = amsdu };
	return S.hw->ops->ampdu_action(S.hw, S.vif, &p);
}

int ieee80211_start_tx_ba_session(struct ieee80211_sta *s, u16 tid, u16 timeout)
{
	(void)timeout;
	if (s != S.sta || tid >= NTIDS || !s->wme || !s->deflink.ht_cap.ht_supported || S.tx_ba[tid].state == BA_NEVER)
		return -EINVAL;
	if (!S.authorized || S.tx_ba[tid].state != BA_NONE ||
	    (S.tx_ba[tid].late && rtw_os_now_ns() - S.tx_ba[tid].late < 5 * NSEC_PER_SEC))
		return -EAGAIN;
	S.tx_ba[tid].state = BA_WANTED;
	wiphy_delayed_work_queue(S.hw->wiphy, &S.ba_work, 0);
	return 0;
}

int ieee80211_stop_tx_ba_session(struct ieee80211_sta *s, u16 tid)
{
	if (s != S.sta || tid >= NTIDS || S.tx_ba[tid].state != BA_ON)
		return -EINVAL;
	S.tx_ba[tid].state = BA_STOPPING;
	wiphy_delayed_work_queue(S.hw->wiphy, &S.ba_work, 0);
	return 0;
}

void ieee80211_stop_tx_ba_cb_irqsafe(struct ieee80211_vif *v, const u8 *ra, u16 tid)
{
	(void)v; (void)ra;
	if (tid < NTIDS && S.tx_ba[tid].state != BA_NEVER)
		S.tx_ba[tid].state = BA_NONE;
}

/* The request for a session names the next number as its first and overtakes the data in the card: frames with lower numbers that are
 * still in there would arrive after it, and the access point throws those away. So nothing new until they are out. The card goes on
 * sending what it has meanwhile; where a frame counts as done once it is fetched, its word on what is left is asked for. False: a slow link, later */
#define OLDER_MS 800
static bool older_out(void)
{
	bool out = false;
	S.older_first = true;
	memset(&S.wait, 0, sizeof S.wait);
	for (u64 since = rtw_os_now_ns(); rtw_os_now_ns() - since < OLDER_MS * NSEC_PER_MSEC && !S.dead && !S.changing; ) {
		if (!S.in_flight && (!ieee80211_hw_check(S.hw, FETCHED_IS_DONE) || rtw_tx_idle(S.hw))) {
			out = true;
			break;
		}
		rtw_os_sleep_us(1000);
		settle();
	}
	S.older_first = false;
	return out;
}

static void ba_worker(struct wiphy *w, struct wiphy_work *x)
{
	bool again = false, woken = false;
	(void)x;
	for (u8 t = 0; t < NTIDS && S.sta && S.assoc; t++) {
		u8 b[9] = { 3, 0 };
		if (S.tx_ba[t].state == BA_STOPPING) {
			send_delba(t, true, 37);			/* no longer wanted */
			ampdu(IEEE80211_AMPDU_TX_STOP_CONT, t, 0, 0, false);
			continue;
		}
		if (S.tx_ba[t].state == BA_ASKED && rtw_os_now_ns() - S.tx_ba[t].asked > NSEC_PER_SEC) {
			S.tx_ba[t].state = BA_NONE;			/* no answer; the driver asks again with the next frames */
			if (++S.tx_ba[t].tries >= 3)
				S.tx_ba[t].state = BA_NEVER;
			ampdu(IEEE80211_AMPDU_TX_STOP_CONT, t, 0, 0, false);
		}
		if (S.tx_ba[t].state == BA_ASKED)
			again = true;
		if (S.tx_ba[t].state != BA_WANTED)
			continue;
		int r = ampdu(IEEE80211_AMPDU_TX_START, t, S.seq_tid[t], 0, false);
		if (r < 0) {
			S.tx_ba[t].state = r == -EAGAIN ? BA_NONE : BA_NEVER;	/* not now: the driver asks again */
			continue;
		}
		if (r == IEEE80211_AMPDU_TX_START_IMMEDIATE) {	/* else the driver has seen to the older frames itself */
			if (S.hold) {				/* the card is on other channels */
				again = true;
				continue;
			}
			woken = true;
			if (!older_out()) {
				ampdu(IEEE80211_AMPDU_TX_STOP_CONT, t, 0, 0, false);
				S.tx_ba[t].state = BA_NONE;
				S.tx_ba[t].late = rtw_os_now_ns();
				continue;
			}
		}
		b[2] = ++S.tx_ba[t].token;
		put_unaligned_le16((u16)(1 | 2 | t << 2 | (S.sta->deflink.he_cap.has_he ? 256 : 64) << 6), b + 3);
		put_unaligned_le16(0, b + 5);
		put_unaligned_le16((u16)(S.seq_tid[t] << 4), b + 7);
		S.tx_ba[t].state = BA_ASKED;
		S.tx_ba[t].asked = rtw_os_now_ns();
		again = true;
		tx_mgmt(IEEE80211_STYPE_ACTION, b, sizeof b);
	}
	if (woken && !S.stopped)
		ieee80211_wake_queues(S.hw);				/* what waited in older_out() */
	if (again)
		wiphy_delayed_work_queue(w, &S.ba_work, 1050);
}

/* ---- reception ---- */
static void drop(struct sk_buff *s) { S.st.rx_dropped++; kfree_skb(s); }

static void to_host(const u8 *da, const u8 *sa, const u8 *p, u32 n)
{
	u8 eth[14];
	memcpy(eth, da, 6);
	memcpy(eth + 6, sa, 6);
	/* LLC/SNAP carries the Ethernet type, except these two protocols' own frames, and plain 802.3 has a length */
	if (n >= 8 && !memcmp(p, rfc1042_header, 6) && memcmp(p + 6, "\x80\xf3", 2) && memcmp(p + 6, "\x81\x37", 2)) {
		memcpy(eth + 12, p + 6, 2);
		p += 8;
		n -= 8;
	} else if (n >= 8 && !memcmp(p, "\xaa\xaa\x03\x00\x00\xf8", 6)) {
		memcpy(eth + 12, p + 6, 2);
		p += 8;
		n -= 8;
	} else {
		eth[12] = (u8)(n >> 8);
		eth[13] = (u8)n;
	}
	if (!S.authorized && (eth[12] != 0x88 || eth[13] != 0x8e)) {
		S.st.rx_dropped++;
		S.st.rx_early++;
		return;
	}
	S.st.rx_frames++;
	if (S.ev.data)
		S.ev.data(S.evctx, eth, p, n);
}

/* a data frame in its right place: key, packet number, then out with it */
static void deliver(struct sk_buff *s)
{
	struct ieee80211_hdr *h = (void *)s->data;
	u16 fc = h->frame_control;
	u32 hl = ieee80211_hdrlen(fc), flag = IEEE80211_SKB_RXCB(s)->flag;
	bool group = h->addr1[0] & 1, amsdu = ieee80211_is_data_qos(fc) && (s->data[24] & 0x80);
	const u8 *p, *end;
	if (ieee80211_has_protected(fc)) {
		const u8 *iv = s->data + hl;
		struct anx_ccmp_replay *r;
		if (!(flag & RX_FLAG_DECRYPTED) || s->len < hl + 16) {
			drop(s);
			return;
		}
		r = group ? &S.rx_gtk[iv[3] >> 6] : &S.rx_ptk;
		if ((group ? !S.gtk[iv[3] >> 6] : !S.ptk) ||
		    !anx_ccmp_replay_check(r, anx_ccmp_replay_counter(s->data, s->len), anx_ccmp_hdr_pn(iv))) {
			S.st.rx_replayed++;
			anx_replay_row_note(&S.row, r, group, anx_ccmp_replay_counter(s->data, s->len), anx_ccmp_hdr_pn(iv), 0);
			kfree_skb(s);
			return;
		}
		anx_replay_row_note(&S.row, r, group, anx_ccmp_replay_counter(s->data, s->len), anx_ccmp_hdr_pn(iv), 1);
		hl += 8;
		skb_trim(s, s->len - 8);
	} else if (S.secure) {
		S.st.rx_clear++;
		drop(s);				/* in clear text, on a network with keys */
		return;
	}
	p = s->data + hl;
	end = s->data + s->len;
	if (!amsdu) {
		to_host(h->addr1, h->addr3, p, (u32)(end - p));
	} else if (!group && end - p >= 14 && memcmp(p, rfc1042_header, 6)) {
		/* the comparison above: a frame turned into an A-MSDU by changing one unprotected bit starts with LLC/SNAP */
		while (end - p >= 14) {
			u32 n = (u32)p[12] << 8 | p[13];
			if (n > (u32)(end - p) - 14)
				break;
			to_host(p, p + 6, p + 14, n);
			p += ALIGN(14 + n, 4) > (u32)(end - p) ? (u32)(end - p) : ALIGN(14 + n, 4);
		}
	} else {
		S.st.rx_dropped++;
	}
	kfree_skb(s);
}

static u16 sn_of(const struct sk_buff *s) { return ieee80211_get_sn((struct ieee80211_hdr *)(void *)s->data); }
static bool sn_behind(u16 a, u16 b) { return anx_sn_ahead(a, b) < 2048; }	/* A is B or comes after it */

/* Did the access point send this? Asked before anything is remembered of a frame: a number that a stranger made up must not
 * move the window, take a genuine frame's place or make one look repeated. PN: its packet number, 0 without a key */
static bool genuine(const struct sk_buff *s, u64 *pn)	/* (it counts what it refuses) */
{
	struct ieee80211_hdr *h = (void *)s->data;
	u32 hl = ieee80211_hdrlen(h->frame_control);
	const u8 *iv = s->data + hl;
	const struct anx_ccmp_replay *r;
	int c;
	*pn = 0;
	if (!ieee80211_has_protected(h->frame_control) && !S.secure)
		return true;
	if (!ieee80211_has_protected(h->frame_control) || !(IEEE80211_SKB_RXCB(s)->flag & RX_FLAG_DECRYPTED) || s->len < hl + 16) {
		S.st.rx_dropped++;
		if (!ieee80211_has_protected(h->frame_control))
			S.st.rx_clear++;
		return false;
	}
	/* to us alone only the pairwise key counts, number 0: everybody on the network has the group key */
	if (!(h->addr1[0] & 1) && iv[3] >> 6) {
		S.st.rx_dropped++;
		return false;
	}
	r = h->addr1[0] & 1 ? &S.rx_gtk[iv[3] >> 6] : &S.rx_ptk;
	c = anx_ccmp_replay_counter(s->data, s->len);
	*pn = anx_ccmp_hdr_pn(iv);
	if (c >= 0 && *pn > r->last[c])
		return true;
	if (c >= 0 && *pn == r->last[c] && (h->frame_control & 0x0800)) {
		S.st.rx_dropped++;			/* the newest one again, and it says so: our Ack was lost, nobody's attack */
		S.st.rx_twice++;
	} else {
		S.st.rx_replayed++;
	}
	anx_replay_row_note(&S.row, r, h->addr1[0] & 1, c, *pn, 0);
	return false;
}

/* everything that is next goes on */
static void drain(struct rx_ba *b)
{
	int at;
	while ((at = anx_reorder_pop(&b->r, now_ms())) >= 0) {
		struct sk_buff *s = b->slot[at];
		b->slot[at] = NULL;
		deliver(s);
	}
}

static void reorder_arm(void)
{
	u64 now = now_ms(), wait = ~0ULL;
	for (int t = 0; t < NTIDS; t++) {
		const struct anx_reorder *r = &S.rx_ba[t].r;
		if (r->on && r->kept)
			wait = min_t(u64, wait, now - r->since >= ANX_REORDER_HOLE_MS ? 1 : ANX_REORDER_HOLE_MS - (now - r->since));
	}
	if (wait != ~0ULL && !S.reorder_work.work.w.pending)
		wiphy_delayed_work_queue(S.hw->wiphy, &S.reorder_work, (unsigned long)wait);
}

/* A frame that waits, sent again by somebody under another number: numbers are not protected, packet numbers are */
static bool waits_already(const struct rx_ba *b, u16 sn, u64 pn)
{
	if (pn && b->r.kept)
		for (u32 i = 0; i <= b->r.mask; i++)
			if (b->slot[i] && b->pn[i] == pn)
				return sn_of(b->slot[i]) != sn;
	return false;
}

static void reorder(u8 tid, struct sk_buff *s, u64 pn)
{
	struct rx_ba *b = &S.rx_ba[tid];
	u16 sn = sn_of(s);
	int at;
	if (waits_already(b, sn, pn)) {
		S.st.rx_replayed++;
		kfree_skb(s);
		return;
	}
	while ((at = anx_reorder_rx(&b->r, sn, now_ms())) == ANX_REORDER_MOVED)
		drain(b);
	/* Behind the window, yet with packet numbers that are new, one after the other: one wrong number has put the window too far ahead */
	if (at == ANX_REORDER_DROP && sn_behind(b->r.head, sn) && ++b->behind >= (pn ? 3 : 16)) {
		anx_reorder_flush(&b->r);
		drain(b);
		anx_reorder_start(&b->r, sn, b->r.size);
		at = anx_reorder_rx(&b->r, sn, now_ms());
	}
	if (at != ANX_REORDER_DROP)
		b->behind = 0;
	if (at == ANX_REORDER_DROP) {
		if (((struct ieee80211_hdr *)(void *)s->data)->frame_control & 0x0800)
			S.st.rx_twice++;
		drop(s);				/* it came already, or too late */
		return;
	}
	if (at == ANX_REORDER_PASS) {
		deliver(s);
	} else {
		b->slot[at] = s;
		b->pn[at] = pn;
	}
	if (b->bar_on && sn_behind(sn, b->bar)) {
		b->bar_on = false;
		anx_reorder_move(&b->r, b->bar);
	}
	drain(b);
	reorder_arm();
}

/* A block ack request: the frames before SSN won't come any more. Nothing says who sent it, so it moves the window over missing
 * frames only as far as genuine ones have come; the rest of the way with the next genuine frame at or behind SSN */
static void bar(struct rx_ba *b, u16 ssn)
{
	if (!b->r.on || !sn_behind(ssn, b->r.head))
		return;
	b->bar = ssn;
	b->bar_on = true;
	for (u32 i = b->r.kept ? b->r.size : 0; i-- > 0; ) {
		u16 sn = (b->r.head + i) & IEEE80211_SN_MASK;
		if (!b->slot[sn & b->r.mask])
			continue;
		if (sn_behind(sn, ssn))
			b->bar_on = false;		/* all of the way */
		anx_reorder_move(&b->r, b->bar_on ? sn : ssn);
		break;
	}
	drain(b);
	reorder_arm();
}

static void reorder_timeout(struct wiphy *w, struct wiphy_work *x)
{
	(void)w; (void)x;
	for (int t = 0; t < NTIDS; t++)
		if (anx_reorder_tick(&S.rx_ba[t].r, now_ms()))	/* give up on what is missing */
			drain(&S.rx_ba[t]);
	reorder_arm();
}

static void rx_ba_end(u8 tid)
{
	struct rx_ba *b = &S.rx_ba[tid];
	if (!b->r.on)
		return;
	anx_reorder_stop(&b->r);
	drain(b);
}

static void note_seen(const struct ieee80211_hdr *h, const struct sk_buff *s, u16 freq)
{
	struct seen *e = NULL;
	const struct element *x;
	int ch;
	if (s->len < 36)
		return;
	/* The channel it names. FREQ is only where the driver believes the card to be: in a scan it learns that a little late, and a
	 * network filed under the channel before was refused as never heard when somebody wanted to join it */
	ch = cfg80211_get_ies_channel_number(s->data + 36, s->len - 36, NL80211_BAND_2GHZ);
	if (ch > 0 && channel_at((u32)ieee80211_channel_to_frequency(ch, ch > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ)))
		freq = (u16)ieee80211_channel_to_frequency(ch, ch > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ);
	for (u32 i = 0; i < min_t(u32, S.nseen, SEEN_MAX) && !e; i++)
		if (ether_addr_equal(S.seen[i].bssid, h->addr3))
			e = &S.seen[i];
	if (!e && S.nseen < SEEN_MAX)
		e = &S.seen[S.nseen++];
	if (!e) {						/* full: the one not heard for longest goes */
		e = &S.seen[0];
		for (u32 i = 1; i < SEEN_MAX; i++)
			if (S.seen[i].at < e->at)
				e = &S.seen[i];
	}
	e->at = rtw_os_now_ns();
	memcpy(e->bssid, h->addr3, 6);
	e->freq = freq;
	x = cfg80211_find_elem(WLAN_EID_EXT_CAPABILITY, s->data + 36, (int)s->len - 36);
	e->ext_len = x && x->datalen <= 16 ? (u8)(2 + x->datalen) : 0;
	if (e->ext_len)
		memcpy(e->ext, x, e->ext_len);
}

/* a deauthentication, disassociation or action frame in our access point's name, on a link with protected management frames: may it
 * be acted on? A protected one comes out in clear, a group addressed one without the element with its MIC */
static bool believed(struct sk_buff *s)
{
	u8 *f = s->data, out[4];
	const u32 flag = IEEE80211_SKB_RXCB(s)->flag;
	const bool group = f[4] & 1, sealed = f[1] & 0x40;
	size_t n;
	u16 trid = (u16)rtw_os_random();
	if (!group && !ether_addr_equal(f + 4, S.vif->addr))
		return false;
	if (sealed) {
		/* a whole frame, under the pairwise key (number 0). Not every card opens these, and one that failed is no proof */
		if (group || !S.pmf.keyed || !S.ptk || s->len < 24 + ANX_CCMP_MORE || (f[1] & 0x84) || (f[22] & 0x0f) || f[27] >> 6 ||
		    (!(flag & RX_FLAG_DECRYPTED) && !anx_ccmp_mgmt_open(S.ptk->key, f, s->len))) {
			S.st.rx_dropped++;
			return false;
		}
		if (!anx_ccmp_replay_check(&S.rx_ptk, anx_ccmp_replay_counter(f, s->len), anx_ccmp_hdr_pn(f + 24))) {
			S.st.rx_replayed++;
			return false;
		}
		memmove(f + 8, f, 24);
		skb_pull(s, 8);
		skb_trim(s, s->len - 8);
		f = s->data;
	}
	n = s->len;
	switch (anx_pmf_rx(&S.pmf, f, &n, sealed, now_ms(), trid, out)) {
	case ANX_PMF_PASS:
		skb_trim(s, (unsigned)n);
		return true;
	case ANX_PMF_REPLY:
		memcpy(S.sa.reply_body, out, 4);
		S.sa.reply = true;
		wiphy_delayed_work_queue(S.hw->wiphy, &S.sa_work, 0);
		return false;
	case ANX_PMF_ASK:
		rtw_os_log(RTW_LOG_NAME ": a farewell in clear in the access point's name: not believed, asking it\n");
		memcpy(S.sa.ask_body, out, 4);
		S.sa.ask = true;
		wiphy_delayed_work_queue(S.hw->wiphy, &S.sa_work, 0);
		return false;
	case ANX_PMF_DROP:
		break;
	}
	S.st.rx_dropped++;
	return false;
}

/* what believed() left to say, and the repeats of a question that has no answer yet */
static void sa_worker(struct wiphy *w, struct wiphy_work *x)
{
	enum anx_pmf_tick t;
	u8 ask[4];
	(void)x;
	if (!S.joined || S.dead || !S.pmf.on || !S.pmf.keyed)
		return;
	if (S.hold) {						/* the card is on other channels: no time to count an answer as missing */
		S.pmf.query_sent = now_ms();
		wiphy_delayed_work_queue(w, &S.sa_work, 20);
		return;
	}
	if (S.sa.reply) {
		S.sa.reply = false;
		tx_mgmt(IEEE80211_STYPE_ACTION, S.sa.reply_body, 4);	/* (not sent: it asks again) */
	}
	if (S.sa.ask) {
		S.sa.ask = false;
		memcpy(ask, S.sa.ask_body, 4);
		t = ANX_PMF_SEND;
	} else {
		t = anx_pmf_poll(&S.pmf, now_ms(), ask);
	}
	if (t == ANX_PMF_SEND && tx_mgmt(IEEE80211_STYPE_ACTION, ask, 4))
		S.pmf.asked--;					/* what was never sent has no answer */
	if (t == ANX_PMF_LOST) {
		if (S.ev.forgotten)
			S.ev.forgotten(S.evctx);
	} else if (S.pmf.query) {
		wiphy_delayed_work_queue(w, &S.sa_work, 50);
	}
}

static void rx_mgmt(struct sk_buff *s)
{
	struct ieee80211_hdr *h = (void *)s->data;
	struct ieee80211_rx_status st = *IEEE80211_SKB_RXCB(s);
	bool ours = S.joined && ether_addr_equal(h->addr2, S.sta->addr) && ether_addr_equal(h->addr3, S.sta->addr);
	if (ieee80211_is_beacon(h->frame_control) || ieee80211_is_probe_resp(h->frame_control)) {
		note_seen(h, s, st.freq);
		if (ours)
			S.st.beacons++;
	}
	if (S.pmf.on && S.joined && (ours || ether_addr_equal(h->addr2, S.sta->addr) || ether_addr_equal(h->addr3, S.sta->addr))) {
		const u16 kind = RTW_FC(h->frame_control) & 0x00f0;
		if ((kind == 0x00c0 || kind == 0x00a0 || kind == 0x00d0) && !(ours && believed(s))) {	/* (half in its name: a forgery) */
			S.st.rx_dropped += !ours;
			kfree_skb(s);
			return;
		}
		h = (void *)s->data;				/* (its CCMP header is gone) */
	}
	if (S.ev.mgmt)
		S.ev.mgmt(S.evctx, s->data, s->len, st.signal, ieee80211_frequency_to_channel(st.freq));
	if (ours && RTW_FC(h->frame_control) == IEEE80211_STYPE_ACTION && s->len >= 24 + 6 && s->data[24] == 3 &&
	    ether_addr_equal(h->addr1, S.vif->addr) && S.mlme.q.qlen < 32) {
		skb_queue_tail(&S.mlme.q, s);		/* block ack: needs the driver, which sleeps */
		wiphy_work_queue(S.hw->wiphy, &S.mlme.work);
		return;
	}
	kfree_skb(s);
}

void ieee80211_rx_napi(struct ieee80211_hw *hw, struct ieee80211_sta *sta, struct sk_buff *s, struct napi_struct *n)
{
	struct ieee80211_rx_status *st = IEEE80211_SKB_RXCB(s);
	struct ieee80211_hdr *h = (void *)s->data;
	u16 fc;
	u8 tid;
	u64 pn;
	(void)sta; (void)n;
	if (s->len < 10 + FCS_LEN || (st->flag & RX_FLAG_FAILED_FCS_CRC)) {
		drop(s);
		return;
	}
	if (ieee80211_hw_check(hw, RX_INCLUDES_FCS))
		skb_trim(s, s->len - FCS_LEN);
	if (S.joined && s->len >= 16 && ether_addr_equal(h->addr2, S.sta->addr))
		S.ap.heard = true;
	fc = h->frame_control;
	if ((fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_CTL) {
		if ((fc & IEEE80211_FCTL_STYPE) == 0x0080 && s->len >= 20 && S.joined && ether_addr_equal(h->addr2, S.sta->addr)) {
			/* block ack request: frames before its number won't come any more */
			tid = s->data[17] >> 4;
			if (tid < NTIDS)
				bar(&S.rx_ba[tid], (u16)(get_unaligned_le16(s->data + 18) >> 4));
		}
		kfree_skb(s);
		return;
	}
	if (s->len < 24 || s->len < ieee80211_hdrlen(fc)) {
		drop(s);
		return;
	}
	if (ieee80211_is_mgmt(fc)) {
		rx_mgmt(s);
		return;
	}
	/* (from the authentication on: the first EAPOL frame follows the association response at once, before associated() is
	 * through. to_host() lets nothing else pass until rtw_sta_authorize()) */
	if (!ieee80211_is_data(fc) || !S.joined || S.state < IEEE80211_STA_AUTH || !ether_addr_equal(h->addr2, S.sta->addr) ||
	    ieee80211_has_tods(fc) || !ieee80211_has_fromds(fc) ||
	    (!(h->addr1[0] & 1) && !ether_addr_equal(h->addr1, S.vif->addr)) || ether_addr_equal(h->addr3, S.vif->addr)) {
		kfree_skb(s);				/* not for us, or our own broadcast on its way back */
		return;
	}
	S.st.signal = st->signal;
	if (fc & 0x0040) {				/* no data in it */
		kfree_skb(s);
		return;
	}
	if ((h->seq_ctrl & 0x000f) || (fc & 0x0400)) {	/* a fragment: no access point of today sends them */
		S.st.rx_pieces++;
		drop(s);
		return;
	}
	tid = ieee80211_is_data_qos(fc) ? ieee80211_get_tid(h) : NTIDS;
	if (tid > NTIDS || (tid == NTIDS && ieee80211_is_data_qos(fc))) {
		drop(s);
		return;
	}
	if (!genuine(s, &pn)) {
		kfree_skb(s);
		return;
	}
	if (!(h->addr1[0] & 1)) {
		/* (before the port is open only key messages get through, from whomever: they stay out of the window) */
		if (tid < NTIDS && S.rx_ba[tid].r.on && S.authorized) {
			reorder(tid, s, pn);
			return;
		}
		if ((fc & 0x0800) && S.last_sc[tid] == h->seq_ctrl) {	/* sent again because our Ack was lost [10.3.2.14] */
			S.st.rx_twice++;
			drop(s);
			return;
		}
		S.last_sc[tid] = h->seq_ctrl;
	}
	deliver(s);
}

static void mlme_action(const u8 *f, u32 len)
{
	const u8 *b = f + 24;
	u32 n = len - 24;
	u8 tid;
	if (b[1] == 0 && n >= 9) {			/* ADDBA request */
		u16 p = get_unaligned_le16(b + 3), ssn = (u16)(get_unaligned_le16(b + 7) >> 4), size = p >> 6;
		u16 most = min_t(u16, S.sta->deflink.he_cap.has_he ? REORDER : 64, S.hw->max_rx_aggregation_subframes ? S.hw->max_rx_aggregation_subframes : 64);
		u8 r[9] = { 3, 1, b[2] };
		u16 status = 37;				/* declined */
		tid = p >> 2 & 15;
		size = !size || size > most ? most : size;
		if (tid < NTIDS && (p & 2) && S.assoc && S.sta->wme) {
			if (S.rx_ba[tid].r.on) {
				rx_ba_end(tid);
				ampdu(IEEE80211_AMPDU_RX_STOP, tid, 0, 0, false);
			}
			if (ampdu(IEEE80211_AMPDU_RX_START, tid, ssn, size, false) == 0) {
				memset(&S.rx_ba[tid], 0, sizeof S.rx_ba[tid]);
				anx_reorder_start(&S.rx_ba[tid].r, ssn, size);
				status = 0;
			}
		}
		put_unaligned_le16(status, r + 3);
		put_unaligned_le16((u16)((p & 0x3e) | size << 6), r + 5);	/* (no A-MSDUs in it) */
		put_unaligned_le16(0, r + 7);
		tx_mgmt(IEEE80211_STYPE_ACTION, r, sizeof r);
	} else if (b[1] == 1 && n >= 9) {		/* ADDBA response */
		u16 status = get_unaligned_le16(b + 3), p = get_unaligned_le16(b + 5), size = p >> 6;
		tid = p >> 2 & 15;
		if (tid >= NTIDS || S.tx_ba[tid].state != BA_ASKED || S.tx_ba[tid].token != b[2])
			return;
		if (status || !(p & 2)) {
			S.tx_ba[tid].state = BA_NEVER;
			ampdu(IEEE80211_AMPDU_TX_STOP_CONT, tid, 0, 0, false);
			return;
		}
		S.tx_ba[tid].tries = 0;
		S.tx_ba[tid].state = BA_ON;
		ampdu(IEEE80211_AMPDU_TX_OPERATIONAL, tid, 0, min_t(u16, size ? size : 64, S.sta->deflink.he_cap.has_he ? 256 : 64), p & 1);
	} else if (b[1] == 2 && n >= 6) {		/* DELBA: bit 11 says who ends it */
		u16 p = get_unaligned_le16(b + 2);
		tid = (u8)(p >> 12);
		if (tid >= NTIDS)
			return;
		if (p & 0x800) {
			if (S.rx_ba[tid].r.on) {
				rx_ba_end(tid);
				ampdu(IEEE80211_AMPDU_RX_STOP, tid, 0, 0, false);
			}
		} else if (S.tx_ba[tid].state == BA_ON || S.tx_ba[tid].state == BA_ASKED) {
			S.tx_ba[tid].state = BA_NONE;
			ampdu(IEEE80211_AMPDU_TX_STOP_CONT, tid, 0, 0, false);
		}
	}
}

static void mlme_worker(struct wiphy *w, struct wiphy_work *x)
{
	struct sk_buff *s;
	(void)w; (void)x;
	while ((s = skb_dequeue(&S.mlme.q))) {
		if (S.joined && S.assoc && !S.dead)
			mlme_action(s->data, s->len);
		kfree_skb(s);
	}
}

void ieee80211_beacon_loss(struct ieee80211_vif *v) { (void)v; if (S.joined && S.ev.beacon_loss) S.ev.beacon_loss(S.evctx); }
void ieee80211_connection_loss(struct ieee80211_vif *v) { ieee80211_beacon_loss(v); }

/* ---- capability elements ---- */
static const struct ieee80211_sta_he_cap *own_he(const struct ieee80211_supported_band *b)
{
	for (int i = 0; i < b->n_iftype_data; i++)
		if (b->iftype_data[i].types_mask & BIT(NL80211_IFTYPE_STATION))
			return b->iftype_data[i].he_cap.has_he ? &b->iftype_data[i].he_cap : NULL;
	return NULL;
}

/* octets of the PPE thresholds: 7 bits of header, then 6 bits per stream and size of resource unit [9.4.2.248.5] */
static u32 ppe_len(const u8 *phy, const u8 *ppe)
{
	if (!(phy[6] & IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT))
		return 0;
	return DIV_ROUND_UP(7 + ((ppe[0] & 7) + 1u) * hweight8(ppe[0] & 0x78) * 6, 8);
}

static u32 he_mcs_len(const u8 *phy)
{
	return 4 + (phy[0] & IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G ? 4 : 0) +
	    (phy[0] & IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G ? 4 : 0);
}

struct out { u8 *p; size_t n, max; bool over; };
static void put(struct out *o, const void *d, size_t n)
{
	if (o->over || n > o->max - o->n) {
		o->over = true;
		return;
	}
	if (n)
		memcpy(o->p + o->n, d, n);
	o->n += n;
}
static void put_elem(struct out *o, u8 id, const void *d, size_t n)
{
	u8 h[2] = { id, (u8)n };
	put(o, h, 2);
	put(o, d, n);
}

static void put_rates(struct out *o, const struct ieee80211_supported_band *b)
{
	u8 r[12];
	int n = min(b->n_bitrates, 12);
	for (int i = 0; i < n; i++)
		r[i] = (u8)(b->bitrates[i].bitrate / 5);	/* 100 kbit/s to 500 kbit/s */
	put_elem(o, WLAN_EID_SUPP_RATES, r, (size_t)min(n, 8));
	if (n > 8)
		put_elem(o, 50, r + 8, (size_t)n - 8);
}

/* our HT, VHT and HE capabilities on this band [9.4.2.54, 9.4.2.156, 9.4.2.248] */
static void put_caps(struct out *o, const struct ieee80211_supported_band *b, bool ht, bool vht, bool he)
{
	const struct ieee80211_sta_he_cap *h = own_he(b);
	if (ht && b->ht_cap.ht_supported) {
		u8 e[26] = { 0 };
		/* (rtw89 leaves the SM power save bits to the stack: 0 would tell the access point to send us one stream only; 3: no such saving) */
		put_unaligned_le16(b->ht_cap.cap | 3 << 2, e);
		e[2] = (u8)(b->ht_cap.ampdu_factor | b->ht_cap.ampdu_density << 2);
		memcpy(e + 3, &b->ht_cap.mcs, 16);
		put_elem(o, 45, e, sizeof e);
	}
	if (vht && b->vht_cap.vht_supported) {
		u8 e[12];
		put_unaligned_le32(b->vht_cap.cap, e);
		memcpy(e + 4, &b->vht_cap.vht_mcs, 8);
		put_elem(o, 191, e, sizeof e);
	}
	if (he && h) {
		u8 e[1 + 17 + 12 + 25];
		u32 m = he_mcs_len(h->he_cap_elem.phy_cap_info), p = min_t(u32, ppe_len(h->he_cap_elem.phy_cap_info, h->ppe_thres), 25);
		e[0] = 35;
		memcpy(e + 1, &h->he_cap_elem, 17);
		memcpy(e + 18, &h->he_mcs_nss_supp, m);
		memcpy(e + 18 + m, h->ppe_thres, p);
		put_elem(o, 255, e, 18 + m + p);
	}
}

/* ---- scan ---- */
static void scan_finish(int error)
{
	struct ieee80211_scan_request *r = S.scan;
	if (S.dead)
		rtw_given_up(S.hw, S.sta);
	S.scan = NULL;
	S.scanning = false;
	kfree(r);
	hold_end();
	if (S.ev.scan_done)
		S.ev.scan_done(S.evctx, error);
}

/* the next channels of one kind (with or without probes). Not joined: all of them. Joined: a tenth of a second's worth (two channels
 * with probes, or one that is only listened to), so that a call goes on: with six and three, whatever macOS sent meanwhile waited for
 * half a second, again and again while the list of networks is open. Nothing goes out from the moment the card may leave its channel
 * (hold_begin()) */
static int scan_pass(void)
{
	bool probe = S.todo[S.todo_at].probe;
	u32 n = 0, most = !S.joined ? ARRAY_SIZE(S.todo) : probe ? 2 : 1;
	struct ieee80211_scan_request *r;
	struct wiphy *w = S.hw->wiphy;
	int ret;
	while (n < most && S.todo_at + n < S.ntodo && S.todo[S.todo_at + n].probe == probe)
		n++;
	if (S.joined && !hold_begin())
		return -EBUSY;
	if (!(r = rtw_kzalloc(sizeof *r + n * sizeof(void *))))
		return -ENOMEM;
	for (int b = 0; b < 2; b++) {
		struct out o = { S.scan_ies[b], 0, sizeof S.scan_ies[b], false };
		if (!w->bands[b])
			continue;
		put_rates(&o, w->bands[b]);
		put_caps(&o, w->bands[b], true, b == NL80211_BAND_5GHZ, true);
		r->ies.ies[b] = S.scan_ies[b];
		r->ies.len[b] = o.over ? 0 : o.n;
	}
	r->req.ie_len = sizeof S.scan_ies[0];
	r->req.wiphy = w;
	r->req.n_channels = n;
	for (u32 i = 0; i < n; i++)
		r->req.channels[i] = S.todo[S.todo_at + i].ch;
	eth_broadcast_addr(r->req.bssid);
	if (probe) {
		r->req.ssids = &S.scan_ssid;
		r->req.n_ssids = 1;
	}
	S.scan = r;
	ret = S.hw->ops->hw_scan(S.hw, S.vif, r);
	if (ret) {
		S.scan = NULL;
		kfree(r);
	} else {
		S.todo_at += n;
		S.scan_tries = 0;	/* ten for each piece */
	}
	return ret > 0 ? -EOPNOTSUPP : ret;
}

/* the driver still uses the request when it says this, so the rest waits for the worker */
void ieee80211_scan_completed(struct ieee80211_hw *hw, struct cfg80211_scan_info *info)
{
	if (info->aborted)
		S.scan_abort = true;
	wiphy_delayed_work_queue(hw->wiphy, &S.scan_work, 0);
}

static void scan_worker(struct wiphy *w, struct wiphy_work *x)
{
	int ret = 0;
	(void)w; (void)x;
	if (!S.scanning)
		return;
	if (S.scan_abort || S.dead || !S.started) {
		scan_finish(-ECANCELED);
	} else if (S.scan && S.todo_at < S.ntodo && S.joined) {
		/* A piece is done and the card back on its channel: the frames that waited have a turn before the next. Every other time a
		 * longer one: an access point repeats its key messages every second, and an even rhythm (half a second, a piece
		 * and 150 ms) hid all four from us. 60 and 300 do that more seldom by calculation than any other pair tried */
		kfree(S.scan);
		S.scan = NULL;
		hold_end();
		wiphy_delayed_work_queue(S.hw->wiphy, &S.scan_work, (S.pieces++ & 1) ? 300 : 60);
	} else {
		kfree(S.scan);
		S.scan = NULL;
		if (S.todo_at < S.ntodo)
			ret = scan_pass();
		else
			S.todo_at = S.ntodo + 1;			/* all done */
		if (ret == -EBUSY && S.scan_tries++ < 10) {		/* the card didn't get rid of its frames in time: later */
			hold_end();
			wiphy_delayed_work_queue(S.hw->wiphy, &S.scan_work, 300);
		} else if (ret || S.todo_at > S.ntodo) {
			scan_finish(ret);
		}
	}
}

static int scan_start(const struct rtw_sta_scan *q)
{
	struct ieee80211_channel *listen[64];
	u32 nl = 0;
	int ret;
	if (!S.started || S.dead)
		return -ENETDOWN;
	if (S.scanning)
		return -EBUSY;
	if (q->ssid_len > IEEE80211_MAX_SSID_LEN)
		return -EINVAL;
	S.ntodo = S.todo_at = S.scan_tries = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(world); i++) {
		int ch = world[i].ch;
		struct ieee80211_channel *c = channel_at((u32)ieee80211_channel_to_frequency(ch, ch > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ));
		bool wanted = !q->nchannels;
		for (unsigned j = 0; j < q->nchannels; j++)
			wanted |= q->channels[j] == ch;
		if (!wanted || !c)
			continue;
		if (q->passive || (c->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR)))
			listen[nl++] = c;
		else
			S.todo[S.ntodo].ch = c, S.todo[S.ntodo++].probe = true;
	}
	for (u32 i = 0; i < nl; i++)
		S.todo[S.ntodo].ch = listen[i], S.todo[S.ntodo++].probe = false;
	if (!S.ntodo)
		return -EINVAL;
	S.scan_ssid.ssid_len = (u8)q->ssid_len;
	if (q->ssid_len)
		memcpy(S.scan_ssid.ssid, q->ssid, q->ssid_len);
	S.scan_abort = false;
	S.scanning = true;
	ret = scan_pass();
	if (ret == -EBUSY) {						/* as in scan_worker() */
		hold_end();
		wiphy_delayed_work_queue(S.hw->wiphy, &S.scan_work, 300);
		ret = 0;
	} else if (ret) {
		S.scanning = false;
		hold_end();
	}
	return ret;
}

static void scan_stop(void)
{
	if (!S.scanning)
		return;
	S.scan_abort = true;
	if (S.scan && S.started && !S.dead)
		S.hw->ops->cancel_hw_scan(S.hw, S.vif);
	else
		wiphy_delayed_work_queue(S.hw->wiphy, &S.scan_work, 0);	/* between two pieces */
}

/* ---- the network ---- */
/* The card goes to the channel of S.ctx. With firmware that has no beacon filter (every one of the RTL8852A) the driver takes no channel
 * contexts: one channel for the whole card, and it is in hw->conf */
static int channel_take(struct ieee80211_bss_conf *bc)
{
	int ret;
	if (!S.hw->ops->add_chanctx) {
		S.hw->conf.chandef = S.ctx->def;
		ret = S.hw->ops->config(S.hw, -1, IEEE80211_CONF_CHANGE_CHANNEL);
	} else if (!(ret = S.hw->ops->add_chanctx(S.hw, S.ctx)) && (ret = S.hw->ops->assign_vif_chanctx(S.hw, S.vif, bc, S.ctx))) {
		S.hw->ops->remove_chanctx(S.hw, S.ctx);
	}
	if (ret) {
		kfree(S.ctx);
		S.ctx = NULL;
		return ret;
	}
	bc->chanctx_conf = S.ctx;
	return 0;
}

static void channel_leave(struct ieee80211_bss_conf *bc)
{
	if (!S.ctx)
		return;
	if (S.hw->ops->add_chanctx && !S.dead) {
		S.hw->ops->unassign_vif_chanctx(S.hw, S.vif, bc, S.ctx);
		S.hw->ops->remove_chanctx(S.hw, S.ctx);
	}
	bc->chanctx_conf = NULL;
	kfree(S.ctx);
	S.ctx = NULL;
}

struct net { bool ht, vht, he; u32 mhz, center; u8 color; bool color_on; u32 he_params; };

static bool he_80(const struct ieee80211_supported_band *b)
{
	const struct ieee80211_sta_he_cap *h = own_he(b);
	return h && (h->he_cap_elem.phy_cap_info[0] & IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G);
}

/* what the access point offers, cut down to what this card can do and the world table allows */
static void network(struct net *n, const struct ieee80211_channel *c, const u8 *ies, int len)
{
	const struct ieee80211_supported_band *b = S.hw->wiphy->bands[c->band];
	const struct element *cap = cfg80211_find_elem(45, ies, len), *op = cfg80211_find_elem(61, ies, len);
	const struct element *vcap = cfg80211_find_elem(191, ies, len), *vop = cfg80211_find_elem(192, ies, len);
	unsigned hn = 0, on = 0;
	const u8 *he = find_ext(35, ies, len, &hn), *hop = find_ext(36, ies, len, &on);
	bool vhtcard = b->vht_cap.vht_supported;
	memset(n, 0, sizeof *n);
	n->mhz = 20;
	n->center = c->center_freq;
	n->ht = b->ht_cap.ht_supported && cap && cap->datalen >= 26 && op && op->datalen >= 22 && op->data[0] == c->hw_value;
	if (!n->ht)
		return;
	n->vht = c->band == NL80211_BAND_5GHZ && vhtcard && vcap && vcap->datalen >= 12 && vop && vop->datalen >= 5;
	n->he = own_he(b) && he && hn >= 21 && hop && on >= 6;
	if (n->he) {
		n->he_params = hop[0] | (u32)hop[1] << 8 | (u32)hop[2] << 16;
		n->color = hop[3] & 0x3f;
		n->color_on = !(hop[3] & 0x80);
	}
	/* 2.4 GHz stays at 20 MHz: 40 leave no room for the neighbours, and Bluetooth sits on the same antennas */
	if (c->band != NL80211_BAND_5GHZ || !(op->data[1] & 4) || !(get_unaligned_le16(cap->data) & IEEE80211_HT_CAP_SUP_WIDTH_20_40))
		return;
	if ((op->data[1] & 3) == 1)
		n->center = c->center_freq + 10;
	else if ((op->data[1] & 3) == 3)
		n->center = c->center_freq - 10;
	else
		return;
	if (!range_allowed(n->center, 40)) {
		n->center = c->center_freq;
		return;
	}
	n->mhz = 40;
	if (n->vht && vop->data[0] >= 1 && (vhtcard || he_80(b))) {
		u32 s0 = 5000 + 5u * vop->data[1], s1 = 5000 + 5u * vop->data[2];
		u32 c80 = s0, c160 = 0;
		if (vop->data[0] == 1 && vop->data[2] && (s1 > s0 ? s1 - s0 : s0 - s1) == 40)
			c160 = s1;
		if (vop->data[0] == 2) {			/* the older way to say 160: one centre for all of it */
			c160 = s0;
			c80 = c->center_freq < s0 ? s0 - 40 : s0 + 40;
		}
		if (c->center_freq + 30 < c80 || c->center_freq > c80 + 30 || !range_allowed(c80, 80))
			return;
		n->mhz = 80;
		n->center = c80;
		if (c160 && (b->vht_cap.cap & IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160MHZ) && c->center_freq + 70 >= c160 &&
		    c->center_freq <= c160 + 70 && range_allowed(c160, 160)) {
			n->mhz = 160;
			n->center = c160;
		}
	}
}

/* two bits per stream, 3 = none: the lower of the two offers for each stream */
static u16 mcs_map(u16 a, u16 b)
{
	u16 r = 0;
	for (int i = 0; i < 16; i += 2) {
		u16 x = a >> i & 3, y = b >> i & 3;
		r |= (u16)((x == 3 || y == 3 ? 3 : min(x, y)) << i);
	}
	return r;
}

static u8 mcs_streams(u16 m)
{
	u8 n = 0;
	for (int i = 0; i < 8; i++)
		if ((m >> (2 * i) & 3) != 3)
			n = (u8)(i + 1);
	return n;
}

static u32 rate_bits(const struct ieee80211_supported_band *b, const u8 *ies, int len, bool basic)
{
	const struct element *e;
	u32 m = 0;
	for_each_element(e, ies, len)
		for (int i = 0; (e->id == WLAN_EID_SUPP_RATES || e->id == 50) && i < e->datalen; i++)
			for (int r = 0; r < b->n_bitrates; r++)
				if ((e->data[i] & 0x7f) == b->bitrates[r].bitrate / 5 && (!basic || (e->data[i] & 0x80)))
					m |= 1u << r;
	return m;
}

/* the access point's abilities, for the driver's choice of rates */
static void sta_caps(struct ieee80211_link_sta *l, const struct net *n, const struct ieee80211_supported_band *b, const u8 *ies, int len)
{
	const struct element *e = cfg80211_find_elem(45, ies, len);
	const struct ieee80211_sta_he_cap *oh = own_he(b);
	unsigned hn = 0;
	const u8 *he = find_ext(35, ies, len, &hn);
	l->rx_nss = 1;
	l->supp_rates[b->band] = rate_bits(b, ies, len, false);
	l->bandwidth = n->mhz == 160 ? IEEE80211_STA_RX_BW_160 : n->mhz == 80 ? IEEE80211_STA_RX_BW_80 : n->mhz == 40 ? IEEE80211_STA_RX_BW_40 : IEEE80211_STA_RX_BW_20;
	memset(&l->ht_cap, 0, sizeof l->ht_cap);
	memset(&l->vht_cap, 0, sizeof l->vht_cap);
	memset(&l->he_cap, 0, sizeof l->he_cap);
	l->agg.max_amsdu_len = l->agg.max_rc_amsdu_len = 3839;
	if (n->ht && e && e->datalen >= 26) {
		u16 cap = get_unaligned_le16(e->data), both = IEEE80211_HT_CAP_LDPC_CODING | IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_SGI_40;
		cap &= (u16)~(both & ~b->ht_cap.cap);
		if (n->mhz < 40)
			cap &= (u16)~(IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_40);
		if (!(b->ht_cap.cap & IEEE80211_HT_CAP_TX_STBC))
			cap &= (u16)~IEEE80211_HT_CAP_RX_STBC;
		l->ht_cap.ht_supported = true;
		l->ht_cap.cap = cap;
		l->ht_cap.ampdu_factor = e->data[2] & 3;
		l->ht_cap.ampdu_density = e->data[2] >> 2 & 7;
		memcpy(&l->ht_cap.mcs, e->data + 3, 16);
		for (int i = 0; i < 10; i++) {
			l->ht_cap.mcs.rx_mask[i] &= b->ht_cap.mcs.rx_mask[i];
			if (i < 4 && l->ht_cap.mcs.rx_mask[i])
				l->rx_nss = (u8)(i + 1);
		}
	}
	e = cfg80211_find_elem(191, ies, len);
	if (n->vht && e && e->datalen >= 12) {
		u32 cap = get_unaligned_le32(e->data), both = IEEE80211_VHT_CAP_RXLDPC | IEEE80211_VHT_CAP_SHORT_GI_80 | IEEE80211_VHT_CAP_SHORT_GI_160;
		cap &= ~(both & ~b->vht_cap.cap);
		if (!(b->vht_cap.cap & IEEE80211_VHT_CAP_TXSTBC))
			cap &= ~(u32)IEEE80211_VHT_CAP_RXSTBC_MASK;
		l->vht_cap.vht_supported = true;
		l->vht_cap.cap = cap;
		memcpy(&l->vht_cap.vht_mcs, e->data + 4, 8);
		l->vht_cap.vht_mcs.rx_mcs_map = mcs_map(l->vht_cap.vht_mcs.rx_mcs_map, b->vht_cap.vht_mcs.tx_mcs_map);
		l->rx_nss = max_t(u8, l->rx_nss, mcs_streams(l->vht_cap.vht_mcs.rx_mcs_map));
	}
	if (n->he && he && hn >= 21 && oh) {
		struct ieee80211_sta_he_cap *h = &l->he_cap;
		u32 m, p;
		memcpy(&h->he_cap_elem, he, 17);
		m = he_mcs_len(h->he_cap_elem.phy_cap_info);
		if (hn < 17 + m)
			return;
		memset(&h->he_mcs_nss_supp, 0xff, sizeof h->he_mcs_nss_supp);
		memcpy(&h->he_mcs_nss_supp, he + 17, m);
		h->he_mcs_nss_supp.rx_mcs_80 = mcs_map(h->he_mcs_nss_supp.rx_mcs_80, oh->he_mcs_nss_supp.tx_mcs_80);
		h->he_mcs_nss_supp.rx_mcs_160 = mcs_map(h->he_mcs_nss_supp.rx_mcs_160, oh->he_mcs_nss_supp.tx_mcs_160);
		if (hn > 17 + m) {
			p = ppe_len(h->he_cap_elem.phy_cap_info, he + 17 + m);
			memcpy(h->ppe_thres, he + 17 + m, min_t(u32, min_t(u32, p, 25), hn - 17 - m));
		}
		h->has_he = true;
		l->rx_nss = max_t(u8, l->rx_nss, mcs_streams(h->he_mcs_nss_supp.rx_mcs_80));
	}
	l->rx_nss = min_t(u8, l->rx_nss, (u8)hweight32(S.hw->wiphy->available_antennas_tx));
}

/* EDCA: from the access point's WMM element, else the standard's defaults [table 9-194] */
static bool edca(const u8 *ies, int len)
{
	/* BE, BK, VI, VO, as the element orders them */
	static const u8 ac[4] = { IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_VI, IEEE80211_AC_VO };
	static const struct ieee80211_tx_queue_params dflt[4] = { { 0, 15, 1023, 3 }, { 0, 15, 1023, 7 }, { 94, 7, 15, 2 }, { 47, 3, 7, 2 } };
	const struct element *e;
	const u8 *w = NULL;
	for_each_element_id(e, WLAN_EID_VENDOR_SPECIFIC, ies, len)
		if (e->datalen >= 24 && !memcmp(e->data, "\x00\x50\xf2\x02\x01\x01", 6))
			w = e->data + 8;
	for (int i = 0; i < 4; i++) {
		struct ieee80211_tx_queue_params p = dflt[i];
		if (w) {
			const u8 *r = w + 4 * i;
			p.aifs = max_t(u8, r[0] & 15, 2);
			p.cw_min = (u16)((1 << (r[1] & 15)) - 1);
			p.cw_max = (u16)((1 << (r[1] >> 4)) - 1);
			p.txop = get_unaligned_le16(r + 2);
		}
		S.hw->ops->conf_tx(S.hw, S.vif, 0, ac[i], &p);
	}
	return w != NULL;
}

static void purge_queues(void)
{
	for (int t = 0; S.sta && t < NTIDS; t++) {
		struct ieee80211_txq *q = S.sta->txq[t];
		if (!q)
			continue;
		skb_queue_purge(&q->q);
		if (q->scheduled)
			list_del(&q->sched);
		q->scheduled = false;
	}
	skb_queue_purge(&S.held);
	S.queued = 0;
}

static int sta_to(enum ieee80211_sta_state to)
{
	while (S.state != to) {
		enum ieee80211_sta_state next = to > S.state ? S.state + 1 : S.state - 1;
		int ret = S.hw->ops->sta_state(S.hw, S.vif, S.sta, S.state, next);
		if (ret && to > S.state)
			return ret;
		S.state = next;				/* on the way down there is no staying */
	}
	return 0;
}

static void key_free(struct ieee80211_key_conf *k)
{
	if (k)
		for (volatile u8 *p = k->key; p < k->key + k->keylen; )
			*p++ = 0;
	kfree(k);
}

static void key_off(struct ieee80211_key_conf **k, bool pairwise)
{
	struct ieee80211_key_conf *old = *k;
	if (old && !S.dead)
		S.hw->ops->set_key(S.hw, DISABLE_KEY, S.vif, pairwise ? S.sta : NULL, old);
	*k = NULL;
	key_free(old);
}

/* true once the card has finished a change of its address memory (which keys are in use) that was command SINCE or later. A second at most:
 * some 1 ms as a rule; going on too early loses the link, waiting only time: seen to take over 50 ms on a busy PC */
static bool card_done(u8 since)
{
	u64 end = rtw_os_now_ns() + NSEC_PER_SEC;
	for (int i = 1; !S.dead && !rtw_address_told(since) && rtw_os_now_ns() < end; i++) {
		rtw_os_sleep_us(1000);
		if (i % 8 == 0)
			rtw_lnx_receive_all();			/* its word may lie in the ring without an interrupt */
	}
	return !S.dead && rtw_address_told(since);
}

/* A key is replaced. Frames under the old one are still on their way through the card and its ring, and some wait in the block ack
 * windows. Their packet numbers are high, the new key's begin anew: were one of them looked at after that, every frame of the new
 * key would pass for a replay, and nothing came in any more. So the old key goes, the card says that it is gone, what came in under
 * it is handed on, and only then the numbers start again. Nothing under the new key can come in before the card has it */
static void old_key_out(struct ieee80211_key_conf **k, bool pairwise)
{
	struct ieee80211_key_conf *old = *k;
	u8 since = rtw_command_number(S.hw);
	if (!old)
		return;
	if (!S.dead)
		S.hw->ops->set_key(S.hw, DISABLE_KEY, S.vif, pairwise ? S.sta : NULL, old);
	if (!card_done(since) && !S.dead)
		rtw_os_log(RTW_LOG_NAME ": no answer to the removal of a key\n");
	rtw_os_sleep_us(2000);				/* (a frame may be a little behind that answer) */
	rtw_lnx_receive_all();
	for (int t = 0; t < NTIDS && pairwise; t++) {
		anx_reorder_flush(&S.rx_ba[t].r);
		drain(&S.rx_ba[t]);
	}
	*k = NULL;
	key_free(old);
}

/* REASON: said to the access point, 0: nothing. True: the card has to start anew. It kept frames, and their key goes: it was told to
 * send nothing more */
static bool leave(int reason)
{
	u8 body[2] = { (u8)reason, (u8)(reason >> 8) };
	bool anew, given;
	if (!S.sta && !S.ctx)
		return false;
	S.authorized = S.changing = false;
	S.keyless = S.ptk != NULL;
	purge_queues();
	anew = S.ptk && !S.dead && !card_empty() && (card_drop(), !card_empty());
	if (anew) {
		if (!rtw_mute(S.hw))
			S.dead = true;				/* then the key stays where it is */
		else
			rtw_os_sleep_us(10000);			/* what is on the air now ends */
	} else if (reason && !S.dead && !tx_mgmt(0x00c0, body, 2)) {
		/* the farewell comes last: after it the access point acknowledges nothing any more */
		card_empty();
		S.hw->ops->flush(S.hw, S.vif, BIT(IEEE80211_NUM_ACS) - 1, false);
	}
	rtw_work_cancel(&S.ba_work.work.w, false);	/* it isn't running: we hold the wiphy mutex */
	rtw_work_cancel(&S.sa_work.work.w, false);
	for (u8 t = 0; t < NTIDS; t++) {
		bool on = S.rx_ba[t].r.on;
		for (u32 i = 0; i < REORDER; i++)		/* nobody wants these any more */
			if (S.rx_ba[t].slot[i])
				kfree_skb(S.rx_ba[t].slot[i]);
		memset(&S.rx_ba[t], 0, sizeof S.rx_ba[t]);
		if (on && S.assoc && !S.dead)
			ampdu(IEEE80211_AMPDU_RX_STOP, t, 0, 0, false);
		if (S.tx_ba[t].state == BA_ON && S.assoc && !S.dead)
			ampdu(IEEE80211_AMPDU_TX_STOP_FLUSH, t, 0, 0, false);
		S.tx_ba[t].state = BA_NONE;
		S.tx_ba[t].tries = 0;
		S.tx_ba[t].late = 0;
	}
	skb_queue_purge(&S.mlme.q);
	if ((given = S.dead))
		rtw_given_up(S.hw, S.sta);		/* while the keys and the station are still there */
	key_off(&S.ptk, true);
	for (int i = 0; i < 4; i++)
		key_off(&S.gtk[i], false);
	S.secure = S.keyless = false;
	anx_pmf_start(&S.pmf, S.zero_mac, S.zero_mac, 0);	/* and the key for the management frames */
	memset(&S.sa, 0, sizeof S.sa);
	if (!S.dead) {
		if (S.sta)
			sta_to(IEEE80211_STA_NOTEXIST);
		S.vif->cfg.assoc = false;
		S.vif->cfg.aid = 0;
		if (S.assoc)
			S.hw->ops->vif_cfg_changed(S.hw, S.vif, BSS_CHANGED_ASSOC);
	}
	S.assoc = S.joined = false;
	S.vif->bss_conf.bssid = S.zero_mac;
	S.vif->bss_conf.he_support = false;
	S.vif->bss_conf.dtim_period = 0;
	memset(S.vif->cfg.ap_addr, 0, 6);
	if (!S.dead)
		S.hw->ops->link_info_changed(S.hw, S.vif, &S.vif->bss_conf, BSS_CHANGED_BSSID);
	channel_leave(&S.vif->bss_conf);
	if (S.dead && !given)				/* it died while we waited for it above */
		rtw_given_up(S.hw, S.sta);
	if (S.sta) {
		for (int t = 0; t < NTIDS; t++)
			kfree(S.sta->txq[t]);
		kfree(S.sta);
		S.sta = NULL;
	}
	S.state = IEEE80211_STA_NOTEXIST;
	return anew;
}

static struct ieee80211_txq *new_txq(struct ieee80211_sta *sta, u8 tid)
{
	struct ieee80211_txq *q = rtw_kzalloc(sizeof *q + (size_t)S.hw->txq_data_size);
	if (!q)
		return NULL;
	q->vif = S.vif;
	q->sta = sta;
	q->tid = tid;
	q->ac = tid_ac(tid);
	skb_queue_head_init(&q->q);
	return q;
}

/* the access point itself was heard on this channel: what turns "listen" into "may answer" */
static bool heard(const u8 *bssid, u32 freq)
{
	for (u32 i = 0; i < min_t(u32, S.nseen, SEEN_MAX); i++)
		if (S.seen[i].freq == freq && ether_addr_equal(S.seen[i].bssid, bssid))
			return true;
	return false;
}

static int join(const struct rtw_sta_bss *a)
{
	struct ieee80211_bss_conf *bc = &S.vif->bss_conf;
	struct ieee80211_supported_band *b;
	struct ieee80211_channel *c;
	const struct element *tim;
	struct net n;
	int ret;
	if (!S.started || S.dead)
		return -ENETDOWN;
	if (S.scanning)
		return -EBUSY;
	if (leave(0)) {
		ieee80211_restart_hw(S.hw);
		return -EIO;
	}
	c = channel_at((u32)ieee80211_channel_to_frequency(a->channel, a->channel > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ));
	if (!c || (a->bssid[0] & 1))
		return -EINVAL;
	if ((c->flags & IEEE80211_CHAN_NO_IR) && !heard(a->bssid, c->center_freq))
		return -ENOENT;
	b = S.hw->wiphy->bands[c->band];
	network(&n, c, a->ies, (int)a->ies_len);
	S.ctx = rtw_kzalloc(sizeof *S.ctx + (size_t)S.hw->chanctx_data_size);
	S.sta = rtw_kzalloc(sizeof *S.sta + (size_t)S.hw->sta_data_size);
	if (!S.ctx || !S.sta)
		goto nomem;
	for (u8 t = 0; t < NTIDS; t++)
		if (!(S.sta->txq[t] = new_txq(S.sta, t)))
			goto nomem;
	S.ctx->def.chan = c;
	S.ctx->def.center_freq1 = n.center;
	S.ctx->def.width = n.mhz == 160 ? NL80211_CHAN_WIDTH_160 : n.mhz == 80 ? NL80211_CHAN_WIDTH_80 : n.mhz == 40 ? NL80211_CHAN_WIDTH_40 :
	    n.ht ? NL80211_CHAN_WIDTH_20 : NL80211_CHAN_WIDTH_20_NOHT;
	S.ctx->min_def = S.ctx->ap = S.ctx->def;
	bc->chanreq.oper = bc->chanreq.ap = S.ctx->def;
	bc->beacon_int = a->beacon_int ? a->beacon_int : 100;
	tim = cfg80211_find_elem(WLAN_EID_TIM, a->ies, (int)a->ies_len);
	bc->dtim_period = tim && tim->datalen >= 2 && tim->data[1] ? tim->data[1] : 1;
	bc->basic_rates = rate_bits(b, a->ies, (int)a->ies_len, true);
	bc->use_short_slot = c->band == NL80211_BAND_5GHZ || (a->capability & 0x0400);
	if ((ret = channel_take(bc)))
		goto fail;
	memcpy(S.sta->addr, a->bssid, 6);
	memcpy(S.sta->deflink.addr, a->bssid, 6);
	S.sta->deflink.sta = S.sta;
	S.sta->link[0] = &S.sta->deflink;
	S.sta->vif = S.vif;
	S.sta->deflink.rx_nss = 1;
	S.sta->deflink.supp_rates[c->band] = rate_bits(b, a->ies, (int)a->ies_len, false);
	bc->bssid = S.sta->addr;
	memcpy(S.vif->cfg.ap_addr, a->bssid, 6);
	S.hw->ops->link_info_changed(S.hw, S.vif, bc, BSS_CHANGED_BSSID | BSS_CHANGED_ERP_SLOT);
	if ((ret = sta_to(IEEE80211_STA_NONE)))
		goto fail;
	memset(S.seq_tid, 0, sizeof S.seq_tid);
	memset(S.last_sc, 0xff, sizeof S.last_sc);
	anx_replay_row_anew(&S.row);
	S.numbers_lost = false;
	S.stopped = false;
	S.joined = true;
	return 0;
nomem:
	ret = -ENOMEM;
	kfree(S.ctx);
	S.ctx = NULL;
fail:
	leave(0);					/* (there was no key yet) */
	return ret;
}

static int associated(u16 aid, const u8 *ies, int len)
{
	struct ieee80211_bss_conf *bc = &S.vif->bss_conf;
	struct ieee80211_supported_band *b;
	struct net n;
	int ret;
	if (!S.joined || S.state != IEEE80211_STA_AUTH)
		return -ENOTCONN;
	b = S.hw->wiphy->bands[S.ctx->def.chan->band];
	network(&n, S.ctx->def.chan, ies, len);
	/* the channel was chosen from the beacon; the response may only offer less */
	n.mhz = min_t(u32, n.mhz, width_mhz(S.ctx->def.width));
	sta_caps(&S.sta->deflink, &n, b, ies, len);
	S.sta->aid = aid & 0x3fff;
	S.vif->cfg.aid = aid & 0x3fff;
	bc->he_support = S.sta->deflink.he_cap.has_he;
	bc->he_bss_color.color = n.color;
	bc->he_bss_color.enabled = n.color_on;
	bc->he_oper.params = n.he_params;
	S.sta->wme = edca(ies, len);
	if ((ret = sta_to(IEEE80211_STA_ASSOC)))
		return ret;
	S.vif->cfg.assoc = true;
	S.assoc = true;
	S.hw->ops->vif_cfg_changed(S.hw, S.vif, BSS_CHANGED_ASSOC);
	S.hw->ops->link_info_changed(S.hw, S.vif, bc, BSS_CHANGED_ERP_SLOT | BSS_CHANGED_HE_BSS_COLOR | BSS_CHANGED_CQM);
	return S.dead ? -EIO : 0;
}

/* ---- what the backend calls ---- */
#define ENTER() do { rtw_os_lock(); wiphy_lock(rtw_wiphy); } while (0)
#define LEAVE() do { wiphy_unlock(rtw_wiphy); rtw_os_unlock(); } while (0)

extern const struct pci_driver *const rtw_pci_driver_rtw89_8852ce_driver, *const rtw_pci_driver_rtw89_8852ae_driver;

int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice,
    const struct rtw_sta_events *ev, void *ctx)
{
	const struct pci_driver *all[] = { rtw_pci_driver_rtw89_8852ce_driver, rtw_pci_driver_rtw89_8852ae_driver };
	const struct pci_device_id *id = NULL;
	int ret = -ENODEV;
	rtw_os_lock();
	memset(&S, 0, sizeof S);
	S.ev = *ev;
	S.evctx = ctx;
	S.pdev = (struct pci_dev){ .dev = { .os = os, .name = "rtw89" }, .vendor = vendor, .device = device,
		.subsystem_vendor = subvendor, .subsystem_device = subdevice, .os = os };
	for (unsigned i = 0; i < ARRAY_SIZE(all) && !(id && id->vendor); i++)	/* (an empty row ends each table) */
		for (id = all[i]->id_table, S.drv = all[i]; id && id->vendor; id++)
			if (id->vendor == vendor && id->device == device)
				break;
	if (id && id->vendor)
		ret = S.drv->probe(&S.pdev, id);
	if (ret || !S.registered) {
		S.drv = NULL;
		rtw_napi_forget();
		rtw_devm_free_all();
	}
	rtw_os_unlock();
	return ret;
}

void rtw_sta_remove(void)
{
	rtw_sta_stop();
	rtw_os_lock();
	if (S.drv)
		S.drv->remove(&S.pdev);
	S.drv = NULL;
	rtw_works_forget(&S, sizeof S);			/* the next probe wipes it */
	rtw_napi_forget();
	rtw_devm_free_all();
	rtw_os_unlock();
}

void rtw_sta_info(uint8_t mac[6], char fw[32], unsigned *bands)
{
	rtw_os_lock();
	*bands = 0;
	if (S.hw) {
		memcpy(mac, S.vif ? S.vif->addr : S.hw->wiphy->perm_addr, 6);
		memcpy(fw, S.hw->wiphy->fw_version, 32);
		for (int b = 0; b < 2; b++)
			*bands |= S.hw->wiphy->bands[b] ? 1u << b : 0;
	}
	rtw_os_unlock();
}

static void vif_free(void)
{
	if (S.vif) {
		rtw_works_forget(S.vif, sizeof *S.vif + (size_t)S.hw->vif_data_size);
		kfree(S.vif->txq);
	}
	kfree(S.vif);
	S.vif = NULL;
}

int rtw_sta_start(const uint8_t mac[6])
{
	unsigned int flags = 0;
	int ret;
	ENTER();
	ret = S.started ? 0 : -ENOMEM;
	if (S.started || !S.registered)
		goto out;
	S.vif = rtw_kzalloc(sizeof *S.vif + (size_t)S.hw->vif_data_size);
	if (!S.vif)
		goto out;
	memcpy(S.vif->addr, mac ? mac : S.hw->wiphy->perm_addr, 6);
	S.vif->type = NL80211_IFTYPE_STATION;
	memcpy(S.vif->bss_conf.addr, S.vif->addr, 6);
	S.vif->bss_conf.vif = S.vif;
	S.vif->bss_conf.bssid = S.zero_mac;
	S.vif->link_conf[0] = &S.vif->bss_conf;
	if (!(S.vif->txq = new_txq(NULL, 0))) {
		vif_free();
		goto out;
	}
	S.dead = S.want_start = false;
	S.stopped = false;
	if ((ret = S.hw->ops->start(S.hw))) {
		vif_free();
		goto out;
	}
	if ((ret = S.hw->ops->add_interface(S.hw, S.vif))) {
		S.hw->ops->stop(S.hw, false);
		vif_free();
		goto out;
	}
	S.started = true;
	S.silent_at = 0;
	S.hold = S.keyless = S.changing = S.capped = false;
	S.in_flight = 0;
	anx_tx_meter_init(&S.meter, CARD_MAX);
	S.nseen = 0;						/* a new start has heard nothing yet */
	rtw_watch_start(S.hw);
	S.hw->ops->configure_filter(S.hw, 0, &flags, 0);
	edca(NULL, 0);
out:
	LEAVE();
	return ret;
}

void rtw_sta_stop(void)
{
	rtw_os_lock();
	if (S.hw && S.started) {
		wiphy_lock(rtw_wiphy);
		scan_stop();
		if (S.scanning) {
			rtw_work_cancel(&S.scan_work.work.w, false);
			scan_finish(-ECANCELED);
		}
		leave(0);
		rtw_work_cancel(&S.ba_work.work.w, false);
		rtw_work_cancel(&S.sa_work.work.w, false);
		rtw_work_cancel(&S.reorder_work.work.w, false);
		S.hw->ops->remove_interface(S.hw, S.vif);
		S.started = false;
		S.hw->ops->stop(S.hw, false);
		vif_free();
		wiphy_unlock(rtw_wiphy);
	}
	rtw_os_unlock();
}

/* The silence is measured by the clock, which goes on while the PC stands still, and then what the firmware said is still unread. So one
 * look is not enough: what came is read before the next */
static bool silent_twice(void)
{
	u64 now = rtw_os_now_ns();
	if (!rtw_firmware_silent(S.hw)) {
		S.silent_at = 0;
		return false;
	}
	if (!S.silent_at)
		S.silent_at = now;
	return now - S.silent_at >= NSEC_PER_SEC / 2;
}

void rtw_sta_poll(void)
{
	ENTER();
	/* (while it runs, the driver looks by itself every two seconds.) A card that was given up and is stopped is looked at too: this is the
	 * only way back for one that stands still for the switch */
	if (S.registered && (!S.dead || !S.started) && S.hw->ops->rfkill_poll)
		S.hw->ops->rfkill_poll(S.hw);
	if (S.started && !S.dead && silent_twice()) {
		rtw_os_log(RTW_LOG_NAME ": the firmware has stopped answering\n");
		ieee80211_restart_hw(S.hw);
	}
	if (S.started && !S.dead)
		look_after();
	if (S.started && !S.dead) {
		listen_for_ap();
		if (S.assoc && anx_replay_row_second(&S.row))
			S.numbers_lost = true;
	}
	LEAVE();
}

/* true, once: every frame from the access point is refused as sent before. The link has to be made anew */
/* a driver's own word that its card has to be started anew, or no longer (rtw88: rtw_check_answers) */
void rtw_want_start(bool want) { S.want_start = want; }
int rtw_sta_start_anew(void)
{
	bool want;
	ENTER();
	want = S.started && !S.dead && S.want_start;
	LEAVE();
	return want;
}
int rtw_sta_numbers_lost(void)
{
	bool lost;
	ENTER();
	lost = S.numbers_lost;
	S.numbers_lost = false;
	LEAVE();
	return lost;
}

int rtw_sta_radio_off(void) { return S.rfkill; }


int rtw_sta_scan(const struct rtw_sta_scan *q) { int r; ENTER(); r = scan_start(q); LEAVE(); return r; }
void rtw_sta_scan_abort(void) { ENTER(); scan_stop(); LEAVE(); }
int rtw_sta_join(const struct rtw_sta_bss *b) { int r; ENTER(); r = join(b); LEAVE(); return r; }

int rtw_sta_leave(int reason)
{
	bool anew;
	rtw_os_lock();
	for (int i = 0; S.hold && i < 200; i++)			/* a scan holds frames back; it has been told to end */
		rtw_os_sleep_us(10000);
	rtw_os_unlock();
	ENTER();
	anew = S.vif && leave(reason);
	LEAVE();
	return anew;
}

int rtw_sta_waiting(void)
{
	int n;
	ENTER();
	if (S.joined && !S.hold)
		settle();
	n = !S.joined ? 0 : S.hold ? -1 : (int)(S.in_flight + S.held.qlen);
	LEAVE();
	return n;
}

void rtw_sta_wait_begin(void) { rtw_os_lock(); memset(&S.wait, 0, sizeof S.wait); S.changing = S.joined; rtw_os_unlock(); }
void rtw_sta_drop(void) { ENTER(); if (S.joined && !S.hold) card_drop(); LEAVE(); }

int rtw_sta_authenticated(void)
{
	int r;
	ENTER();
	r = S.joined ? sta_to(IEEE80211_STA_AUTH) : -ENOTCONN;
	LEAVE();
	return r;
}

int rtw_sta_associated(uint16_t aid, const uint8_t *ies, size_t n) { int r; ENTER(); r = associated(aid, ies, (int)n); LEAVE(); return r; }

int rtw_sta_authorize(void)
{
	int r;
	ENTER();
	r = S.assoc ? sta_to(IEEE80211_STA_AUTHORIZED) : -ENOTCONN;
	S.authorized = !r;
	LEAVE();
	return r;
}

int rtw_sta_assoc_body(uint8_t *out, size_t size, const uint8_t *ssid, size_t ssid_len, const uint8_t *extra, size_t extra_len)
{
	static const u8 wmm[7] = { 0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00 };
	const struct ieee80211_supported_band *b;
	struct out o = { out, 0, size, false };
	bool ht, vht;
	u8 fixed[4];
	rtw_os_lock();
	if (!S.joined || ssid_len > IEEE80211_MAX_SSID_LEN) {
		rtw_os_unlock();
		return -ENOTCONN;
	}
	b = S.hw->wiphy->bands[S.ctx->def.chan->band];
	/* ESS, privacy with keys, short preamble in 2.4 GHz, short slot; then the listen interval */
	put_unaligned_le16((u16)(0x0001 | (extra_len ? 0x0010 : 0) | (b->band == NL80211_BAND_2GHZ ? 0x0420 : 0)), fixed);
	put_unaligned_le16(10, fixed + 2);
	put(&o, fixed, 4);
	put_elem(&o, WLAN_EID_SSID, ssid, ssid_len);
	put_rates(&o, b);
	put(&o, extra, extra_len);
	ht = S.ctx->def.width != NL80211_CHAN_WIDTH_20_NOHT;
	vht = ht && b->band == NL80211_BAND_5GHZ;
	put_caps(&o, b, ht, vht, ht);
	put_elem(&o, WLAN_EID_VENDOR_SPECIFIC, wmm, sizeof wmm);
	rtw_os_unlock();
	return o.over ? -ENOSPC : (int)o.n;
}

int rtw_sta_set_key(int pairwise, unsigned idx, const uint8_t key[16], const uint8_t rsc[6])
{
	struct ieee80211_key_conf *k, **slot;
	int ret = -ENOTCONN;
	u8 since;
	ENTER();
	if (!S.assoc || idx > 3 || (pairwise && idx))
		goto out;
	slot = pairwise ? &S.ptk : &S.gtk[idx];
	ret = -ENOMEM;
	if (!(k = rtw_kzalloc(sizeof *k + 16)))
		goto out;
	k->cipher = WLAN_CIPHER_SUITE_CCMP;
	k->keyidx = (s8)idx;
	k->link_id = -1;
	k->keylen = 16;
	k->iv_len = 8;
	k->icv_len = 8;
	k->flags = pairwise ? IEEE80211_KEY_FLAG_PAIRWISE : 0;
	memcpy(k->key, key, 16);
	S.secure |= pairwise;
	S.keyless |= pairwise && S.ptk;
	old_key_out(slot, pairwise);
	anx_ccmp_replay_reset(pairwise ? &S.rx_ptk : &S.rx_gtk[idx], rsc ? anx_ccmp_pn_le(rsc) : 0);
	S.keyless |= pairwise;
	since = rtw_command_number(S.hw);
	ret = S.hw->ops->set_key(S.hw, SET_KEY, S.vif, pairwise ? S.sta : NULL, k);
	if (ret)
		key_free(k);
	else
		*slot = k;					/* (frames under it may come at once) */
	/* nothing is sent before the card has it. A firmware that never says so is taken at its silence */
	if (!ret && pairwise && !card_done(since)) {
		rtw_os_log(RTW_LOG_NAME ": no answer to a new key\n");
		if (rtw_address_speaks() || S.dead)
			ret = -ETIMEDOUT;
	}
	if (pairwise) {
		if (!ret)
			anx_pmf_keyed(&S.pmf);
		S.keyless = ret != 0;
		S.changing = false;
	}
	if (!S.stopped)
		ieee80211_wake_queues(S.hw);
out:
	LEAVE();
	return ret;
}

int rtw_sta_protect(void)
{
	int r = -ENOTCONN;
	ENTER();
	if (S.joined && !S.ptk) {
		anx_pmf_start(&S.pmf, S.vif->addr, S.sta->addr, 1);
		S.sta->mfp = true;		/* (for drivers that tell the card with the association) */
		r = 0;
	}
	LEAVE();
	return r;
}

int rtw_sta_set_mgmt_key(unsigned kid, const uint8_t key[16], const uint8_t ipn[6])
{
	int r = -1;
	ENTER();
	if (S.joined && S.pmf.on)
		r = anx_pmf_set_igtk(&S.pmf, kid, ipn, key, 16);
	LEAVE();
	return r;
}

int rtw_sta_tx_mgmt(uint16_t fc, const uint8_t *body, size_t len) { int r; ENTER(); r = tx_mgmt(fc, body, len); LEAVE(); return r; }

int rtw_sta_tx(const uint8_t *eth, size_t len)
{
	int r;
	rtw_os_lock();
	r = tx_eth(eth, len);
	rtw_os_unlock();
	return r;
}

void rtw_sta_get(struct rtw_sta_state *s)
{
	rtw_os_lock();
	if (S.joined && S.assoc && S.hw->ops->sta_statistics) {
		struct station_info i = { 0 };
		S.hw->ops->sta_statistics(S.hw, S.vif, S.sta, &i);
		S.st.tx_rate_100k = cfg80211_calculate_bitrate(&i.txrate);
	}
	*s = S.st;
	s->width_mhz = S.ctx ? (u16)width_mhz(S.ctx->def.width) : 0;
	rtw_os_unlock();
}
