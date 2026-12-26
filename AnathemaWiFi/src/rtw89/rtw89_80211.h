/*
 * rtw89_80211.h: the wireless names rtw89 (linux/) uses: frame formats and capability bits from IEEE 802.11-2024 and
 * 802.11be, and the structures through which the driver talks to the station code. Each has only the fields rtw89 reads
 * or writes, declared from that use. No mac80211, cfg80211 or other Linux header was read.
 * Numbers that never leave this kext (enums without a value) are our own.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW89_80211_H
#define RTW89_80211_H
#include "rtw89_os.h"
/* A backend with a driver of another maker puts fields of its own here (its names header, before this file); empty for Realtek's */
#ifndef RTW_MORE_FIELDS
#define RTW_MORE_FIELDS
#define RTW_MORE_CHANNEL
#define RTW_MORE_REQUEST
#define RTW_MORE_WIPHY
#define RTW_MORE_CONF
#define RTW_MORE_HW
#define RTW_MORE_BSS_CONF
#define RTW_MORE_VIF
#define RTW_MORE_VIF_CFG
#define RTW_MORE_LINK_STA
#define RTW_MORE_STA
#define RTW_MORE_SURVEY
#define RTW_MORE_STATION_INFO
#define RTW_MORE_TID_CFG
#define RTW_MORE_IFACE_COMB
#define RTW_MORE_TX_STATUS
#endif

/* ---- frames ---- */
#define IEEE80211_FCTL_FTYPE 0x000c
#define IEEE80211_FCTL_STYPE 0x00f0
#define IEEE80211_FCTL_TODS 0x0100
#define IEEE80211_FCTL_FROMDS 0x0200
#define IEEE80211_FCTL_PM 0x1000
#define IEEE80211_FCTL_PROTECTED 0x4000
#define IEEE80211_FCTL_ORDER 0x8000
#define IEEE80211_FTYPE_MGMT 0x0000
#define IEEE80211_FTYPE_CTL 0x0004
#define IEEE80211_FTYPE_DATA 0x0008
#define IEEE80211_STYPE_ASSOC_REQ 0x0000
#define IEEE80211_STYPE_PROBE_REQ 0x0040
#define IEEE80211_STYPE_PROBE_RESP 0x0050
#define IEEE80211_STYPE_BEACON 0x0080
#define IEEE80211_STYPE_ACTION 0x00d0
#define IEEE80211_STYPE_DATA 0x0000
#define IEEE80211_STYPE_NULLFUNC 0x0040
#define IEEE80211_STYPE_QOS_DATA 0x0080
#define IEEE80211_STYPE_QOS_NULLFUNC 0x00c0
#define IEEE80211_SCTL_SEQ 0xfff0
#define IEEE80211_SN_MASK 0x0fff
#define IEEE80211_SEQ_TO_SN(s) (((s) & IEEE80211_SCTL_SEQ) >> 4)
#define IEEE80211_QOS_CTL_LEN 2
#define IEEE80211_QOS_CTL_TID_MASK 0x000f
#define IEEE80211_QOS_CTL_TAG1D_MASK 0x0007
#define IEEE80211_QOS_CTL_EOSP 0x0010
#define IEEE80211_HT_CTL_LEN 4
#define IEEE80211_MAX_SSID_LEN 32
#define IEEE80211_CCMP_HDR_LEN 8
#define IEEE80211_CCMP_PN_LEN 6
#define FCS_LEN 4
#define RFC1042_HDR_LEN 6
struct ieee80211_hdr { __le16 frame_control, duration_id; u8 addr1[6], addr2[6], addr3[6]; __le16 seq_ctrl; u8 addr4[6]; } __packed __aligned(2);
struct ieee80211_hdr_3addr { __le16 frame_control, duration_id; u8 addr1[6], addr2[6], addr3[6]; __le16 seq_ctrl; } __packed __aligned(2);
struct ieee80211_qos_hdr { __le16 frame_control, duration_id; u8 addr1[6], addr2[6], addr3[6]; __le16 seq_ctrl, qos_ctrl; } __packed __aligned(2);
struct ieee80211_trigger { __le16 frame_control, duration; u8 ra[6], ta[6]; __le64 common_info; u8 variable[]; } __packed __aligned(2);
struct ieee80211_mgmt {
	__le16 frame_control, duration; u8 da[6], sa[6], bssid[6]; __le16 seq_ctrl;
	union {
		struct { __le64 timestamp; __le16 beacon_int, capab_info; u8 variable[]; } __packed beacon, probe_resp;
		struct { DECLARE_BITMAP(unused, 0); u8 variable[]; } __packed probe_req;
		struct { u8 category; union { struct { u8 action; u8 trans_id[2]; } __packed sa_query; } u; } __packed action;
	} u;
} __packed __aligned(2);
#define RTW_FC(fc) ((fc) & (IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE))
#define ieee80211_is_mgmt(fc) (((fc) & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_MGMT)
#define ieee80211_is_data(fc) (((fc) & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_DATA)
#define ieee80211_is_data_qos(fc) (((fc) & 0x008c) == 0x0088)
#define ieee80211_is_beacon(fc) (RTW_FC(fc) == IEEE80211_STYPE_BEACON)
#define ieee80211_is_probe_req(fc) (RTW_FC(fc) == IEEE80211_STYPE_PROBE_REQ)
#define ieee80211_is_probe_resp(fc) (RTW_FC(fc) == IEEE80211_STYPE_PROBE_RESP)
#define ieee80211_is_assoc_req(fc) (RTW_FC(fc) == IEEE80211_STYPE_ASSOC_REQ)
#define ieee80211_is_qos_nullfunc(fc) (RTW_FC(fc) == 0x00c8)
#define ieee80211_is_nullfunc(fc) (RTW_FC(fc) == 0x0048)
#define ieee80211_is_any_nullfunc(fc) (ieee80211_is_nullfunc(fc) || ieee80211_is_qos_nullfunc(fc))
#define ieee80211_is_pspoll(fc) (RTW_FC(fc) == 0x00a4)
#define ieee80211_is_trigger(fc) (RTW_FC(fc) == 0x0024)
#define ieee80211_has_tods(fc) (((fc) & IEEE80211_FCTL_TODS) != 0)
#define ieee80211_has_fromds(fc) (((fc) & IEEE80211_FCTL_FROMDS) != 0)
#define ieee80211_has_a4(fc) (((fc) & 0x0300) == 0x0300)
#define ieee80211_has_pm(fc) (((fc) & IEEE80211_FCTL_PM) != 0)
#define ieee80211_has_protected(fc) (((fc) & IEEE80211_FCTL_PROTECTED) != 0)
unsigned int ieee80211_hdrlen(__le16 fc);
#define ieee80211_get_hdrlen_from_skb(s) ieee80211_hdrlen(((struct ieee80211_hdr *)(void *)(s)->data)->frame_control)
static inline u8 *ieee80211_get_qos_ctl(struct ieee80211_hdr *h) { return (u8 *)h + (ieee80211_has_a4(h->frame_control) ? 30 : 24); }
static inline u8 ieee80211_get_tid(struct ieee80211_hdr *h) { return ieee80211_get_qos_ctl(h)[0] & IEEE80211_QOS_CTL_TID_MASK; }
#define ieee80211_get_sn(h) IEEE80211_SEQ_TO_SN((h)->seq_ctrl)
#define ieee80211_sn_less(a, b) ((((a) - (b)) & IEEE80211_SN_MASK) > 2048)
#define ieee80211_tu_to_usec(tu) (1024u * (tu))
#define IEEE80211_TRIGGER_TYPE_MASK 0xf
#define IEEE80211_TRIGGER_TYPE_BASIC 0
#define IEEE80211_TRIGGER_TYPE_MU_BAR 2
#define IEEE80211_TRIGGER_ULBW_MASK 0xc0000
#define IEEE80211_TRIGGER_ULBW_160_80P80MHZ 3
enum { WLAN_EID_SSID = 0, WLAN_EID_SUPP_RATES = 1, WLAN_EID_DS_PARAMS = 3, WLAN_EID_TIM = 5, WLAN_EID_EXT_CAPABILITY = 127, WLAN_EID_VENDOR_SPECIFIC = 221 };
#define WLAN_OUI_WFA 0x506f9a
#define WLAN_OUI_TYPE_WFA_P2P 9
#define WLAN_CATEGORY_SA_QUERY 8
#define WLAN_ACTION_SA_QUERY_RESPONSE 1
enum { WLAN_CIPHER_SUITE_WEP40 = 0x000fac01, WLAN_CIPHER_SUITE_TKIP = 0x000fac02, WLAN_CIPHER_SUITE_CCMP = 0x000fac04,
	WLAN_CIPHER_SUITE_WEP104 = 0x000fac05, WLAN_CIPHER_SUITE_AES_CMAC = 0x000fac06, WLAN_CIPHER_SUITE_GCMP = 0x000fac08,
	WLAN_CIPHER_SUITE_GCMP_256 = 0x000fac09, WLAN_CIPHER_SUITE_CCMP_256 = 0x000fac0a };
