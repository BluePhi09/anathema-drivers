/*
 * ath10k_80211.h: put before every file of this backend (-include): rtw89's OS and wireless declarations, and what ath10k uses
 * beyond them. As there, constants come from IEEE 802.11-2024 and the rest is declared from its use in athk/; no
 * mac80211, cfg80211 or other Linux header was read. Numbers that never leave this kext are our own.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ATH10K_80211_H
#define ATH10K_80211_H
/* the driver's files hold a Linux and a FreeBSD branch in many places; the compiler of a kext names neither system, and whole messages would fall out without a word */
#define ATH10K_LINUX 1
#include "ath10k_names.h"
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "written for little-endian machines"
#endif
#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif
#include "../rtw89/rtw89_80211.h"

/* ---- locks, waiting, timers (as ../rtw88/rtw88_80211.h) ---- */
struct ath10k_mutex { void *owner; };
#define mutex ath10k_mutex
#define mutex_init(m) ((void)((m)->owner = NULL))
#define mutex_destroy(m) ((void)(m))
void mutex_lock(struct ath10k_mutex *m); void mutex_unlock(struct ath10k_mutex *m);
typedef struct { int unused; } wait_queue_head_t;
#define init_waitqueue_head(w) ((void)(w))
#define wake_up(w) rtw_os_wake(w)
#define wait_event_timeout(w, cond, ms) ({ u64 __end = rtw_os_now_ns() + (u64)(ms) * 1000000; bool __c; \
	while (!(__c = !!(cond))) { u64 __now = rtw_os_now_ns(); if (__now >= __end) break; rtw_os_wait(&(w), __end - __now); } \
	(long)(__c ? 1 + (long)((__end - min_t(u64, __end, rtw_os_now_ns())) / 1000000) : 0); })
struct timer_list { struct work_struct work; };
#define timer_setup(t, f, fl) rtw_work_init(&(t)->work, (work_func_t)(void *)(f), 0)
#define mod_timer(t, j) ((void)rtw_work_queue(&(t)->work, (unsigned long)max_t(long, 0, (long)((j) - jiffies)), true))
#define timer_delete_sync(t) rtw_work_cancel(&(t)->work, true)
#define timer_container_of(v, t, f) container_of(t, __typeof__(*(v)), f)

/* ---- country rules (athk/regd.c) ---- */
enum nl80211_dfs_regions { NL80211_DFS_UNSET, NL80211_DFS_FCC, NL80211_DFS_ETSI, NL80211_DFS_JP };
enum { NL80211_RRF_NO_OFDM = 1, NL80211_RRF_NO_IR = 2 };
struct ieee80211_freq_range { u32 start_freq_khz, end_freq_khz, max_bandwidth_khz; };
struct ieee80211_power_rule { u32 max_antenna_gain, max_eirp; };
struct ieee80211_reg_rule { struct ieee80211_freq_range freq_range; struct ieee80211_power_rule power_rule; u32 flags, dfs_cac_ms; };
struct ieee80211_regdomain { u32 n_reg_rules; char alpha2[3]; enum nl80211_dfs_regions dfs_region; struct ieee80211_reg_rule reg_rules[]; };
#define MHZ_TO_KHZ(f) ((f) * 1000)
#define KHZ_TO_MHZ(f) ((f) / 1000)
#define REG_RULE(from, to, bw, gain, eirp, fl) { .freq_range = { (from) * 1000, (to) * 1000, (bw) * 1000 }, .power_rule = { (gain) * 100, (eirp) * 100 }, .flags = (fl) }

#define REGULATORY_CUSTOM_REG 0x100
#define REGULATORY_COUNTRY_IE_FOLLOW_POWER 0x200
const struct ieee80211_reg_rule *freq_reg_info(struct wiphy *w, u32 khz);
void wiphy_apply_custom_regulatory(struct wiphy *w, const struct ieee80211_regdomain *d);
#define reg_initiator_name(i) "?"
#define wiphy_read_of_freq_limits(w) ((void)(w))
struct ieee80211_channel *ieee80211_get_channel(struct wiphy *w, int mhz);

