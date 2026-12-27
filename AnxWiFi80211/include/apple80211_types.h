/*
 * apple80211_types.h: request and event payloads, written by the clean team from the field tables in
 * the interface spec, chapters 02 (requests) and 03 (events) (section numbers next to each). Field names are ours.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>

#define ANX_PACKED __attribute__((packed))

/* IOReturn values used by the family (02 §2.1) */
enum : int {
	kAnxUnsupported = (int)0xe00002c7,
	kAnxError = (int)0xe00002bc,
	kAnxBadArgument = (int)0xe00002c2,
	kAnxBusy = (int)0xe00002d5,
	kAnxNotReady = (int)0xe00002d8,
	kAnxNoBandwidth = (int)0xe00002e2,
	kAnxAborted = (int)0xe00002eb,
};

/* 02 §2.2 */
struct apple80211_channel { uint32_t version, channel, flags; };
enum : uint32_t {
	kChan20MHz = 0x2, kChan40MHz = 0x4, kChan2GHz = 0x8, kChan5GHz = 0x10, kChanDFS = 0x100, kChan6GHz = 0x2000,
};

/* 02 §2.3: 16-bit chanspec, 20 MHz only here: channel | bw(2)<<11 | band<<14 (band 0 = 2.4, 3 = 5 GHz) */
static inline uint16_t anx_chanspec20(uint8_t ch) { return (uint16_t)(ch | (2u << 11) | ((ch > 14 ? 3u : 0u) << 14)); }
static inline uint8_t anx_chanspec_channel(uint16_t cs) { return (uint8_t)(cs & 0xff); }

/* 02 §3.1 */
struct apple80211_version_data { uint32_t version; uint16_t string_len; char string[0x182]; } ANX_PACKED;
static_assert(sizeof(apple80211_version_data) == 0x188, "version_data");
struct apple80211_capability_data { uint32_t version; uint8_t caps[24]; };
static_assert(sizeof(apple80211_capability_data) == 0x1c, "capability_data");
struct apple80211_power_data { uint32_t version, num_radios, power_state[4]; };
static_assert(sizeof(apple80211_power_data) == 0x18, "power_data");
struct apple80211_country_code_data { uint32_t version; char cc[3]; uint8_t pad; };

/* 02 §3.2 */
struct apple80211_channel_data { uint32_t version; apple80211_channel channel; };
struct anx_u32_data { uint32_t version, value; };              /* POWERSAVE, OP_MODE, NSS, MCS */
struct apple80211_rate_data { uint32_t version, num_radios, rate[4]; };
struct apple80211_rssi_data {
	uint32_t version, num_radios, unit;
	int32_t rssi[4], aggregate, rssi_ext[4], aggregate_ext;
};
static_assert(sizeof(apple80211_rssi_data) == 0x34, "rssi_data");
struct apple80211_txpower_data { uint32_t version, unit; int32_t value; };
struct apple80211_sup_channel_data {
	uint32_t version, count;
	apple80211_channel ch[400];
	uint32_t include_flags, exclude_flags;
	uint8_t use_default, country_given;
	char cc[3];
	uint8_t pad[3];
};
static_assert(__builtin_offsetof(apple80211_sup_channel_data, include_flags) == 0x12c8, "sup_channel");
struct apple80211_hw_mac_address { uint32_t version; uint8_t mac[6]; };

/* 02 §2.4 */
struct apple80211_key {
	uint32_t version, key_len, cipher;
	uint16_t flags, index;
	uint8_t key[64];
	uint32_t rsc_len;
	uint8_t rsc[8];
	uint8_t ea[6];
	uint8_t rest[0x32];
} ANX_PACKED;
static_assert(sizeof(apple80211_key) == 0x94, "apple80211_key");