/* Extended Capabilities element: bits 2, 22, 62 and 79, in their octets */
#define WLAN_EXT_CAPA1_EXT_CHANNEL_SWITCHING BIT(2)
#define WLAN_EXT_CAPA3_MULTI_BSSID_SUPPORT BIT(6)
#define WLAN_EXT_CAPA8_OPMODE_NOTIF BIT(6)
#define WLAN_EXT_CAPA10_OBSS_NARROW_BW_RU_TOLERANCE_SUPPORT BIT(7)
#define IEEE80211_P2P_ATTR_ABSENCE_NOTICE 12
#define IEEE80211_P2P_OPPPS_ENABLE_BIT BIT(7)
#define IEEE80211_P2P_OPPPS_CTWINDOW_MASK 0x7f
struct ieee80211_p2p_noa_desc { u8 count; __le32 duration, interval, start_time; } __packed;
struct ieee80211_p2p_noa_attr { u8 index, oppps_ctwindow; struct ieee80211_p2p_noa_desc desc[4]; } __packed;
struct element { u8 id, datalen, data[]; } __packed;
const struct element *cfg80211_find_elem(u8 id, const u8 *ies, int len);
#define for_each_element(e, p, n) for (e = (const struct element *)(p); (const u8 *)(p) + (n) - (const u8 *)e >= 2 && \
	(const u8 *)(p) + (n) - (const u8 *)e >= 2 + e->datalen; e = (const struct element *)(e->data + e->datalen))
#define for_each_element_id(e, i, p, n) for_each_element(e, p, n) if (e->id == (i))

/* ---- HT, VHT, HE, EHT capabilities ---- */
enum { IEEE80211_HT_CAP_LDPC_CODING = 0x0001, IEEE80211_HT_CAP_SUP_WIDTH_20_40 = 0x0002, IEEE80211_HT_CAP_SGI_20 = 0x0020,
	IEEE80211_HT_CAP_SGI_40 = 0x0040, IEEE80211_HT_CAP_TX_STBC = 0x0080, IEEE80211_HT_CAP_RX_STBC = 0x0300,
	IEEE80211_HT_CAP_RX_STBC_SHIFT = 8, IEEE80211_HT_CAP_MAX_AMSDU = 0x0800, IEEE80211_HT_CAP_DSSSCCK40 = 0x1000 };
#define IEEE80211_HT_MCS_TX_DEFINED 1
#define IEEE80211_HT_MAX_AMPDU_64K 3
#define IEEE80211_HT_MPDU_DENSITY_NONE 0
struct ieee80211_mcs_info { u8 rx_mask[10]; __le16 rx_highest; u8 tx_params, reserved[3]; } __packed;
struct ieee80211_sta_ht_cap { u16 cap; bool ht_supported; u8 ampdu_factor, ampdu_density; struct ieee80211_mcs_info mcs; };
enum { IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_3895 = 0, IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_7991 = 1, IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454 = 2,
	IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160MHZ = 0x4, IEEE80211_VHT_CAP_RXLDPC = 0x10, IEEE80211_VHT_CAP_SHORT_GI_80 = 0x20,
	IEEE80211_VHT_CAP_SHORT_GI_160 = 0x40, IEEE80211_VHT_CAP_TXSTBC = 0x80, IEEE80211_VHT_CAP_RXSTBC_1 = 0x100,
	IEEE80211_VHT_CAP_RXSTBC_MASK = 0x700, IEEE80211_VHT_CAP_SU_BEAMFORMER_CAPABLE = 0x800,
	IEEE80211_VHT_CAP_SU_BEAMFORMEE_CAPABLE = 0x1000, IEEE80211_VHT_CAP_BEAMFORMEE_STS_SHIFT = 13,
	IEEE80211_VHT_CAP_SOUNDING_DIMENSIONS_MASK = 0x70000, IEEE80211_VHT_CAP_MU_BEAMFORMER_CAPABLE = 0x80000,
	IEEE80211_VHT_CAP_MU_BEAMFORMEE_CAPABLE = 0x100000, IEEE80211_VHT_CAP_HTC_VHT = 0x400000,
	IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK = 0x3800000 };
#define IEEE80211_VHT_EXT_NSS_BW_CAPABLE BIT(13)
#define IEEE80211_VHT_MAX_AMPDU_1024K 7
#define IEEE80211_VHT_MCS_SUPPORT_0_9 2
#define IEEE80211_VHT_MCS_NOT_SUPPORTED 3
struct ieee80211_vht_mcs_info { __le16 rx_mcs_map, rx_highest, tx_mcs_map, tx_highest; } __packed;
struct ieee80211_sta_vht_cap { bool vht_supported; u32 cap; struct ieee80211_vht_mcs_info vht_mcs; };
struct ieee80211_he_cap_elem { u8 mac_cap_info[6], phy_cap_info[11]; } __packed;
struct ieee80211_he_mcs_nss_supp { __le16 rx_mcs_80, tx_mcs_80, rx_mcs_160, tx_mcs_160, rx_mcs_80p80, tx_mcs_80p80; } __packed;
#define IEEE80211_HE_MCS_SUPPORT_0_7 0
#define IEEE80211_HE_MCS_SUPPORT_0_9 1
#define IEEE80211_HE_MCS_SUPPORT_0_11 2
#define IEEE80211_HE_MCS_NOT_SUPPORTED 3
struct ieee80211_sta_he_cap { bool has_he; struct ieee80211_he_cap_elem he_cap_elem; struct ieee80211_he_mcs_nss_supp he_mcs_nss_supp; u8 ppe_thres[25]; };
struct ieee80211_he_6ghz_capa { __le16 capa; } __packed;
struct ieee80211_eht_cap_elem_fixed { u8 mac_cap_info[2], phy_cap_info[9]; } __packed;
struct ieee80211_eht_mcs_nss_supp_20mhz_only { union { struct { u8 rx_tx_mcs7_max_nss, rx_tx_mcs9_max_nss, rx_tx_mcs11_max_nss, rx_tx_mcs13_max_nss; }; u8 rx_tx_max_nss[4]; }; };
struct ieee80211_eht_mcs_nss_supp_bw { union { struct { u8 rx_tx_mcs9_max_nss, rx_tx_mcs11_max_nss, rx_tx_mcs13_max_nss; }; u8 rx_tx_max_nss[3]; }; };
struct ieee80211_eht_mcs_nss_supp { union { struct ieee80211_eht_mcs_nss_supp_20mhz_only only_20mhz; struct { struct ieee80211_eht_mcs_nss_supp_bw _80, _160, _320; } bw; }; };
struct ieee80211_sta_eht_cap { bool has_eht; struct ieee80211_eht_cap_elem_fixed eht_cap_elem; struct ieee80211_eht_mcs_nss_supp eht_mcs_nss_supp; u8 eht_ppe_thres[32]; };
/* HE MAC and PHY Capabilities Information, 9.4.2.248: field X at bit N of the element is in octet N / 8.
 * Checked 2026-12-23: the HE MAC and PHY bits, HE Operation and the 6 GHz capability against FreeBSD's
 * sys/net80211/ieee80211.h, HT and VHT against that and hostap's ieee802_11_defs.h (both BSD, both written from the
 * standard). Not found there, so still from memory: the PPE threshold and HE-MCS field values, triggers, most of EHT.
 * The standard's own tables weren't at hand. test/rtw89 looks at the finished elements */