/* ---- numbers, bytes, errors ---- */
typedef u64 __be64; typedef u32 u_int32_t;
#define __cpu_to_le16(x) cpu_to_le16(x)
#define __cpu_to_le32(x) cpu_to_le32(x)
#define __cpu_to_le64(x) cpu_to_le64(x)
#define __le16_to_cpu(x) le16_to_cpu(x)
#define __le32_to_cpu(x) le32_to_cpu(x)
#define __le64_to_cpu(x) le64_to_cpu(x)
#define INT_MIN (-0x7fffffff - 1)
enum { ENOMEDIUM = 123, ENOSR = 63, EPROBE_DEFER = 517, ESHUTDOWN = 108, ECOMM = 70, ELNRNG = 48 };	/* ours: they only come back to us */
#define __ffs64(x) ((unsigned long)__builtin_ctzll(x))
#define is_power_of_2(x) ((x) && !((x) & ((x) - 1)))
#define roundup_pow_of_two(x) ((unsigned long)(x) <= 1 ? 1UL : 1UL << (64 - __builtin_clzl((unsigned long)(x) - 1)))
#define isascii(c) (((unsigned char)(c)) < 0x80)
#define atomic_add(n, a) ((void)__sync_add_and_fetch(&(a)->v, n))
#define time_before_eq(a, b) time_after_eq(b, a)
#define lockdep_assert_not_held(l) ((void)(l))
#define synchronize_net() synchronize_rcu()
#define schedule() ((void)0)
#define module_param(n, t, m)
#undef module_param_named
#define module_param_named(n, v, t, m)
#define module_init(f) int ath10k_module_start(void) { return f(); }
#define module_exit(f) void ath10k_module_stop(void) { f(); }
int ath10k_module_start(void); void ath10k_module_stop(void);
struct va_format;
#define KERN_DEBUG ""
#define KERN_ERR ""
#define printk(f, a...) rtw_os_log("ath10k: " f, ##a)
#define struct_group(name, ...) union { struct { __VA_ARGS__ }; struct { __VA_ARGS__ } name; }
struct timespec64 { s64 tv_sec; long tv_nsec; };
typedef struct { u8 b[16]; } guid_t;
#define UUID_STRING_LEN 36
static inline void ath10k_random(void *p, size_t n) { for (u8 *b = p; n; n--) *b++ = (u8)rtw_os_random(); }
#define get_random_bytes(p, n) ath10k_random(p, n)
#define eth_random_addr ath10k_random_addr
static inline void ath10k_random_addr(u8 *a) { ath10k_random(a, 6); a[0] = (u8)((a[0] & 0xfe) | 2); }	/* not a group, locally given */
#define is_valid_ether_addr(a) (!is_multicast_ether_addr(a) && !is_zero_ether_addr(a))
struct ethhdr { u8 h_dest[6], h_source[6]; __be16 h_proto; } __packed;
static inline size_t list_count_nodes(struct list_head *h) { size_t n = 0; for (struct list_head *e = h->next; e != h; e = e->next) n++; return n; }

/* ---- lists by number, tables by hash, a ring: ath10k_os.c ---- */
struct idr { void **slot; int size, next; };
void idr_init(struct idr *t); void idr_destroy(struct idr *t);
int idr_alloc(struct idr *t, void *p, int from, int to, gfp_t g);		/* a free number in [from, to), or -ENOSPC */
void *idr_find(struct idr *t, unsigned long id); void *idr_remove(struct idr *t, unsigned long id);
int idr_for_each(struct idr *t, int (*f)(int, void *, void *), void *arg);
#define idr_for_each_entry(t, p, id) for ((id) = 0; (id) < (t)->size; (id)++) if (((p) = idr_find(t, (unsigned long)(id))))
struct hlist_node { struct hlist_node *next, **back; };
struct hlist_head { struct hlist_node *first; };
#define DECLARE_HASHTABLE(n, bits) struct hlist_head n[1 << (bits)]
#define hash_init(t) memset(t, 0, sizeof(t))
#define ATH10K_HASH(t, key) (((u64)(key) * 0x9e3779b97f4a7c15ull >> 32) % ARRAY_SIZE(t))
#define hash_add(t, n, key) do { struct hlist_head *h__ = &(t)[ATH10K_HASH(t, key)]; struct hlist_node *n__ = (n); n__->next = h__->first; \
	if (n__->next) n__->next->back = &n__->next; h__->first = n__; n__->back = &h__->first; } while (0)
