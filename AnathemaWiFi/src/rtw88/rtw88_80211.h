/*
 * rtw88_80211.h: put before every file of this backend (-include): rtw89's OS and wireless declarations, and what rtw88 uses
 * beyond them. As there, constants come from IEEE 802.11-2024 and the rest is declared from its use in linux/; no
 * mac80211, cfg80211 or other Linux header was read. Numbers that never leave this kext are our own.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW88_80211_H
#define RTW88_80211_H
#include "rtw88_names.h"
/* Linux says so on every little-endian machine. Without it main.h silently lays out the fuses' transmit power and the conditions in the
 * register tables the other way round, and the tables' marks are taken for registers (test/rtw88 sees the writes) */
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "written for little-endian machines"
#endif
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif
#include "../rtw89/rtw89_80211.h"

/* A card that answers nonsense gives a reason to complain with every frame and every interrupt: not the whole log full of it */
void rtw_want_start(bool want);				/* rtw89_sta.c: this card has to be started anew */
bool rtw88_may_say(void);					/* rtw88_card.c */
#undef dev_err
#undef dev_warn
#undef WARN
#define dev_err(d, f, a...) ((void)(rtw88_may_say() && (rtw_os_log(RTW_LOG_NAME ": " f, ##a), 1)))
#define dev_warn dev_err
#define WARN(c, f, a...) ({ bool __w = !!(c); if (__w && rtw88_may_say()) rtw_os_log(RTW_LOG_NAME ": warning at %s:%d: " f, __func__, __LINE__, ##a); __w; })

/* ---- frames and capabilities ---- */
#define ieee80211_is_ctl(fc) (((fc) & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_CTL)
#define IEEE80211_MAX_DATA_LEN 2304
#define IEEE80211_MAX_MPDU_LEN_VHT_11454 11454
#define IEEE80211_HT_MPDU_DENSITY_2 4		/* the field's values: 2 and 16 microseconds */
#define IEEE80211_HT_MPDU_DENSITY_16 7
#define IEEE80211_VHT_MCS_SUPPORT_0_7 0
#define IEEE80211_VHT_MCS_SUPPORT_0_8 1
#define IEEE80211_VHT_CAP_SOUNDING_DIMENSIONS_SHIFT 16
enum { WLAN_CIPHER_SUITE_BIP_GMAC_128 = 0x000fac0b, WLAN_CIPHER_SUITE_BIP_GMAC_256 = 0x000fac0c, WLAN_CIPHER_SUITE_BIP_CMAC_256 = 0x000fac0d };
static inline bool cfg80211_ssid_eq(struct cfg80211_ssid *a, struct cfg80211_ssid *b)
{ return a && b && a->ssid_len == b->ssid_len && !memcmp(a->ssid, b->ssid, a->ssid_len); }
struct ieee80211_prep_tx_info { u16 duration; bool success; };
enum ieee80211_ac_numbers { RTW88_AC_FIRST, RTW88_AC_LAST = 3 };	/* the names are in an enum without one */
/* rtw88 wants the access category, rtw89 the traffic class (802.11-2024, 10.2.3.2: user priority to access category) */
#undef skb_get_queue_mapping
static inline u16 skb_get_queue_mapping(const struct sk_buff *s)
{
	static const u8 ac[8] = { IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_BK, IEEE80211_AC_BE, IEEE80211_AC_VI, IEEE80211_AC_VI, IEEE80211_AC_VO, IEEE80211_AC_VO };
	return ac[s->priority & 7];
}
enum { RX_FLAG_NO_PSDU = 0x100 };
enum { IEEE80211_CHAN_NO_80MHZ = 0x100 };
enum { BSS_CHANGED_BEACON_INT = 0x10000, BSS_CHANGED_BEACON_ENABLED = 0x20000 };
enum nl80211_dfs_regions { NL80211_DFS_UNSET, NL80211_DFS_FCC, NL80211_DFS_ETSI, NL80211_DFS_JP };
/* The driver's own notes in a packet, in the last two of driver_data[8]: behind everything `control' and `status' have */
struct rtw88_tx_note { u64 v[2]; };
#define RTW88_TX_NOTE(info) ((struct rtw88_tx_note *)(void *)&(info)->driver_data[6])
_Static_assert(offsetof(struct ieee80211_tx_info, control.flags) + 4 <= offsetof(struct ieee80211_tx_info, driver_data[6]), "notes over control");
_Static_assert(offsetof(struct ieee80211_tx_info, status.ampdu_len) < offsetof(struct ieee80211_tx_info, driver_data[6]), "notes over status");