#define IEEE80211_HE_MAC_CAP0_HTC_HE 0x01
#define IEEE80211_HE_MAC_CAP1_TF_MAC_PAD_DUR_16US 0x08
#define IEEE80211_HE_MAC_CAP2_ALL_ACK 0x02
#define IEEE80211_HE_MAC_CAP2_BSR 0x08
#define IEEE80211_HE_MAC_CAP3_OMI_CONTROL 0x02
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_2 0x10
#define IEEE80211_HE_MAC_CAP4_OPS 0x20
#define IEEE80211_HE_MAC_CAP4_AMSDU_IN_AMPDU 0x40
#define IEEE80211_HE_MAC_CAP5_HT_VHT_TRIG_FRAME_RX 0x80
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G 0x02
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G 0x04
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G 0x08
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G 0x10
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_MASK_ALL 0x1e
#define IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A 0x10
#define IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD 0x20
#define IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US 0x40
#define IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US 0x02
#define IEEE80211_HE_PHY_CAP2_STBC_TX_UNDER_80MHZ 0x04
#define IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ 0x08
#define IEEE80211_HE_PHY_CAP2_DOPPLER_TX 0x10
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_16_QAM 0x03
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_TX_NSS_2 0x04
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_16_QAM 0x18
#define IEEE80211_HE_PHY_CAP3_RX_PARTIAL_BW_SU_IN_20MHZ_MU 0x40
#define IEEE80211_HE_PHY_CAP3_SU_BEAMFORMER 0x80
#define IEEE80211_HE_PHY_CAP4_SU_BEAMFORMEE 0x01
#define IEEE80211_HE_PHY_CAP4_MU_BEAMFORMER 0x02
#define IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_UNDER_80MHZ_4 0x0c
#define IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_ABOVE_80MHZ_4 0x60
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_MASK 0x07
#define IEEE80211_HE_PHY_CAP5_NG16_SU_FEEDBACK 0x40
#define IEEE80211_HE_PHY_CAP5_NG16_MU_FEEDBACK 0x80
#define IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_42_SU 0x01
#define IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_75_MU 0x02
#define IEEE80211_HE_PHY_CAP6_TRIG_SU_BEAMFORMING_FB 0x04
#define IEEE80211_HE_PHY_CAP6_PARTIAL_BW_EXT_RANGE 0x20
#define IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT 0x80
#define IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_SUPP 0x02
#define IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI 0x04
#define IEEE80211_HE_PHY_CAP7_MAX_NC_1 0x08
#define IEEE80211_HE_PHY_CAP8_HE_ER_SU_PPDU_4XLTF_AND_08_US_GI 0x01
#define IEEE80211_HE_PHY_CAP8_20MHZ_IN_160MHZ_HE_PPDU 0x04
#define IEEE80211_HE_PHY_CAP8_80MHZ_IN_160MHZ_HE_PPDU 0x08
#define IEEE80211_HE_PHY_CAP8_HE_ER_SU_1XLTF_AND_08_US_GI 0x10
#define IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_996 0x80
#define IEEE80211_HE_PHY_CAP9_LONGER_THAN_16_SIGB_OFDM_SYM 0x01
#define IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU 0x04
#define IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU 0x08
#define IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_COMP_SIGB 0x10
#define IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_NON_COMP_SIGB 0x20
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_16US 2	/* the field's value, not its bits */
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_MASK 0xc0
#define IEEE80211_PPE_THRES_NSS_MASK 0x07
#define IEEE80211_PPE_THRES_RU_INDEX_BITMASK_MASK 0x78
#define IEEE80211_PPE_THRES_INFO_PPET_SIZE 3
#define IEEE80211_HE_6GHZ_CAP_MIN_MPDU_START 0x0007
#define IEEE80211_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP 0x0038
#define IEEE80211_HE_6GHZ_CAP_MAX_MPDU_LEN 0x00c0
#define IEEE80211_HE_OPERATION_ER_SU_DISABLE 0x00010000
/* EHT, 9.4.2.323. The 8852C has none of it: no code that uses these runs on it. Only partly checked */
#define IEEE80211_EHT_MAC_CAP0_MAX_MPDU_LEN_MASK 0xc0
#define IEEE80211_EHT_PHY_CAP0_320MHZ_IN_6GHZ 0x02
#define IEEE80211_EHT_PHY_CAP0_NDP_4_EHT_LFT_32_GI 0x08
#define IEEE80211_EHT_PHY_CAP0_SU_BEAMFORMEE 0x40
#define IEEE80211_EHT_PHY_CAP0_BEAMFORMEE_SS_80MHZ_MASK 0x80
#define IEEE80211_EHT_PHY_CAP1_BEAMFORMEE_SS_80MHZ_MASK 0x03
#define IEEE80211_EHT_PHY_CAP1_BEAMFORMEE_SS_160MHZ_MASK 0x1c
#define IEEE80211_EHT_PHY_CAP1_BEAMFORMEE_SS_320MHZ_MASK 0xe0
#define IEEE80211_EHT_PHY_CAP3_CODEBOOK_4_2_SU_FDBK 0x04
#define IEEE80211_EHT_PHY_CAP3_CODEBOOK_7_5_MU_FDBK 0x08
#define IEEE80211_EHT_PHY_CAP3_TRIG_SU_BF_FDBK 0x10
#define IEEE80211_EHT_PHY_CAP3_TRIG_MU_BF_PART_BW_FDBK 0x20
#define IEEE80211_EHT_PHY_CAP4_POWER_BOOST_FACT_SUPP 0x04
#define IEEE80211_EHT_PHY_CAP4_MAX_NC_MASK 0xf0
#define IEEE80211_EHT_PHY_CAP5_PPE_THRESHOLD_PRESENT 0x08
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_MASK 0x30
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_20US 3
#define IEEE80211_EHT_PPE_THRES_RU_INDEX_BITMASK_MASK 0x1f0
#define IEEE80211_EHT_PPE_THRES_INFO_HEADER_SIZE 9
#define IEEE80211_EHT_PPE_THRES_INFO_PPET_SIZE 3
#define IEEE80211_EHT_MCS_NSS_RX 0x0f
#define IEEE80211_EHT_MCS_NSS_TX 0xf0
#define IEEE80211_EML_CAP_EML_PADDING_DELAY_256US 4
#define IEEE80211_EML_CAP_EMLSR_TRANSITION_DELAY_256US 5
#define IEEE80211_MLD_MAX_NUM_LINKS 15
struct ieee80211_sta_agg { u16 max_rc_amsdu_len, max_amsdu_len, max_tid_amsdu_len[17]; };

/* ---- bands, channels, rates ---- */
enum nl80211_band { NL80211_BAND_2GHZ, NL80211_BAND_5GHZ, NL80211_BAND_60GHZ, NL80211_BAND_6GHZ, NUM_NL80211_BANDS };
enum nl80211_iftype { NL80211_IFTYPE_UNSPECIFIED, NL80211_IFTYPE_STATION, NL80211_IFTYPE_ADHOC, NL80211_IFTYPE_AP, NL80211_IFTYPE_MONITOR,
	NL80211_IFTYPE_MESH_POINT, NL80211_IFTYPE_P2P_CLIENT, NL80211_IFTYPE_P2P_GO, NUM_NL80211_IFTYPES };
enum nl80211_chan_width { NL80211_CHAN_WIDTH_20_NOHT, NL80211_CHAN_WIDTH_20, NL80211_CHAN_WIDTH_40, NL80211_CHAN_WIDTH_80,
	NL80211_CHAN_WIDTH_80P80, NL80211_CHAN_WIDTH_160, NL80211_CHAN_WIDTH_5, NL80211_CHAN_WIDTH_10, NL80211_CHAN_WIDTH_320 };