static inline void hash_del(struct hlist_node *n) { if (!n->back) return; *n->back = n->next; if (n->next) n->next->back = n->back; n->next = NULL; n->back = NULL; }
#define ATH10K_HENTRY(p, T, m) ({ struct hlist_node *p__ = (p); p__ ? container_of(p__, T, m) : (T *)NULL; })
#define hash_for_each_possible(t, e, m, key) for (e = ATH10K_HENTRY((t)[ATH10K_HASH(t, key)].first, __typeof__(*(e)), m); e; e = ATH10K_HENTRY((e)->m.next, __typeof__(*(e)), m))
#define hash_for_each_safe(t, i, n, e, m) for ((i) = 0; (i) < (int)ARRAY_SIZE(t); (i)++) \
	for (e = ATH10K_HENTRY((t)[i].first, __typeof__(*(e)), m); e && ({ n = (e)->m.next; 1; }); e = ATH10K_HENTRY(n, __typeof__(*(e)), m))
#define DECLARE_KFIFO_PTR(n, T) struct { T *at; u32 in, out, mask; } n
#define kfifo_alloc(f, count, g) ({ u32 n__ = (u32)roundup_pow_of_two(count); (f)->in = (f)->out = 0; (f)->mask = n__ - 1; \
	(f)->at = kcalloc(n__, sizeof(*(f)->at), g); (f)->at ? 0 : -ENOMEM; })
#define kfifo_free(f) do { kfree((f)->at); (f)->at = NULL; (f)->in = (f)->out = 0; } while (0)
#define kfifo_is_empty(f) ((f)->in == (f)->out)
#define kfifo_put(f, x) ({ bool r__ = (f)->at && (f)->in - (f)->out <= (f)->mask; if (r__) { (f)->at[(f)->in & (f)->mask] = (x); (f)->in++; } r__; })
#define kfifo_get(f, p) ({ bool r__ = !kfifo_is_empty(f); if (r__) { *(p) = (f)->at[(f)->out & (f)->mask]; (f)->out++; } r__; })

/* ---- packets ---- */
#define skb_queue_len_lockless(q) skb_queue_len(q)
#define skb_get(s) ((void)WARN_ON(1))		/* there is no count of users; only the way for SDIO and USB cards asks for one */
#define __skb_queue_purge(q) skb_queue_purge(q)
static inline void skb_queue_head(struct sk_buff_head *q, struct sk_buff *s)
{ s->prev = (struct sk_buff *)(void *)q; s->next = q->next; q->next->prev = s; q->next = s; q->qlen++; }
#define __skb_queue_head(q, s) skb_queue_head(q, s)
static inline struct sk_buff *skb_peek_tail(struct sk_buff_head *q) { return q->qlen ? q->prev : NULL; }
static inline struct sk_buff *skb_dequeue_tail(struct sk_buff_head *q)
{ struct sk_buff *s = skb_peek_tail(q); if (s) { s->prev->next = s->next; s->next->prev = s->prev; s->next = s->prev = NULL; q->qlen--; } return s; }
#define skb_copy_from_linear_data(s, to, n) memcpy(to, (s)->data, n)
#define skb_reset_tail_pointer(s) ((s)->len = 0)		/* (the end of the data is data + len here) */

/* ---- the machine: no device tree, no EEPROM of its own, no ACPI method for these cards ---- */
#define of_get_property(n, name, l) NULL
#define of_property_read_string(n, name, v) (-ENODATA)
#define of_property_read_string_index(n, name, i, v) (-ENODATA)
#define of_property_read_u32(n, name, v) (-ENODATA)
#define of_property_read_u8(n, name, v) (-ENODATA)
#define of_property_read_u8_array(n, name, v, l) (-ENODATA)
#define device_get_mac_address(d, a) (-ENODEV)
struct pm_qos_request { int unused; };
#define cpu_latency_qos_add_request(r, v) ((void)(r))
#define cpu_latency_qos_remove_request(r) ((void)(r))
struct gpio_led { int unused; };
struct led_classdev;
struct dmi_header { u8 type, length; u16 handle; };
int dmi_walk(void (*f)(const struct dmi_header *, void *), void *arg);	/* the SMBIOS table: the variant of the board data is in it */

/* ---- the bus ---- */
#define PCI_VDEVICE(v, id) .vendor = PCI_VENDOR_ID_##v, .device = (id), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
#define PCI_VENDOR_ID_ATHEROS 0x168c
#define PCI_VENDOR_ID_UBIQUITI 0x0777
#define PCI_EXP_LNKCTL_ASPMC 3
#define DMA_MAPPING_ERROR (~(dma_addr_t)0)
#define CHECKSUM_NONE 0
#define CHECKSUM_UNNECESSARY 1
#define CHECKSUM_PARTIAL 3
#define NETIF_F_HW_CSUM 1