/* 02 §2.5 */
struct BeaconMetaData {
	uint32_t ie_len;          /* 0x00 */
	uint16_t chanspec;        /* 0x04 */
	uint8_t ssid[32];         /* 0x06 */
	uint8_t ssid_len;         /* 0x26 */
	uint8_t primary_channel;  /* 0x27 */
	uint8_t pad0;             /* 0x28 */
	uint8_t bssid[6];         /* 0x29 */
	uint8_t pad1;             /* 0x2f */
	int32_t rssi;             /* 0x30 */
	int16_t noise;            /* 0x34 */
	int16_t snr;              /* 0x36 */
	uint16_t beacon_interval; /* 0x38 */
	uint16_t capability;      /* 0x3a */
	uint8_t nontx_index;      /* 0x3c */
	uint8_t pad2[3];
	uint32_t flags;           /* 0x40 */
} ANX_PACKED;
static_assert(sizeof(BeaconMetaData) == 0x44, "BeaconMetaData");
enum : uint32_t {
	kBMD_SSIDValid = 0x2, kBMD_RSSIOnChannel = 0x40, kBMD_FromBeacon = 0x80, kBMD_NoiseValid = 0x1000,
	kBMD_RSSIValid = 0x4000,
};

/* 02 §4.2 */
struct apple80211ChannelInfoEntry { uint16_t chanspec; uint8_t vals[4]; uint8_t v6; uint8_t flags; } ANX_PACKED;
struct apple80211ChannelInfo {
	apple80211ChannelInfoEntry e[400];
	uint16_t count;
	uint16_t unk1;
	uint8_t unk2;
	uint8_t six_ghz_allowed;
} ANX_PACKED;
static_assert(sizeof(apple80211ChannelInfo) == 0xc86, "ChannelInfo");

/* 02 §4.3 (offsets only for the fields we read) */
enum : uint32_t {
	kSR_BSSID = 0x14, kSR_SSIDLen = 0x1c, kSR_SSID = 0x20, kSR_ScanType = 0x40, kSR_ChanCount = 0x54,
	kSR_Channels = 0x58, kSR_SSIDCount = 0x1318, kSR_SSIDList = 0x131c, kSR_Size = 0x1550,
};

/* 02 §4.5 */
enum : uint32_t {
	kAC_AuthLower = 0x10, kAC_AuthUpper = 0x14, kAC_AuthUpperExt = 0x18, kAC_SSIDLen = 0x1c, kAC_SSID = 0x20,
	kAC_Key = 0x40, kAC_RSNIELen = 0xd4, kAC_RSNIE = 0xd6, kAC_Flags = 0x1e4, kAC_PMKLen = 0x1f0, kAC_PMK = 0x1f4 /* with cipher 10 */, kAC_CandCount = 0x214,
	kAC_Cands = 0x218, kAC_Size = 0x6fc,
};
enum : uint32_t { kAuthUpperNone = 0, kAuthUpperWPAPSK = 0x2, kAuthUpperWPA2_8021X = 0x4, kAuthUpperWPA2PSK = 0x8,
    kAuthUpperWPA3SAE = 0x1000 };

/* 02 §4.6 */
enum : uint32_t { kLN_IEEEReason = 0x0a };

/* 02 §4.8 */
struct apple80211_wcl_update_link_state {
	uint8_t bssid[6];
	uint8_t pad;
	uint8_t link_up;      /* 0x07 */
	uint8_t set_link_up;  /* 0x08 */
	uint8_t set_bssid;    /* 0x09 */
	uint8_t pad2[2];
	uint32_t reason;      /* 0x0c */
	uint32_t reason2;     /* 0x10 */
} ANX_PACKED;

/* ---- events (03) ---- */
enum : uint32_t {
	kEvPowerChanged = 1, kEvResetInterface = 49, kEvDriverAvailable = 55, kEvSupplicant = 76,
	kEvScanResult = 201, kEvDeauthReceived = 203, kEvAuthAssocComplete = 211, kEvConnectComplete = 213,
	kEvJoinAbortComplete = 214, kEvLinkStatus = 216, kEvScanDone = 237,
	kEvLinkQuality = 39,
};
/* 39 RSSI_CHANGED, the link-quality report (03 §3.15): exactly 0x250 bytes or WCL drops it. Offsets of the fields
 * we fill; everything else stays 0. */