/* ---- calls into the station code ---- */
struct sk_buff *ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *q);
void ieee80211_stop_queue(struct ieee80211_hw *hw, int ac); void ieee80211_wake_queue(struct ieee80211_hw *hw, int ac);
struct ieee80211_sta *rtw88_station(void);		/* while rtw88 knows it (sta_add) */
static inline struct ieee80211_sta *ieee80211_find_sta_by_ifaddr(struct ieee80211_hw *hw, const u8 *addr, const u8 *own)
{ struct ieee80211_sta *s = rtw88_station(); (void)hw; (void)own; return s && ether_addr_equal(s->addr, addr) ? s : NULL; }

/* ---- locks, waiting, timers ---- */
/* rtw88 holds this one while it sleeps, unlike the spin locks: so it has to be real */
struct rtw88_mutex { void *owner; };
#define mutex rtw88_mutex
#define mutex_init(m) ((void)((m)->owner = NULL))
#define mutex_destroy(m) ((void)(m))
void mutex_lock(struct rtw88_mutex *m); void mutex_unlock(struct rtw88_mutex *m);
typedef struct { int unused; } wait_queue_head_t;
#define init_waitqueue_head(w) ((void)(w))
#define wake_up(w) rtw_os_wake(w)
#define wait_event_timeout(w, cond, ms) ({ u64 __end = rtw_os_now_ns() + (u64)(ms) * 1000000; bool __c; \
	while (!(__c = !!(cond))) { u64 __now = rtw_os_now_ns(); if (__now >= __end) break; rtw_os_wait(&(w), __end - __now); } \
	(long)__c; })
struct timer_list { struct work_struct work; };
#define timer_setup(t, f, fl) rtw_work_init(&(t)->work, (work_func_t)(void *)(f), 0)
#define mod_timer(t, j) ((void)rtw_work_queue(&(t)->work, (unsigned long)max_t(long, 0, (long)((j) - jiffies)), true))
#define timer_delete_sync(t) rtw_work_cancel(&(t)->work, true)
#define timer_container_of(v, t, f) container_of(t, __typeof__(*(v)), f)
static inline int atomic_dec_if_positive(atomic_t *a) { int n = a->v - 1; if (n >= 0) a->v = n; return n; }

/* ---- the rest ---- */
#define to_pci_dev(d) container_of(d, struct pci_dev, dev)
#define pci_set_power_state(p, s) ((void)(p))	/* the front end does it */
#define dmi_check_system(t) ((void)(t), 0)
#define dev_kfree_skb_irq(s) kfree_skb(s)
#define __le16_to_cpu(x) le16_to_cpu(x)
#define bcd2bin(x) (((x) & 15) + ((x) >> 4) * 10)
#define print_hex_dump(...) ((void)0)
struct seq_file;
#define devm_kmemdup_array(d, p, n, size, g) rtw_devm(d, p, (size_t)(n) * (size))
#define eth_random_addr rtw88_random_addr
static inline void rtw88_random_addr(u8 *a)
{ u32 r[2] = { get_random_u32(), get_random_u32() }; memcpy(a, r, 6); a[0] = (u8)((a[0] & 0xfe) | 2); }	/* not a group, locally given */
#define is_valid_ether_addr(a) (!is_multicast_ether_addr(a) && !is_zero_ether_addr(a))
int strncmp(const char *a, const char *b, size_t n);
/* the files are in the kext or on the disk already, both without linux-firmware's folder ("rtw88/", or "rtlwifi/" for the
 * 8723BE's): nothing to wait for */