/* ---- frames and capabilities (IEEE 802.11-2024) ---- */
enum { IEEE80211_CCMP_MIC_LEN = 8, IEEE80211_CCMP_256_HDR_LEN = 8, IEEE80211_CCMP_256_MIC_LEN = 16, IEEE80211_GCMP_HDR_LEN = 8, IEEE80211_GCMP_MIC_LEN = 16,
	IEEE80211_TKIP_IV_LEN = 8, IEEE80211_TKIP_ICV_LEN = 4, IEEE80211_WEP_IV_LEN = 4, IEEE80211_WEP_ICV_LEN = 4 };
#define IEEE80211_MAX_FRAME_LEN 2352
#define IEEE80211_SCTL_FRAG 0x000f
#define IEEE80211_QOS_CTL_A_MSDU_PRESENT 0x0080
#define IEEE80211_FCTL_MOREFRAGS_ 0x0400
#define IEEE80211_FCTL_RETRY_ 0x0800
#define ATH10K_IS(fc, type, sub) (((fc) & (IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == ((type) | (sub)))
#define ieee80211_has_morefrags(fc) (!!((fc) & IEEE80211_FCTL_MOREFRAGS_))
#define ieee80211_has_retry(fc) (!!((fc) & IEEE80211_FCTL_RETRY_))
#define ieee80211_is_action(fc) ATH10K_IS(fc, IEEE80211_FTYPE_MGMT, IEEE80211_STYPE_ACTION)
#define ieee80211_is_auth(fc) ATH10K_IS(fc, IEEE80211_FTYPE_MGMT, 0x00b0)
#define ieee80211_is_deauth(fc) ATH10K_IS(fc, IEEE80211_FTYPE_MGMT, 0x00c0)
#define ieee80211_is_disassoc(fc) ATH10K_IS(fc, IEEE80211_FTYPE_MGMT, 0x00a0)
#define ieee80211_is_data_present(fc) (((fc) & (IEEE80211_FCTL_FTYPE | 0x0040)) == IEEE80211_FTYPE_DATA)	/* the subtype's bit for "no data" */
/* (table 9-60: which address is the destination, which the source) */
static inline u8 *ieee80211_get_DA(struct ieee80211_hdr *h) { return h->frame_control & IEEE80211_FCTL_TODS ? h->addr3 : h->addr1; }
static inline u8 *ieee80211_get_SA(struct ieee80211_hdr *h)
{ if (!(h->frame_control & IEEE80211_FCTL_FROMDS)) return h->addr2; return h->frame_control & IEEE80211_FCTL_TODS ? h->addr4 : h->addr3; }
struct ieee80211_tim_ie { u8 dtim_count, dtim_period, bitmap_ctrl, virtual_map[251]; } __packed;
struct ieee80211_mmie_16 { u8 element_id, length; __le16 key_id; u8 sequence_number[6], mic[16]; } __packed;
#define IEEE80211_HT_CAP_SM_PS 0x000c
#define IEEE80211_HT_CAP_SM_PS_SHIFT 2
#define IEEE80211_HT_CAP_LSIG_TXOP_PROT 0x8000
enum { WLAN_HT_CAP_SM_PS_STATIC, WLAN_HT_CAP_SM_PS_DYNAMIC, WLAN_HT_CAP_SM_PS_INVALID, WLAN_HT_CAP_SM_PS_DISABLED };
#define IEEE80211_HT_MAX_AMPDU_FACTOR 13
#define IEEE80211_HT_MCS_MASK_LEN 10
#define IEEE80211_HT_MPDU_DENSITY_8 6
#define IEEE80211_VHT_MCS_SUPPORT_0_7 0
#define IEEE80211_VHT_MCS_SUPPORT_0_8 1
#define IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160_80PLUS80MHZ 0x0008
#define IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_MASK 0x000c
#define IEEE80211_VHT_CAP_BEAMFORMEE_STS_MASK 0x0000e000
#define IEEE80211_VHT_CAP_SOUNDING_DIMENSIONS_SHIFT 16
#define IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT 23
#define NL80211_VHT_NSS_MAX 8
enum { IEEE80211_WMM_IE_STA_QOSINFO_AC_VO = 1, IEEE80211_WMM_IE_STA_QOSINFO_AC_VI = 2, IEEE80211_WMM_IE_STA_QOSINFO_AC_BK = 4, IEEE80211_WMM_IE_STA_QOSINFO_AC_BE = 8 };
enum { WLAN_CIPHER_SUITE_BIP_GMAC_128 = 0x000fac0b, WLAN_CIPHER_SUITE_BIP_GMAC_256 = 0x000fac0c, WLAN_CIPHER_SUITE_BIP_CMAC_256 = 0x000fac0d };
enum { WLAN_EID_RSN = 48, WLAN_OUI_MICROSOFT = 0x0050f2, WLAN_OUI_TYPE_MICROSOFT_WPA = 1 };
enum { WLAN_REASON_TDLS_TEARDOWN_UNREACHABLE = 25, WLAN_REASON_TDLS_TEARDOWN_UNSPECIFIED = 26 };
/* only the way for monitor mode, which the station never asks for, chains packets */
struct ath10k_chain { struct sk_buff *frag_list; };
static inline struct ath10k_chain *ath10k_no_chain(void) { static struct ath10k_chain c; WARN_ON(1); return &c; }
#define skb_shinfo(s) ath10k_no_chain()