enum : uint32_t {
	kLQM_Size = 0x250,
	kLQM_RSSIValid = 0x000, kLQM_RSSI = 0x004, kLQM_SNRValid = 0x00b, kLQM_SNR = 0x00c, kLQM_NoiseValid = 0x00e,
	kLQM_Noise = 0x010, kLQM_TxFailed = 0x064, kLQM_TxRetries = 0x068, kLQM_TxFrames = 0x06c, kLQM_RxRetries = 0x070,
	kLQM_RxFrames = 0x074, kLQM_Beacons = 0x078, kLQM_Beacons2 = 0x07c, kLQM_CountersValid = 0x080,
	kLQM_TxRate = 0x090, kLQM_RxRate = 0x098, kLQM_RxDropped = 0x09c, kLQM_ReportValid = 0x230, kLQM_CountersNew = 0x231,
};
/* 434 WCL_TRAFFIC_COUNTERS (02 §4.12): running totals, WCL takes the differences */
struct anx_wcl_traffic_counters {
	uint64_t infra_rt_tx, infra_rt_rx, infra_tx, infra_rx, other_rt_tx, nan_rt_tx, timestamp_ns;
} ANX_PACKED;
static_assert(sizeof(anx_wcl_traffic_counters) == 0x38, "434");
struct anx_ev_driver_available {        /* 03 §3.1, 0xf8 */
	uint32_t kind, flags, available, event_id, reason, sub_reason, minor_reason;
	char reason_str[0x80];
	uint8_t fault[0xf8 - 0x9c];
} ANX_PACKED;
static_assert(sizeof(anx_ev_driver_available) == 0xf8, "ev 55");
struct anx_ev_auth_assoc {              /* 03 §3.6, 0x1c */
	uint16_t status, ext_status;
	uint8_t auth_valid;
	uint8_t bssid[6];
	uint8_t pad;
	uint32_t auth_status, auth_reason, assoc_status, assoc_reason;
} ANX_PACKED;
static_assert(sizeof(anx_ev_auth_assoc) == 0x1c, "ev 211");
struct anx_ev_link_status {             /* 03 §3.8, 0x10 */
	uint8_t bssid[6];
	uint8_t link_up, debounce;
	uint32_t reason, zero;
} ANX_PACKED;
static_assert(sizeof(anx_ev_link_status) == 0x10, "ev 216");
struct anx_ev_supplicant {              /* 03 §3.9, 0x28 */
	uint32_t status, reason, result, transition_disable, t[5];
	uint8_t join_in_progress, pad[3];
} ANX_PACKED;
static_assert(sizeof(anx_ev_supplicant) == 0x28, "ev 76");
struct anx_ev_connect_complete {        /* 03 §3.10, 0xa4 */
	uint16_t status, ext_status;
	struct { uint8_t bssid[6]; uint8_t pad[2]; uint32_t assoc_status, assoc_reason; } ANX_PACKED cand[10];
} ANX_PACKED;
static_assert(sizeof(anx_ev_connect_complete) == 0xa4, "ev 213");
struct anx_ev_deauth {                  /* 03 §3.11, 0x14 */
	uint32_t status, reason;
	uint16_t ieee_reason;
	uint8_t bssid[6];
	uint8_t is_deauth, pad[3];
} ANX_PACKED;
static_assert(sizeof(anx_ev_deauth) == 0x14, "ev 203");

/* wrapped status words (03 §1.1) */
static inline uint32_t anx_wrap_status(uint32_t s) { return s ? (0xe0820400u | (s & 0xff)) : 0; }
static inline uint32_t anx_wrap_reason(uint32_t r) { return r ? (0xe0821000u | (r & 0xff)) : 0; }
static inline uint32_t anx_wrap_deauth(uint32_t r) { return r ? (0xe0823000u | (r & 0xff)) : 0; }