enum nl80211_channel_type { NL80211_CHAN_NO_HT, NL80211_CHAN_HT20, NL80211_CHAN_HT40MINUS, NL80211_CHAN_HT40PLUS };
enum { IEEE80211_CHAN_DISABLED = 1, IEEE80211_CHAN_NO_IR = 2, IEEE80211_CHAN_RADAR = 4, IEEE80211_CHAN_NO_HT40PLUS = 8, IEEE80211_CHAN_NO_HT40MINUS = 16 };
struct ieee80211_channel { enum nl80211_band band; u32 center_freq; u16 hw_value; u32 flags; int max_power, max_reg_power; bool beacon_found; RTW_MORE_CHANNEL };
struct ieee80211_rate { u32 flags; u16 bitrate, hw_value, hw_value_short; };
struct ieee80211_sband_iftype_data { u16 types_mask; struct ieee80211_sta_he_cap he_cap; struct ieee80211_he_6ghz_capa he_6ghz_capa; struct ieee80211_sta_eht_cap eht_cap; };
struct ieee80211_supported_band { struct ieee80211_channel *channels; struct ieee80211_rate *bitrates; enum nl80211_band band; int n_channels, n_bitrates;
	struct ieee80211_sta_ht_cap ht_cap; struct ieee80211_sta_vht_cap vht_cap; u16 n_iftype_data; const struct ieee80211_sband_iftype_data *iftype_data; };
#define _ieee80211_set_sband_iftype_data(sb, d, n) ((void)((sb)->iftype_data = (d), (sb)->n_iftype_data = (u16)(n)))
struct cfg80211_chan_def { struct ieee80211_channel *chan; enum nl80211_chan_width width; u32 center_freq1, center_freq2; u16 punctured; };
int ieee80211_channel_to_frequency(int chan, enum nl80211_band band);
int ieee80211_frequency_to_channel(int freq);
void cfg80211_chandef_create(struct cfg80211_chan_def *d, struct ieee80211_channel *c, enum nl80211_channel_type t);
/* 6 GHz preferred scanning channels: every fourth 20 MHz channel from 5 (5975 MHz) */
#define cfg80211_channel_is_psc(c) ((c)->band == NL80211_BAND_6GHZ && ((c)->center_freq - 5975) % 80 == 0)
int cfg80211_get_ies_channel_number(const u8 *ies, size_t n, enum nl80211_band band);
enum rate_info_bw { RATE_INFO_BW_20, RATE_INFO_BW_5, RATE_INFO_BW_10, RATE_INFO_BW_40, RATE_INFO_BW_80, RATE_INFO_BW_160, RATE_INFO_BW_HE_RU, RATE_INFO_BW_320, RATE_INFO_BW_EHT_RU };
enum { RATE_INFO_FLAGS_MCS = 1, RATE_INFO_FLAGS_VHT_MCS = 2, RATE_INFO_FLAGS_SHORT_GI = 4, RATE_INFO_FLAGS_HE_MCS = 8, RATE_INFO_FLAGS_EHT_MCS = 16 };
struct rate_info { u16 flags, legacy; u8 mcs, nss, bw, he_gi, he_dcm, he_ru_alloc, eht_gi, eht_ru_alloc; };
u32 cfg80211_calculate_bitrate(struct rate_info *r);	/* in 100 kbit/s */
enum nl80211_he_gi { NL80211_RATE_INFO_HE_GI_0_8, NL80211_RATE_INFO_HE_GI_1_6, NL80211_RATE_INFO_HE_GI_3_2 };
enum nl80211_eht_gi { NL80211_RATE_INFO_EHT_GI_0_8, NL80211_RATE_INFO_EHT_GI_1_6, NL80211_RATE_INFO_EHT_GI_3_2 };
enum nl80211_he_ru_alloc { NL80211_RATE_INFO_HE_RU_ALLOC_26, NL80211_RATE_INFO_HE_RU_ALLOC_52, NL80211_RATE_INFO_HE_RU_ALLOC_106,
	NL80211_RATE_INFO_HE_RU_ALLOC_242, NL80211_RATE_INFO_HE_RU_ALLOC_484, NL80211_RATE_INFO_HE_RU_ALLOC_996, NL80211_RATE_INFO_HE_RU_ALLOC_2x996 };
struct cfg80211_bitrate_mask { struct { u32 legacy; u8 ht_mcs[10]; u16 vht_mcs[8], he_mcs[8], eht_mcs[16]; u8 gi, he_gi, he_ltf, eht_gi, eht_ltf; } control[NUM_NL80211_BANDS]; };
enum { NL80211_TXRATE_DEFAULT_GI, NL80211_TXRATE_FORCE_SGI, NL80211_TXRATE_FORCE_LGI };

/* ---- the device ---- */
#define IEEE80211_NUM_ACS 4
#define IEEE80211_NUM_TIDS 16
enum { IEEE80211_AC_VO, IEEE80211_AC_VI, IEEE80211_AC_BE, IEEE80211_AC_BK };
struct wiphy; struct ieee80211_hw; struct ieee80211_vif; struct ieee80211_sta;
struct regulatory_request { char alpha2[2]; int initiator; RTW_MORE_REQUEST };
enum nl80211_reg_initiator { NL80211_REGDOM_SET_BY_CORE, NL80211_REGDOM_SET_BY_USER, NL80211_REGDOM_SET_BY_DRIVER, NL80211_REGDOM_SET_BY_COUNTRY_IE };
enum { REGULATORY_STRICT_REG = 1, REGULATORY_COUNTRY_IE_IGNORE = 2 };
enum { WIPHY_FLAG_SUPPORTS_TDLS = 1, WIPHY_FLAG_TDLS_EXTERNAL_SETUP = 2, WIPHY_FLAG_AP_UAPSD = 4, WIPHY_FLAG_HAS_CHANNEL_SWITCH = 8,
	WIPHY_FLAG_SPLIT_SCAN_6GHZ = 16, WIPHY_FLAG_SUPPORTS_EXT_KEK_KCK = 32, WIPHY_FLAG_SUPPORTS_MLO = 64, WIPHY_FLAG_DISABLE_WEXT = 128 };