/* ---- numbers of our own: they never leave this kext ---- */
#define __bitwise
#define TP_PROTO(a...) a
#define IEEE80211_TX_INFO_DRIVER_DATA_SIZE sizeof_field(struct ieee80211_tx_info, driver_data)
enum { BSS_CHANGED_BEACON_INT = 0x10000, BSS_CHANGED_BEACON_ENABLED = 0x20000, BSS_CHANGED_AP_PROBE_RESP = 0x40000, BSS_CHANGED_BASIC_RATES = 0x80000,
	BSS_CHANGED_BEACON_INFO = 0x100000, BSS_CHANGED_ERP_CTS_PROT = 0x200000, BSS_CHANGED_ERP_PREAMBLE = 0x400000, BSS_CHANGED_FTM_RESPONDER = 0x800000,
	BSS_CHANGED_IBSS = 0x1000000, BSS_CHANGED_MCAST_RATE = 0x2000000, BSS_CHANGED_SSID = 0x4000000, BSS_CHANGED_TXPOWER = 0x8000000 };
enum { RX_FLAG_ALLOW_SAME_PN = 0x1000, RX_FLAG_AMPDU_IS_LAST = 0x2000, RX_FLAG_AMPDU_LAST_KNOWN = 0x4000, RX_FLAG_AMSDU_MORE = 0x8000, RX_FLAG_ICV_STRIPPED = 0x10000,
	RX_FLAG_MACTIME = 0x20000, RX_FLAG_MACTIME_END = 0x40000, RX_FLAG_MIC_STRIPPED = 0x80000, RX_FLAG_MMIC_ERROR = 0x100000, RX_FLAG_MMIC_STRIPPED = 0x200000,
	RX_FLAG_ONLY_MONITOR = 0x400000, RX_FLAG_SKIP_MONITOR = 0x800000 };
enum { IEEE80211_TX_CTL_ASSIGN_SEQ = 0x1000, IEEE80211_TX_CTL_FIRST_FRAGMENT = 0x2000, IEEE80211_TX_INTFL_DONT_ENCRYPT = 0x4000,
	IEEE80211_TX_STATUS_ACK_SIGNAL_VALID = 0x8000, IEEE80211_TX_CTL_HW_80211_ENCAP = 1 << 20, IEEE80211_TX_RC_USE_SHORT_PREAMBLE = 0x100 };
