/*
 * ath10k_sta.c: rtw89's station code (../rtw89/rtw89_sta.c) for this backend, with two things put in between.
 * Once it has given a card up, for whatever reason, it frees the station without a word to the driver. ath10k has pointers to it in its
 * peers and in every frame on its way, so it hears of it first: the "fatal" event is what every such end has in common, but for a card
 * that can't be muted (rtw_mute() in ath10k_card.c sees to that).
 * And ath10k wants to know what the network's beacon said (is there an RSN element: then the firmware holds frames back until the keys are
 * in), which mac80211 would look up in its list of networks.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#undef rtw_sta_probe
#undef rtw_sta_join
#define rtw_sta_probe a10_sta_probe_shared
#define rtw_sta_join a10_sta_join_shared
#define rtw_given_up(hw, sta) ((void)0)		/* told by fatal() below */
#include "../rtw89/rtw89_sta.c"
#undef rtw_sta_probe
#undef rtw_sta_join
#define rtw_sta_probe a10_rtw_sta_probe
#define rtw_sta_join a10_rtw_sta_join

void ath10k_given_up(struct ieee80211_hw *hw);
int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, const struct rtw_sta_events *ev, void *ctx);

static struct { void (*fatal)(void *ctx); void *ctx; } told;
static void fatal(void *ctx)
{
	(void)ctx;
	ath10k_given_up(S.hw);
	if (told.fatal)
		told.fatal(told.ctx);
}

int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, const struct rtw_sta_events *ev, void *ctx)
{
	struct rtw_sta_events mine = *ev;
	told.fatal = ev->fatal;
	told.ctx = ctx;
	mine.fatal = fatal;
	return a10_sta_probe_shared(os, vendor, device, subvendor, subdevice, &mine, ctx);
}

/* ---- the network's own words ---- */
#define IES_MAX 1536
static struct { u16 capability; bool known; struct cfg80211_bss bss; union { struct cfg80211_bss_ies head; u8 raw[sizeof(struct cfg80211_bss_ies) + IES_MAX]; } ies; } net;

int rtw_sta_join(const struct rtw_sta_bss *b);
int rtw_sta_join(const struct rtw_sta_bss *b)
{
	rtw_os_lock();
	net.known = b->ies_len <= IES_MAX;	/* (no beacon is longer than a frame of 1,500 bytes or so) */
	if (net.known) {
		memcpy(net.bss.bssid, b->bssid, 6);
		memcpy(net.ies.head.data, b->ies, b->ies_len);
		net.ies.head.len = (int)b->ies_len;
		net.bss.ies = &net.ies.head;
		net.capability = b->capability;
	}
	rtw_os_unlock();
	return net.known ? a10_sta_join_shared(b) : -EINVAL;
}

struct cfg80211_bss *ath10k_joining(struct ieee80211_hw *hw, const u8 *bssid);
struct cfg80211_bss *ath10k_joining(struct ieee80211_hw *hw, const u8 *bssid)
{
	(void)hw;
	return net.known && ether_addr_equal(net.bss.bssid, bssid) ? &net.bss : NULL;
}
const u8 *ieee80211_bss_get_ie(struct cfg80211_bss *b, u8 id);
const u8 *ieee80211_bss_get_ie(struct cfg80211_bss *b, u8 id)
{
	return (const u8 *)cfg80211_find_elem(id, b->ies->data, b->ies->len);
}

/* ERP element (802.11-2024, 9.4.2.10): bit 1 use protection, bit 2 long preambles only */
void ath10k_network_told(struct ieee80211_bss_conf *c);
void ath10k_network_told(struct ieee80211_bss_conf *c)
{
	const struct element *e = net.known ? cfg80211_find_elem(42, net.ies.head.data, net.ies.head.len) : NULL;
	u8 erp = e && e->datalen ? e->data[0] : 0;
	c->assoc_capability = net.capability;
	c->use_cts_prot = erp & BIT(1);
	c->use_short_preamble = (net.capability & BIT(5)) && !(erp & BIT(2));
}