#define NL80211_FEATURE_SCAN_RANDOM_MAC_ADDR 1
#define NL80211_IFTYPE_BIT(x) BIT(x)
struct ieee80211_iface_limit { u16 max, types; };
struct ieee80211_iface_combination { const struct ieee80211_iface_limit *limits; u32 num_different_channels; u16 max_interfaces; u8 n_limits; RTW_MORE_IFACE_COMB };
struct wiphy_iftype_ext_capab { enum nl80211_iftype iftype; const u8 *extended_capabilities, *extended_capabilities_mask; u8 extended_capabilities_len; u16 eml_capabilities, mld_capa_and_ops; };
struct wiphy_wowlan_support { u32 flags; int n_patterns, pattern_max_len, pattern_min_len, max_pkt_offset, max_nd_match_sets; };
enum { WIPHY_WOWLAN_MAGIC_PKT = 1, WIPHY_WOWLAN_DISCONNECT = 2, WIPHY_WOWLAN_NET_DETECT = 4 };
struct cfg80211_sar_freq_ranges { u32 start_freq, end_freq; };
#define NL80211_SAR_TYPE_POWER 0
struct cfg80211_sar_capa { int type; u32 num_freq_ranges; const struct cfg80211_sar_freq_ranges *freq_ranges; };
struct cfg80211_sar_specs { int type; u32 num_sub_specs; struct cfg80211_sar_sub_specs { s32 power; u32 freq_range_index; } sub_specs[]; };
struct wiphy {
	struct ieee80211_supported_band *bands[NUM_NL80211_BANDS]; u32 flags, regulatory_flags, features, interface_modes, available_antennas_tx, available_antennas_rx, rts_threshold;
	const struct ieee80211_iface_combination *iface_combinations; int n_iface_combinations; u16 max_scan_ie_len, max_remain_on_channel_duration;
	u8 max_scan_ssids, max_sched_scan_ssids, max_match_sets, perm_addr[6]; u16 max_sched_scan_ie_len; const struct wiphy_wowlan_support *wowlan; const struct cfg80211_sar_capa *sar_capa;
	const struct wiphy_iftype_ext_capab *iftype_ext_capab; u32 num_iftype_ext_capab; struct { u64 vif, peer; } tid_config_support;
	void (*reg_notifier)(struct wiphy *, struct regulatory_request *); char fw_version[32]; struct ieee80211_hw *hw; void *sta; RTW_MORE_WIPHY
};
#define NL80211_EXT_FEATURE_CAN_REPLACE_PTK0 0
#define NL80211_EXT_FEATURE_SCAN_RANDOM_SN 0
#define NL80211_EXT_FEATURE_SET_SCAN_DWELL 0
#define wiphy_ext_feature_set(w, f) ((void)(w))
#define wiphy_to_ieee80211_hw(w) ((w)->hw)
void wiphy_lock(struct wiphy *w); void wiphy_unlock(struct wiphy *w); bool rtw_wiphy_held(void);
#define lockdep_assert_wiphy(w) ((void)WARN_ON_ONCE(!rtw_wiphy_held()))
#define lockdep_is_held(l) 1
/* rfkill, the regulatory hint: to the station code */
void wiphy_rfkill_set_hw_state(struct wiphy *w, bool blocked);
#define wiphy_rfkill_start_polling(w) ((void)(w))
#define wiphy_rfkill_stop_polling(w) ((void)(w))
#define regulatory_hint(w, a) ((void)(w), (void)(a), 0)
struct wiphy_work { struct work_struct w; }; struct wiphy_delayed_work { struct wiphy_work work; };
typedef void (*wiphy_work_func_t)(struct wiphy *, struct wiphy_work *);
#define wiphy_work_init(x, f) rtw_work_init(&(x)->w, (work_func_t)(void *)(f), 1)
#define wiphy_delayed_work_init(d, f) wiphy_work_init(&(d)->work, f)
#define wiphy_work_queue(y, x) ((void)(y), rtw_work_queue(&(x)->w, 0, false))
#define wiphy_work_cancel(y, x) ((void)(y), rtw_work_cancel(&(x)->w, false))
#define wiphy_delayed_work_queue(y, d, ms) ((void)(y), rtw_work_queue(&(d)->work.w, ms, true))
#define wiphy_delayed_work_cancel(y, d) ((void)(y), rtw_work_cancel(&(d)->work.w, false))
void wiphy_delayed_work_flush(struct wiphy *w, struct wiphy_delayed_work *d);
extern struct wiphy *rtw_wiphy;	/* what a wiphy work's function gets */

enum ieee80211_hw_flags { IEEE80211_HW_SIGNAL_DBM, IEEE80211_HW_HAS_RATE_CONTROL, IEEE80211_HW_MFP_CAPABLE, IEEE80211_HW_REPORTS_TX_ACK_STATUS,
	IEEE80211_HW_AMPDU_AGGREGATION, IEEE80211_HW_RX_INCLUDES_FCS, IEEE80211_HW_TX_AMSDU, IEEE80211_HW_SUPPORT_FAST_XMIT, IEEE80211_HW_SUPPORTS_AMSDU_IN_AMPDU,
	IEEE80211_HW_SUPPORTS_PS, IEEE80211_HW_SUPPORTS_DYNAMIC_PS, IEEE80211_HW_SINGLE_SCAN_ON_ALL_BANDS, IEEE80211_HW_SUPPORTS_MULTI_BSSID,
	IEEE80211_HW_WANT_MONITOR_VIF, IEEE80211_HW_CHANCTX_STA_CSA, IEEE80211_HW_SUPPORTS_VHT_EXT_NSS_BW, IEEE80211_HW_CONNECTION_MONITOR,
	IEEE80211_HW_AP_LINK_PS, IEEE80211_HW_FETCHED_IS_DONE /* ours: a frame is reported before it is on the air */, IEEE80211_HW_NUM };
struct ieee80211_conf { u32 flags; struct cfg80211_chan_def chandef; RTW_MORE_CONF };
enum { IEEE80211_CONF_MONITOR = 1, IEEE80211_CONF_PS = 2, IEEE80211_CONF_IDLE = 4 };
enum { IEEE80211_CONF_CHANGE_MONITOR = 1, IEEE80211_CONF_CHANGE_CHANNEL = 2, IEEE80211_CONF_CHANGE_IDLE = 4, IEEE80211_CONF_CHANGE_PS = 8 };
struct ieee80211_hw { struct ieee80211_conf conf; struct wiphy *wiphy; void *priv; const struct ieee80211_ops *ops; u32 flags, extra_tx_headroom, radiotap_mcs_details, radiotap_vht_details;
	int vif_data_size, sta_data_size, txq_data_size, chanctx_data_size; u16 queues, max_rx_aggregation_subframes, max_tx_aggregation_subframes; u8 uapsd_max_sp_len, uapsd_queues; RTW_MORE_HW };
#define ieee80211_hw_set(h, f) ((void)((h)->flags |= BIT(IEEE80211_HW_##f)))
#define ieee80211_hw_check(h, f) (((h)->flags >> IEEE80211_HW_##f) & 1)
#define SET_IEEE80211_DEV(h, d) ((void)(d))
#define SET_IEEE80211_PERM_ADDR(h, a) memcpy((h)->wiphy->perm_addr, a, 6)
#define IEEE80211_RADIOTAP_MCS_HAVE_FEC 0	/* no monitor mode, so no radiotap */
#define IEEE80211_RADIOTAP_MCS_HAVE_STBC 0
#define IEEE80211_RADIOTAP_VHT_KNOWN_STBC 0
#define IEEE80211_RADIOTAP_VHT_KNOWN_BEAMFORMED 0
/* core.h sizes the headroom of received frames with these (layouts: radiotap.org) */
struct ieee80211_radiotap_vht { __le16 known; u8 flags, bandwidth, mcs_nss[4], coding, group_id; __le16 partial_aid; } __packed;
struct ieee80211_radiotap_he { __le16 data1, data2, data3, data4, data5, data6; };
struct ieee80211_radiotap_he_mu { __le16 flags1, flags2; u8 ru_ch1[4], ru_ch2[4]; };
struct ieee80211_radiotap_tlv { __le16 type, len; u8 data[]; };
struct ieee80211_radiotap_eht_usig { __le32 common, value, mask; };
struct ieee80211_radiotap_eht { __le32 known, data[9], user_info[]; };
#define IEEE80211_WMM_IE_STA_QOSINFO_SP_ALL 0
struct ieee80211_hw *ieee80211_alloc_hw(size_t priv, const struct ieee80211_ops *ops);
void ieee80211_free_hw(struct ieee80211_hw *hw);
int ieee80211_register_hw(struct ieee80211_hw *hw); void ieee80211_unregister_hw(struct ieee80211_hw *hw);

/* ---- interface, channel context, station ---- */
enum { BSS_CHANGED_ASSOC = 1, BSS_CHANGED_ERP_SLOT = 2, BSS_CHANGED_BSSID = 4, BSS_CHANGED_BEACON = 8, BSS_CHANGED_ARP_FILTER = 0x10, BSS_CHANGED_CQM = 0x20,
	BSS_CHANGED_PS = 0x40, BSS_CHANGED_P2P_PS = 0x80, BSS_CHANGED_MU_GROUPS = 0x100, BSS_CHANGED_HE_BSS_COLOR = 0x200, BSS_CHANGED_MLD_VALID_LINKS = 0x400, BSS_CHANGED_TPE = 0x800 };