#define IEEE80211_CHANCTX_CHANGE_CHANNEL 0x10000
#define IEEE80211_CHAN_NO_OFDM 0x10000
#define IEEE80211_RATE_SHORT_PREAMBLE 0x10000
#define IEEE80211_RC_SMPS_CHANGED 0x10000
#define FIF_MCAST_ACTION 0x10000
#define IEEE80211_MAX_CHAINS 4
#define IEEE80211_MAX_QUEUES 16
#define IEEE80211_IFACE_ITER_RESUME_ALL 0
#define IEEE80211_IFACE_SKIP_SDATA_NOT_IN_DRIVER 0
#define IEEE80211_KEY_FLAG_GENERATE_IV_MGMT 0x8000
#define IEEE80211_OFFLOAD_ENCAP_ENABLED 1
#define IEEE80211_VIF_SUPPORTS_UAPSD 0x100
#define ETHTOOL_FWVERS_LEN 32
/* what the driver tells mac80211 about itself and our station code never asks */
enum { ATH10K_SAID = 31 };
#define IEEE80211_HW_QUEUE_CONTROL ATH10K_SAID
#define IEEE80211_HW_REPORTS_LOW_ACK ATH10K_SAID
#define IEEE80211_HW_SPECTRUM_MGMT ATH10K_SAID
#define IEEE80211_HW_SUPPORTS_PER_STA_GTK ATH10K_SAID
#define IEEE80211_HW_SUPPORTS_TDLS_BUFFER_STA ATH10K_SAID
#define IEEE80211_HW_SUPPORTS_TX_ENCAP_OFFLOAD ATH10K_SAID
#define IEEE80211_HW_SUPPORTS_TX_FRAG ATH10K_SAID
#define IEEE80211_HW_SW_CRYPTO_CONTROL ATH10K_SAID
#define IEEE80211_HW_TDLS_WIDER_BW ATH10K_SAID
#define IEEE80211_HW_TX_AMPDU_SETUP_IN_HW 30		/* the firmware makes its sessions itself */
enum { IEEE80211_SMPS_AUTOMATIC, IEEE80211_SMPS_OFF, IEEE80211_SMPS_STATIC, IEEE80211_SMPS_DYNAMIC, IEEE80211_SMPS_NUM_MODES };
enum { NL80211_FEATURE_AP_MODE_CHAN_WIDTH_CHANGE = 0, NL80211_FEATURE_AP_SCAN = 0, NL80211_FEATURE_DYNAMIC_SMPS = 0, NL80211_FEATURE_ND_RANDOM_MAC_ADDR = 0, NL80211_FEATURE_STATIC_SMPS = 0,
	NL80211_PROBE_RESP_OFFLOAD_SUPPORT_P2P = 0, NL80211_PROBE_RESP_OFFLOAD_SUPPORT_WPS = 0, NL80211_PROBE_RESP_OFFLOAD_SUPPORT_WPS2 = 0,
	WIPHY_FLAG_AP_PROBE_RESP_OFFLOAD = 0, WIPHY_FLAG_HAS_REMAIN_ON_CHANNEL = 0, WIPHY_FLAG_IBSS_RSN = 0 };
#define NL80211_IFTYPE_AP_VLAN 14
#define NL80211_IFTYPE_P2P_DEVICE 15
enum { NL80211_STA_INFO_RX_BITRATE = 40, NL80211_STA_INFO_RX_DURATION, NL80211_STA_INFO_TX_FAILED, NL80211_STA_INFO_TX_RETRIES };
#define NL80211_TDLS_TEARDOWN 2
enum { NL80211_TID_CONFIG_ATTR_NOACK = 40, NL80211_TID_CONFIG_ATTR_RETRY_LONG, NL80211_TID_CONFIG_ATTR_RETRY_SHORT, NL80211_TID_CONFIG_ATTR_RTSCTS_CTRL,
	NL80211_TID_CONFIG_ATTR_TX_RATE, NL80211_TID_CONFIG_ATTR_TX_RATE_TYPE };
enum nl80211_tx_rate_setting { NL80211_TX_RATE_AUTOMATIC, NL80211_TX_RATE_LIMITED, NL80211_TX_RATE_FIXED };
enum { NL80211_TX_POWER_AUTOMATIC, NL80211_TX_POWER_FIXED };
enum { SURVEY_INFO_IN_USE = 0x100, SURVEY_INFO_TIME = 0x200, SURVEY_INFO_TIME_BUSY = 0x400, SURVEY_INFO_TIME_RX = 0x800, SURVEY_INFO_TIME_TX = 0x1000 };
struct ieee80211_mutable_offsets { u16 tim_offset, tim_length, cntdwn_counter_offs[2]; };
struct ieee80211_tx_status { struct ieee80211_sta *sta; struct ieee80211_tx_info *info; struct sk_buff *skb; };