static inline int rtw88_firmware_now(const char *name, struct device *d, void *ctx, void (*done)(const struct firmware *, void *))
{
	const struct firmware *fw = NULL;
	const char *file = name;
	for (const char *c = name; *c; c++)
		if (*c == '/')
			file = c + 1;
	if (request_firmware(&fw, file, d))
		fw = NULL;
	done(fw, ctx);
	return 0;
}
#define request_firmware_nowait(m, uevent, name, d, g, ctx, done) rtw88_firmware_now(name, d, ctx, done)
/* one antenna only, for the sake of Bluetooth: the station code has no action frame for it, and the rates see to it */
enum { IEEE80211_SMPS_OFF, IEEE80211_SMPS_STATIC };
#define ieee80211_request_smps(v, link, mode) ((void)(v))

/* rtw88 is written for mac80211's older calls: its table has a type of its own, and rtw88_mac.c puts one of rtw89's in front */
#define RTW88_SAME(f) __typeof__(((struct ieee80211_ops *)NULL)->f) f
struct rtw88_mac_ops {
	RTW88_SAME(add_chanctx); RTW88_SAME(remove_chanctx); RTW88_SAME(change_chanctx); RTW88_SAME(switch_vif_chanctx);
	RTW88_SAME(tx); RTW88_SAME(wake_tx_queue); RTW88_SAME(start); RTW88_SAME(stop); RTW88_SAME(config); RTW88_SAME(add_interface);
	RTW88_SAME(remove_interface); RTW88_SAME(change_interface); RTW88_SAME(configure_filter); RTW88_SAME(start_ap); RTW88_SAME(stop_ap);
	RTW88_SAME(conf_tx); RTW88_SAME(set_tim); RTW88_SAME(set_key); RTW88_SAME(ampdu_action); RTW88_SAME(sw_scan_start); RTW88_SAME(sw_scan_complete);
	RTW88_SAME(set_rts_threshold); RTW88_SAME(sta_statistics); RTW88_SAME(flush); RTW88_SAME(set_bitrate_mask); RTW88_SAME(set_antenna);
	RTW88_SAME(get_antenna); RTW88_SAME(reconfig_complete); RTW88_SAME(hw_scan); RTW88_SAME(rfkill_poll); RTW88_SAME(cancel_hw_scan); RTW88_SAME(link_sta_rc_update);
	RTW88_SAME(set_sar_specs);
	void (*bss_info_changed)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, u64 changed);
	int (*sta_add)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *);
	int (*sta_remove)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *);
	void (*mgd_prepare_tx)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_prep_tx_info *);
	bool (*can_aggregate_in_amsdu)(struct ieee80211_hw *, struct sk_buff *head, struct sk_buff *s);
};
struct ieee80211_hw *rtw88_alloc_hw(size_t priv, const struct rtw88_mac_ops *ops);
void rtw88_tx_status(struct ieee80211_hw *hw, struct sk_buff *s);	/* probes of our own scan stay in this backend */
void rtw88_free_txskb(struct ieee80211_hw *hw, struct sk_buff *s);
#ifndef RTW88_EXTRA_C
#define ieee80211_ops rtw88_mac_ops
#undef rtw_sta_remove			/* Realtek has one, and the station code another */
#define rtw_sta_remove rtw88_core_sta_remove
#undef rtw_first_sta
#undef ieee80211_find_sta
#undef ieee80211_iterate_stations_atomic
#define rtw_first_sta(hw) rtw88_station()
#define ieee80211_find_sta(vif, addr) ((void)(vif), ieee80211_find_sta_by_ifaddr(NULL, addr, NULL))
#define ieee80211_iterate_stations_atomic(hw, f, arg) do { struct ieee80211_sta *s__ = rtw88_station(); if (s__) f(arg, s__); } while (0)
#undef ieee80211_alloc_hw
#define ieee80211_alloc_hw rtw88_alloc_hw
#undef ieee80211_tx_status_irqsafe
#define ieee80211_tx_status_irqsafe(h, s) rtw88_tx_status(h, s)
#undef ieee80211_free_txskb
#define ieee80211_free_txskb rtw88_free_txskb
#endif
#endif