enum ieee80211_ap_reg_power { IEEE80211_REG_UNSET_AP, IEEE80211_REG_LPI_AP, IEEE80211_REG_SP_AP, IEEE80211_REG_VLP_AP };
#define IEEE80211_TPE_CAT_6GHZ_DEFAULT 0
struct ieee80211_parsed_tpe_eirp { bool valid; s8 power[5]; u8 count; }; struct ieee80211_parsed_tpe_psd { bool valid; s8 power[16]; u8 count, n; };
struct ieee80211_parsed_tpe { struct ieee80211_parsed_tpe_eirp max_local[2], max_reg_client[2]; struct ieee80211_parsed_tpe_psd psd_local[2], psd_reg_client[2]; };
struct ieee80211_chan_req { struct cfg80211_chan_def oper, ap; };
struct ieee80211_chanctx_conf { struct cfg80211_chan_def def, min_def, ap; bool radar_enabled; u8 drv_priv[] __aligned(8); };
enum { IEEE80211_CHANCTX_CHANGE_WIDTH = 1, IEEE80211_CHANCTX_CHANGE_PUNCTURING = 2 };
enum nl80211_cqm_rssi_threshold_event { NL80211_CQM_RSSI_THRESHOLD_EVENT_LOW, NL80211_CQM_RSSI_THRESHOLD_EVENT_HIGH };
struct ieee80211_bss_conf {
	RTW_MORE_BSS_CONF
	struct ieee80211_vif *vif; const u8 *bssid; unsigned link_id; u8 addr[6], transmitter_bssid[6], dtim_period, bssid_index, bssid_indicator;
	u16 beacon_int; u32 basic_rates; bool use_short_slot, he_support, eht_support, nontransmitted, csa_active; s32 cqm_rssi_thold; u32 cqm_rssi_hyst;
	struct ieee80211_chan_req chanreq; struct ieee80211_chanctx_conf *chanctx_conf; struct { u8 color; bool enabled; } he_bss_color;
	struct { u32 params; u16 nss_set; } he_oper; struct { u8 membership[8], position[16]; } mu_group; struct ieee80211_p2p_noa_attr p2p_noa_attr; enum ieee80211_ap_reg_power power_type; struct ieee80211_parsed_tpe tpe;
};
enum { IEEE80211_VIF_BEACON_FILTER = 1, IEEE80211_VIF_SUPPORTS_CQM_RSSI = 2 };
struct ieee80211_txq { struct ieee80211_vif *vif; struct ieee80211_sta *sta; u8 tid, ac; struct sk_buff_head q; struct list_head sched; bool scheduled; u8 drv_priv[] __aligned(8); };
struct ieee80211_vif {
	enum nl80211_iftype type; u8 addr[6]; bool p2p; u32 driver_flags; u16 active_links, valid_links; struct { bool assoc, ps, ibss_joined; u16 aid; u8 ap_addr[6]; __be32 arp_addr_list[4]; int arp_addr_cnt; RTW_MORE_VIF_CFG } cfg;
	struct ieee80211_bss_conf bss_conf, *link_conf[IEEE80211_MLD_MAX_NUM_LINKS]; struct ieee80211_txq *txq; RTW_MORE_VIF u8 drv_priv[] __aligned(8);
};
#define ieee80211_vif_is_mld(v) ((v)->valid_links != 0)
#define ieee80211_vif_usable_links(v) ((v)->valid_links)
#define ieee80211_vif_type_p2p(v) ((v)->type)
#define ieee80211_set_active_links(v, l) ((void)(v), (void)(l), -EOPNOTSUPP)
#define ieee80211_vif_to_wdev(v) NULL
enum ieee80211_sta_state { IEEE80211_STA_NOTEXIST, IEEE80211_STA_NONE, IEEE80211_STA_AUTH, IEEE80211_STA_ASSOC, IEEE80211_STA_AUTHORIZED };
enum ieee80211_sta_rx_bandwidth { IEEE80211_STA_RX_BW_20, IEEE80211_STA_RX_BW_40, IEEE80211_STA_RX_BW_80, IEEE80211_STA_RX_BW_160, IEEE80211_STA_RX_BW_320 };
struct ieee80211_link_sta { struct ieee80211_sta *sta; u8 addr[6], link_id, rx_nss; u32 supp_rates[NUM_NL80211_BANDS]; enum ieee80211_sta_rx_bandwidth bandwidth;
	struct ieee80211_sta_ht_cap ht_cap; struct ieee80211_sta_vht_cap vht_cap; struct ieee80211_sta_he_cap he_cap; struct ieee80211_he_6ghz_capa he_6ghz_capa; struct ieee80211_sta_eht_cap eht_cap; struct ieee80211_sta_agg agg; RTW_MORE_LINK_STA };
struct ieee80211_sta { u8 addr[6]; u16 aid, max_amsdu_subframes, valid_links; bool tdls, mlo, wme, mfp; struct ieee80211_link_sta deflink, *link[IEEE80211_MLD_MAX_NUM_LINKS];
	struct ieee80211_txq *txq[IEEE80211_NUM_TIDS + 1]; struct ieee80211_vif *vif; RTW_MORE_STA u8 drv_priv[] __aligned(8); };
struct ieee80211_sta *ieee80211_find_sta(struct ieee80211_vif *v, const u8 *addr);
void ieee80211_iterate_stations_atomic(struct ieee80211_hw *hw, void (*f)(void *, struct ieee80211_sta *), void *arg);
struct ieee80211_sta *rtw_first_sta(struct ieee80211_hw *hw);	/* there is one at most: the access point */
#define for_each_station(s, h) for ((s) = rtw_first_sta(h); (s); (s) = NULL)
#define IEEE80211_IFACE_ITER_NORMAL 0
void ieee80211_iterate_active_interfaces_atomic(struct ieee80211_hw *hw, u32 f, void (*fn)(void *, u8 *, struct ieee80211_vif *), void *arg);
#define ieee80211_sta_recalc_aggregates(s) ((void)(s))
#define ieee80211_sta_ps_transition(s, on) ((void)(s))
#define ieee80211_sta_pspoll(s) ((void)(s))
#define ieee80211_sta_uapsd_trigger(s, t) ((void)(s))
struct ieee80211_vif_chanctx_switch { struct ieee80211_vif *vif; struct ieee80211_bss_conf *link_conf; struct ieee80211_chanctx_conf *old_ctx, *new_ctx; };
enum ieee80211_chanctx_switch_mode { CHANCTX_SWMODE_REASSIGN_VIF, CHANCTX_SWMODE_SWAP_CONTEXTS };

/* ---- keys ---- */
enum ieee80211_key_len { WLAN_KEY_LEN_CCMP = 16 };
enum set_key_cmd { SET_KEY, DISABLE_KEY };
enum { IEEE80211_KEY_FLAG_GENERATE_IV = 1, IEEE80211_KEY_FLAG_GENERATE_MMIC = 2, IEEE80211_KEY_FLAG_PAIRWISE = 4, IEEE80211_KEY_FLAG_SW_MGMT_TX = 8 };
struct ieee80211_key_conf { atomic64_t tx_pn; u32 cipher; u16 flags; u8 hw_key_idx, icv_len, iv_len; s8 keyidx, link_id; u8 keylen; u8 key[]; };
void ieee80211_iter_keys_rcu(struct ieee80211_hw *hw, struct ieee80211_vif *vif, void (*it)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, struct ieee80211_key_conf *, void *), void *arg);
struct cfg80211_gtk_rekey_data { const u8 *kek, *kck, *replay_ctr; u32 akm; u8 kek_len, kck_len; };

/* ---- frames to and from the driver ---- */
enum { IEEE80211_TX_CTL_AMPDU = 1, IEEE80211_TX_CTL_NO_ACK = 2, IEEE80211_TX_CTL_REQ_TX_STATUS = 4, IEEE80211_TX_CTL_SEND_AFTER_DTIM = 8, IEEE80211_TX_CTL_TX_OFFCHAN = 0x10,
	IEEE80211_TX_CTL_INJECTED = 0x20, IEEE80211_TX_CTL_NO_CCK_RATE = 0x40, IEEE80211_TX_STAT_ACK = 0x80, IEEE80211_TX_STAT_NOACK_TRANSMITTED = 0x100, IEEE80211_TX_STAT_AMPDU = 0x200 };