/* ---- calls into the station code: ath10k_mac.c ---- */
struct ieee80211_sta *ath10k_station(void);		/* the access point, while the driver knows it */
static inline struct ieee80211_sta *ieee80211_find_sta_by_ifaddr(struct ieee80211_hw *hw, const u8 *addr, const u8 *own)
{ struct ieee80211_sta *s = ath10k_station(); (void)hw; (void)own; return s && ether_addr_equal(s->addr, addr) ? s : NULL; }
void ieee80211_stop_queue(struct ieee80211_hw *hw, int q); void ieee80211_wake_queue(struct ieee80211_hw *hw, int q);
void ieee80211_tx_status_ext(struct ieee80211_hw *hw, struct ieee80211_tx_status *st);
#define ieee80211_rx_ni(hw, s) ieee80211_rx_napi(hw, NULL, s, NULL)
#define ieee80211_vif_is_mesh(v) ((void)(v), false)
#define ieee80211_txq_may_transmit(hw, q) ((void)(hw), (void)(q), true)
#define ieee80211_sta_register_airtime(s, tid, tx, rx) ((void)(s))
#define ieee80211_report_low_ack(s, n) ((void)(s))
#define ieee80211_tx_rate_update(hw, s, i) ((void)(s))
#define ieee80211_radar_detected(hw, c) ((void)(hw))		/* a client listens to the access point: 11.8 */
#define ieee80211_tdls_oper_request(v, a, o, r, g) ((void)(v))
#define ieee80211_iter_chan_contexts_atomic(hw, f, arg) ath10k_contexts(hw, f, arg)
struct ieee80211_chanctx_conf;
void ath10k_contexts(struct ieee80211_hw *hw, void (*f)(struct ieee80211_hw *, struct ieee80211_chanctx_conf *, void *), void *arg);
void ieee80211_hw_restart_disconnect(struct ieee80211_vif *v);
/* the firmware answers the access point's request for a session itself and tells the host only the window */
void ieee80211_start_rx_ba_session_offl(struct ieee80211_vif *v, const u8 *addr, u16 tid); void ieee80211_stop_rx_ba_session_offl(struct ieee80211_vif *v, const u8 *addr, u16 tid);
#define ieee80211_rate_set_vht(r, mcs, nss) ((void)((r)->idx = (s8)((((nss) - 1) << 4) | (mcs))))
/* access point mode is not in here */
#define ieee80211_beacon_get(hw, v, l) ((void)(v), (struct sk_buff *)NULL)
#define ieee80211_beacon_get_template(hw, v, o, l) ((void)(o), (struct sk_buff *)NULL)
#define ieee80211_beacon_update_cntdwn(v, l) 0
/* elements of the network we join, as the station code knows them */
struct cfg80211_bss;
const u8 *cfg80211_find_ie(u8 id, const u8 *at, size_t len); const u8 *cfg80211_find_vendor_ie(unsigned oui, int type, const u8 *at, size_t len);
#define IEEE80211_BSS_TYPE_ANY 0
#define IEEE80211_PRIVACY_ANY 0
struct cfg80211_bss *ath10k_joining(struct ieee80211_hw *hw, const u8 *bssid);
#define cfg80211_get_bss(w, c, bssid, ssid, n, t, p) ath10k_joining((w)->hw, bssid)
#define cfg80211_put_bss(w, b) ((void)(b))
const u8 *ieee80211_bss_get_ie(struct cfg80211_bss *b, u8 id);

/* ---- PCI ---- */
#define ioread32(a) readl(a)
#define iowrite32(v, a) writel(v, a)
#define pci_enable_msi(p) 0					/* the front end has it on */
#define pci_disable_msi(p) ((void)(p))
#define pci_request_region(p, b, n) 0
#define pci_release_region(p, b) ((void)(p))
#define pci_register_driver(d) 0
#define pci_unregister_driver(d) ((void)(d))
#define request_irq(irq, h, fl, n, arg) devm_request_threaded_irq(ath10k_dev, irq, h, NULL, fl, n, arg)
#define free_irq(irq, arg) devm_free_irq(ath10k_dev, irq, arg)
extern struct device *ath10k_dev;			/* the one card */
static inline int pcie_capability_clear_and_set_word(struct pci_dev *p, int off, u16 clr, u16 set)
{ pcie_capability_clear_word(p, off, clr); return set ? pcie_capability_set_word(p, off, set) : 0; }
#define napi_complete(n) napi_complete_done(n, 0)
#define create_singlethread_workqueue(n) alloc_workqueue(n, 0, 1)
#define CFG80211_TESTMODE_CMD(f)
#define ATH10K_SUMS(s) false				/* no frame asks the card for its checksums */
#undef strscpy
static inline ssize_t ath10k_strscpy(char *d, const char *s, size_t n)
{ size_t i; if (!n) return -E2BIG; for (i = 0; i < n - 1 && s[i]; i++) d[i] = s[i]; d[i] = 0; return s[i] ? -E2BIG : (ssize_t)i; }
#define ATH10K_CPY3(d, s, n) ath10k_strscpy(d, s, n)
#define ATH10K_CPY2(d, s) ath10k_strscpy(d, s, sizeof(d))
#define ATH10K_CPY(a, b, c, f, ...) f
#define strscpy(...) ATH10K_CPY(__VA_ARGS__, ATH10K_CPY3, ATH10K_CPY2)(__VA_ARGS__)
static inline size_t ath10k_strlcat(char *d, const char *s, size_t n) { size_t l = strlen(d); if (l < n) ath10k_strscpy(d + l, s, n - l); return l + strlen(s); }
#define strlcat ath10k_strlcat
#undef isprint
#define isprint(c) ((unsigned)(c) - 32 < 95)
struct sk_buff *ath10k_more_headroom(struct sk_buff *s, unsigned n);	/* a copy with room in front */
#define skb_realloc_headroom ath10k_more_headroom

/* ---- the driver's table: ath10k is written for the older bss_info_changed, and ath10k_mac.c puts a table of the station's in front ---- */
#define ATH10K_SAME(f) __typeof__(((struct ieee80211_ops *)NULL)->f) f
struct ath10k_mac_ops {
	ATH10K_SAME(tx); ATH10K_SAME(wake_tx_queue); ATH10K_SAME(start); ATH10K_SAME(stop); ATH10K_SAME(config); ATH10K_SAME(add_interface); ATH10K_SAME(remove_interface);
	ATH10K_SAME(configure_filter); ATH10K_SAME(hw_scan); ATH10K_SAME(cancel_hw_scan); ATH10K_SAME(set_key); ATH10K_SAME(sta_state); ATH10K_SAME(conf_tx);
	ATH10K_SAME(remain_on_channel); ATH10K_SAME(cancel_remain_on_channel); ATH10K_SAME(set_rts_threshold); ATH10K_SAME(flush); ATH10K_SAME(set_antenna);
	ATH10K_SAME(get_antenna); ATH10K_SAME(reconfig_complete); ATH10K_SAME(get_survey); ATH10K_SAME(set_bitrate_mask); ATH10K_SAME(link_sta_rc_update);
	ATH10K_SAME(ampdu_action); ATH10K_SAME(add_chanctx); ATH10K_SAME(remove_chanctx); ATH10K_SAME(change_chanctx); ATH10K_SAME(assign_vif_chanctx);
	ATH10K_SAME(unassign_vif_chanctx); ATH10K_SAME(switch_vif_chanctx); ATH10K_SAME(sta_statistics); ATH10K_SAME(set_tid_config); ATH10K_SAME(set_sar_specs);
	void (*bss_info_changed)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, u64 changed);
	void (*update_vif_offload)(struct ieee80211_hw *, struct ieee80211_vif *);
	void (*set_coverage_class)(struct ieee80211_hw *, int radio, s16);
	void (*set_default_unicast_key)(struct ieee80211_hw *, struct ieee80211_vif *, int);
	int (*sta_set_txpwr)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *);
	int (*set_frag_threshold)(struct ieee80211_hw *, int radio, u32);
	int (*tx_last_beacon)(struct ieee80211_hw *);
	void (*offset_tsf)(struct ieee80211_hw *, struct ieee80211_vif *, s64);
	void (*sta_pre_rcu_remove)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *);
	int (*reset_tid_config)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, u8);
	void *get_et_sset_count, *get_et_stats, *get_et_strings;
};
struct ieee80211_hw *ath10k_alloc_hw(size_t priv, const struct ath10k_mac_ops *ops);
int ath10k_request_firmware(const struct firmware **fw, const char *name, struct device *d);
struct napi_struct;
void ath10k_rx(struct ieee80211_hw *hw, struct ieee80211_sta *sta, struct sk_buff *s, struct napi_struct *napi);
#ifndef ATH10K_EXTRA_C
#undef request_firmware
#define request_firmware ath10k_request_firmware		/* its names have folders, ours don't */
#define ieee80211_rx_napi ath10k_rx				/* what the card took off comes back on first */
#define ieee80211_ops ath10k_mac_ops
#undef ieee80211_alloc_hw
#define ieee80211_alloc_hw ath10k_alloc_hw
#undef ieee80211_find_sta
#define ieee80211_find_sta(vif, addr) ((void)(vif), ieee80211_find_sta_by_ifaddr(NULL, addr, NULL))
#endif
#endif