enum mac80211_rate_control_flags { IEEE80211_TX_RC_MCS = 1, IEEE80211_TX_RC_40_MHZ_WIDTH = 2, IEEE80211_TX_RC_80_MHZ_WIDTH = 4, IEEE80211_TX_RC_160_MHZ_WIDTH = 8, IEEE80211_TX_RC_SHORT_GI = 16, IEEE80211_TX_RC_VHT_MCS = 32 };
#define IEEE80211_TX_CTRL_PORT_CTRL_PROTO 1
struct ieee80211_tx_rate { s8 idx; u16 count, flags; };
struct ieee80211_tx_info { u32 flags; u8 band, hw_queue; u16 tx_time_est;
	union { struct { struct ieee80211_tx_rate rates[4]; struct ieee80211_vif *vif; struct ieee80211_key_conf *hw_key; u32 flags; } control;
		struct { struct ieee80211_tx_rate rates[4]; s32 ack_signal; u8 ampdu_ack_len, ampdu_len; RTW_MORE_TX_STATUS } status; void *driver_data[8]; void *rate_driver_data[5]; }; };
_Static_assert(sizeof(struct ieee80211_tx_info) <= sizeof_field(struct sk_buff, cb), "cb too small");
#define IEEE80211_SKB_CB(s) ((struct ieee80211_tx_info *)(void *)(s)->cb)
#define ieee80211_tx_info_clear_status(i) memset(&(i)->status, 0, sizeof((i)->status))
struct ieee80211_tx_control { struct ieee80211_sta *sta; };
void ieee80211_tx_status_ni(struct ieee80211_hw *hw, struct sk_buff *s);
#define ieee80211_tx_status_irqsafe(h, s) ieee80211_tx_status_ni(h, s)
void ieee80211_free_txskb(struct ieee80211_hw *hw, struct sk_buff *s);
struct sk_buff *ieee80211_tx_dequeue_ni(struct ieee80211_hw *hw, struct ieee80211_txq *q);
void ieee80211_schedule_txq(struct ieee80211_hw *hw, struct ieee80211_txq *q);
struct ieee80211_txq *ieee80211_next_txq(struct ieee80211_hw *hw, u8 ac);
void ieee80211_return_txq(struct ieee80211_hw *hw, struct ieee80211_txq *q, bool force);
void ieee80211_txq_schedule_start(struct ieee80211_hw *hw, u8 ac);
#define ieee80211_txq_schedule_end(h, ac) ((void)(h))
void ieee80211_txq_get_depth(struct ieee80211_txq *q, unsigned long *frames, unsigned long *bytes);
void ieee80211_stop_queues(struct ieee80211_hw *hw); void ieee80211_wake_queues(struct ieee80211_hw *hw);
enum { RX_FLAG_DECRYPTED = 1, RX_FLAG_FAILED_FCS_CRC = 2, RX_FLAG_MACTIME_START = 4, RX_FLAG_NO_SIGNAL_VAL = 8, RX_FLAG_AMPDU_DETAILS = 0x10, RX_FLAG_IV_STRIPPED = 0x20 };
enum { RX_ENC_LEGACY, RX_ENC_HT, RX_ENC_VHT, RX_ENC_HE, RX_ENC_EHT };
enum { RX_ENC_FLAG_SHORT_GI = 1, RX_ENC_FLAG_LDPC = 2, RX_ENC_FLAG_STBC_MASK = 0x0c, RX_ENC_FLAG_BF = 0x10 };
struct ieee80211_rx_status { u64 mactime, boottime_ns; u32 flag, ampdu_reference; u16 freq; u8 enc_flags, encoding, bw, rate_idx, nss, band, chains; s8 signal, chain_signal[4];
	u8 he_gi, he_ru, he_dcm, link_valid, link_id; struct { u8 ru, gi; } eht; };
_Static_assert(sizeof(struct ieee80211_rx_status) <= sizeof_field(struct sk_buff, cb), "cb too small");
#define IEEE80211_SKB_RXCB(s) ((struct ieee80211_rx_status *)(void *)(s)->cb)
void ieee80211_rx_napi(struct ieee80211_hw *hw, struct ieee80211_sta *sta, struct sk_buff *s, struct napi_struct *n);
struct sk_buff *ieee80211_probereq_get(struct ieee80211_hw *hw, const u8 *src, const u8 *ssid, size_t ssid_len, size_t tailroom);
struct sk_buff *ieee80211_nullfunc_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif, int link, bool qos);
struct sk_buff *ieee80211_pspoll_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
/* an access point's: this driver is only ever a station */
#define ieee80211_proberesp_get(h, v) ((struct sk_buff *)NULL)
#define ieee80211_beacon_get_tim(h, v, t, l, k) ((void)(t), (void)(l), (struct sk_buff *)NULL)
#define ieee80211_beacon_cntdwn_is_complete(v, l) false
#define ieee80211_csa_finish(v, l) ((void)(v))

/* ---- scan, filters, block ack, events ---- */
struct cfg80211_ssid { u8 ssid[32], ssid_len; };
enum { NL80211_SCAN_FLAG_RANDOM_ADDR = 1, NL80211_SCAN_FLAG_RANDOM_SN = 2, NL80211_SCAN_FLAG_COLOCATED_6GHZ = 4 };
struct cfg80211_scan_6ghz_params { u32 short_ssid, channel_idx; u8 bssid[6]; bool unsolicited_probe, short_ssid_valid, psc_no_listen; s8 psd_20; };
struct cfg80211_scan_request { struct cfg80211_ssid *ssids; int n_ssids; u32 n_channels, n_6ghz_params, flags; const u8 *ie; size_t ie_len; u16 duration; bool duration_mandatory, scan_6ghz, no_cck;
	u8 mac_addr[6], mac_addr_mask[6], bssid[6]; struct wiphy *wiphy; struct cfg80211_scan_6ghz_params *scan_6ghz_params; struct ieee80211_channel *channels[]; };
struct ieee80211_scan_ies { const u8 *ies[NUM_NL80211_BANDS]; size_t len[NUM_NL80211_BANDS]; const u8 *common_ies; size_t common_ie_len; };
struct ieee80211_scan_request { struct ieee80211_scan_ies ies; struct cfg80211_scan_request req; };
struct cfg80211_sched_scan_plan { u32 interval, iterations; }; struct cfg80211_match_set { struct cfg80211_ssid ssid; };
struct cfg80211_sched_scan_request { u64 reqid; struct cfg80211_ssid *ssids; int n_ssids; u32 n_channels, flags; const u8 *ie; size_t ie_len; struct cfg80211_match_set *match_sets; int n_match_sets;
	int n_scan_plans; struct cfg80211_sched_scan_plan *scan_plans; u32 delay; u8 mac_addr[6], mac_addr_mask[6]; struct ieee80211_channel *channels[]; };
struct cfg80211_scan_info { u64 scan_start_tsf; u8 tsf_bssid[6]; bool aborted; };
void ieee80211_scan_completed(struct ieee80211_hw *hw, struct cfg80211_scan_info *info);
struct cfg80211_bss_ies { u64 tsf; int len; u8 data[]; }; struct cfg80211_bss { struct ieee80211_channel *channel; const struct cfg80211_bss_ies *ies; u8 bssid[6]; };
void cfg80211_bss_iter(struct wiphy *w, struct cfg80211_chan_def *d, void (*it)(struct wiphy *, struct cfg80211_bss *, void *), void *arg);
enum { FIF_ALLMULTI = 1, FIF_FCSFAIL = 2, FIF_BCN_PRBRESP_PROMISC = 4, FIF_CONTROL = 8, FIF_OTHER_BSS = 0x10, FIF_PSPOLL = 0x20, FIF_PROBE_REQ = 0x40 };
enum ieee80211_ampdu_mlme_action { IEEE80211_AMPDU_RX_START, IEEE80211_AMPDU_RX_STOP, IEEE80211_AMPDU_TX_START, IEEE80211_AMPDU_TX_STOP_CONT, IEEE80211_AMPDU_TX_STOP_FLUSH,
	IEEE80211_AMPDU_TX_STOP_FLUSH_CONT, IEEE80211_AMPDU_TX_OPERATIONAL };
#define IEEE80211_AMPDU_TX_START_IMMEDIATE 1
struct ieee80211_ampdu_params { enum ieee80211_ampdu_mlme_action action; struct ieee80211_sta *sta; u16 tid, ssn, buf_size, timeout; bool amsdu; };
int ieee80211_start_tx_ba_session(struct ieee80211_sta *s, u16 tid, u16 timeout); int ieee80211_stop_tx_ba_session(struct ieee80211_sta *s, u16 tid);
void ieee80211_stop_tx_ba_cb_irqsafe(struct ieee80211_vif *v, const u8 *ra, u16 tid);
struct ieee80211_he_mu_edca_param_ac_rec { u8 aifsn, ecw_min_max, mu_edca_timer; } __packed;
struct ieee80211_tx_queue_params { u16 txop, cw_min, cw_max; u8 aifs; bool acm, uapsd, mu_edca; struct ieee80211_he_mu_edca_param_ac_rec mu_edca_param_rec; };
struct survey_info { struct ieee80211_channel *channel; u32 filled; s8 noise; RTW_MORE_SURVEY }; struct station_info { u64 filled; struct rate_info txrate; RTW_MORE_STATION_INFO };
#define SURVEY_INFO_NOISE_DBM 1
#define NL80211_STA_INFO_TX_BITRATE 8
enum { NL80211_TID_CONFIG_ATTR_AMPDU_CTRL = 1, NL80211_TID_CONFIG_ATTR_AMSDU_CTRL = 2 }; enum { NL80211_TID_CONFIG_ENABLE, NL80211_TID_CONFIG_DISABLE };
struct cfg80211_tid_cfg { u8 tids; u64 mask; int ampdu, amsdu; RTW_MORE_TID_CFG }; struct cfg80211_tid_config { const u8 *peer; u32 n_tid_conf; struct cfg80211_tid_cfg tid_conf[]; };
struct cfg80211_wowlan { bool any, disconnect, magic_pkt; struct cfg80211_sched_scan_request *nd_config; };
enum ieee80211_reconfig_type { IEEE80211_RECONFIG_TYPE_RESTART, IEEE80211_RECONFIG_TYPE_SUSPEND };
enum ieee80211_roc_type { IEEE80211_ROC_TYPE_NORMAL, IEEE80211_ROC_TYPE_MGMT_TX };
#define ieee80211_ready_on_channel(h) ((void)(h))
#define ieee80211_remain_on_channel_expired(h) ((void)(h))
void ieee80211_connection_loss(struct ieee80211_vif *v); void ieee80211_beacon_loss(struct ieee80211_vif *v);
#define ieee80211_cqm_rssi_notify(v, e, r, g) ((void)(v), (void)(r))
void ieee80211_restart_hw(struct ieee80211_hw *hw);
#define ieee80211_queue_work(h, w) ((void)(h), rtw_work_queue(w, 0, false))
#define ieee80211_queue_delayed_work(h, d, ms) ((void)(h), rtw_work_queue(&(d)->work, ms, false))

/* what the station code (rtw89_sta.c) calls in the driver, with its signatures */
struct ieee80211_ops {
	void (*tx)(struct ieee80211_hw *, struct ieee80211_tx_control *, struct sk_buff *);
	void (*wake_tx_queue)(struct ieee80211_hw *, struct ieee80211_txq *);
	int (*start)(struct ieee80211_hw *); void (*stop)(struct ieee80211_hw *, bool suspend);
	int (*config)(struct ieee80211_hw *, int radio, u32 changed);
	int (*add_interface)(struct ieee80211_hw *, struct ieee80211_vif *);
	int (*change_interface)(struct ieee80211_hw *, struct ieee80211_vif *, enum nl80211_iftype, bool p2p);
	void (*remove_interface)(struct ieee80211_hw *, struct ieee80211_vif *);
	void (*configure_filter)(struct ieee80211_hw *, unsigned int changed, unsigned int *flags, u64 mc);
	void (*vif_cfg_changed)(struct ieee80211_hw *, struct ieee80211_vif *, u64 changed);
	void (*link_info_changed)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, u64 changed);
	int (*start_ap)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *);
	void (*stop_ap)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *);
	int (*set_tim)(struct ieee80211_hw *, struct ieee80211_sta *, bool);
	int (*conf_tx)(struct ieee80211_hw *, struct ieee80211_vif *, unsigned int link, u16 ac, const struct ieee80211_tx_queue_params *);
	int (*sta_state)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, enum ieee80211_sta_state from, enum ieee80211_sta_state to);
	int (*set_key)(struct ieee80211_hw *, enum set_key_cmd, struct ieee80211_vif *, struct ieee80211_sta *, struct ieee80211_key_conf *);
	int (*ampdu_action)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_ampdu_params *);
	int (*get_survey)(struct ieee80211_hw *, int, struct survey_info *);
	int (*set_rts_threshold)(struct ieee80211_hw *, int radio, u32);
	void (*sta_statistics)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, struct station_info *);
	void (*flush)(struct ieee80211_hw *, struct ieee80211_vif *, u32 queues, bool drop);
	int (*set_bitrate_mask)(struct ieee80211_hw *, struct ieee80211_vif *, const struct cfg80211_bitrate_mask *);
	int (*set_antenna)(struct ieee80211_hw *, int radio, u32, u32); int (*get_antenna)(struct ieee80211_hw *, int radio, u32 *, u32 *);
	void (*sw_scan_start)(struct ieee80211_hw *, struct ieee80211_vif *, const u8 *); void (*sw_scan_complete)(struct ieee80211_hw *, struct ieee80211_vif *);
	void (*reconfig_complete)(struct ieee80211_hw *, enum ieee80211_reconfig_type);
	int (*hw_scan)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_scan_request *); void (*cancel_hw_scan)(struct ieee80211_hw *, struct ieee80211_vif *);
	int (*add_chanctx)(struct ieee80211_hw *, struct ieee80211_chanctx_conf *); void (*remove_chanctx)(struct ieee80211_hw *, struct ieee80211_chanctx_conf *);
	void (*change_chanctx)(struct ieee80211_hw *, struct ieee80211_chanctx_conf *, u32 changed);
	int (*assign_vif_chanctx)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, struct ieee80211_chanctx_conf *);
	void (*unassign_vif_chanctx)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, struct ieee80211_chanctx_conf *);
	int (*switch_vif_chanctx)(struct ieee80211_hw *, struct ieee80211_vif_chanctx_switch *, int, enum ieee80211_chanctx_switch_mode);
	void (*channel_switch_beacon)(struct ieee80211_hw *, struct ieee80211_vif *, struct cfg80211_chan_def *);
	int (*remain_on_channel)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_channel *, int, enum ieee80211_roc_type);
	int (*cancel_remain_on_channel)(struct ieee80211_hw *, struct ieee80211_vif *);
	int (*set_sar_specs)(struct ieee80211_hw *, const struct cfg80211_sar_specs *);
	void (*link_sta_rc_update)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_link_sta *, u32 changed);
	int (*set_tid_config)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, struct cfg80211_tid_config *);
	bool (*can_activate_links)(struct ieee80211_hw *, struct ieee80211_vif *, u16);
	int (*change_vif_links)(struct ieee80211_hw *, struct ieee80211_vif *, u16, u16, struct ieee80211_bss_conf **);
	int (*change_sta_links)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, u16, u16);
	void (*rfkill_poll)(struct ieee80211_hw *);
};
/* rtw89 uses these when the firmware has no scan offload or beacon filter; rtw89_sta.c does without the filter, and refuses firmware without the scan */
#define ieee80211_emulate_add_chanctx NULL
#define ieee80211_emulate_remove_chanctx NULL
#define ieee80211_emulate_change_chanctx NULL
#define ieee80211_emulate_switch_vif_chanctx NULL
enum { IEEE80211_RC_BW_CHANGED = 1, IEEE80211_RC_NSS_CHANGED = 2, IEEE80211_RC_SUPP_RATES_CHANGED = 4 };
#endif
