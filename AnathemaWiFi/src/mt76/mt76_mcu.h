/* SPDX-License-Identifier: ISC */
/*
 * The MT7921/MT7922 firmware interface ("connac2"): TX and RX descriptors, the MCU command and event headers, the
 * firmware image formats, and the commands a station needs.
 *
 * Ported from Linux v6.18.67 drivers/net/wireless/mediatek/mt76: mt76_connac_mcu.h and mt76_connac.h (Copyright (C)
 * 2020 MediaTek Inc.), mt76_connac2_mac.h (Copyright (C) 2022 MediaTek Inc.), mt7921/mcu.h, mt7921/mt7921.h and
 * mt7921/mcu.c (Copyright (C) 2020 MediaTek Inc.), mt76_connac_mcu.c and mt76_connac_mac.c (Copyright (C) 2020
 * MediaTek Inc.); each is SPDX ISC there. Names kept; reduced to what the backend uses; little endian, as the chip.
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby
 * granted, provided that the above copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING
 * ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL,
 * DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE
 * USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#ifndef ANX_MT76_MCU_H
#define ANX_MT76_MCU_H
#include <stdint.h>
#include "mt76_regs.h"

#define MT_PACKED __attribute__((packed))

/* ---- TX descriptor (TXD, 8 dwords) ------------------------------------------------------------------------ */
#define MT_TXD_SIZE			32
enum { MT_HDR_FORMAT_802_3, MT_HDR_FORMAT_CMD, MT_HDR_FORMAT_802_11 };
enum { MT_TX_TYPE_CT, MT_TX_TYPE_SF, MT_TX_TYPE_CMD, MT_TX_TYPE_FW };
#define MT_LMAC_AC01			0x01	/* best effort */
#define MT_LMAC_AC03			0x03	/* voice */
#define MT_LMAC_ALTX0			0x10	/* management */
#define MT_TX_MCU_PORT_RX_Q0		0x20
#define MT_TX_PORT_IDX_MCU		1
#define MT_TXD0_Q_IDX			MT_GENMASK(31, 25)
#define MT_TXD0_PKT_FMT			MT_GENMASK(24, 23)
#define MT_TXD0_TX_BYTES		MT_GENMASK(15, 0)
#define MT_TXD1_LONG_FORMAT		MT_BIT(31)
#define MT_TXD1_OWN_MAC			MT_GENMASK(29, 24)
#define MT_TXD1_TID			MT_GENMASK(22, 20)
#define MT_TXD1_HDR_FORMAT		MT_GENMASK(17, 16)
#define MT_TXD1_HDR_INFO		MT_GENMASK(15, 11)
#define MT_TXD1_WLAN_IDX		MT_GENMASK(9, 0)
#define MT_TXD2_FIX_RATE		MT_BIT(31)
#define MT_TXD2_HTC_VLD			MT_BIT(13)
#define MT_TXD2_MULTICAST		MT_BIT(10)
#define MT_TXD2_FRAME_TYPE		MT_GENMASK(5, 4)
#define MT_TXD2_SUB_TYPE		MT_GENMASK(3, 0)
#define MT_TXD3_BA_DISABLE		MT_BIT(28)
#define MT_TXD3_REM_TX_COUNT		MT_GENMASK(15, 11)
#define MT_TXD3_PROTECT_FRAME		MT_BIT(1)
#define MT_TXD5_PID			MT_GENMASK(7, 0)
#define MT_PACKET_ID_NO_SKB		1	/* acknowledged, no report wanted (0 means no acknowledgement) */
#define MT_TXD6_TX_RATE			MT_GENMASK(29, 16)
#define MT_TXD6_FIXED_BW		MT_BIT(2)
#define MT_TXD7_TYPE			MT_GENMASK(21, 20)
#define MT_TXD7_SUB_TYPE		MT_GENMASK(19, 16)
#define MT_TXD7_SPE_IDX			MT_GENMASK(15, 11)
#define MT_TX_RATE_MODE			MT_GENMASK(9, 6)
#define MT_TX_RATE_IDX			MT_GENMASK(5, 0)
enum { MT_PHY_TYPE_CCK, MT_PHY_TYPE_OFDM };

/* the TXP after a data frame's TXD: buffer tokens and where the frame is (struct mt76_connac_hw_txp) */
struct mt76_connac_txp_ptr {
	uint32_t buf0;
	uint16_t len0;
	uint16_t len1;
	uint32_t buf1;
} MT_PACKED;
struct mt76_connac_hw_txp {
	uint16_t msdu_id[4];
	struct mt76_connac_txp_ptr ptr[2];
} MT_PACKED;
#define MT_MSDU_ID_VALID		0x8000
#define MT_TXD_LEN_LAST			0x8000
#define MT_TXD_LEN_MASK			0x0fff

/* ---- RX descriptor (RXD) and what else arrives on the rings ----------------------------------------------- */
#define MT_RXD0_LENGTH			MT_GENMASK(15, 0)
#define MT_RXD0_PKT_FLAG		MT_GENMASK(19, 16)
#define MT_RXD0_PKT_TYPE		MT_GENMASK(31, 27)
enum { PKT_TYPE_TXS = 0, PKT_TYPE_NORMAL = 2, PKT_TYPE_TXRX_NOTIFY = 6, PKT_TYPE_RX_EVENT = 7,
       PKT_TYPE_NORMAL_MCU = 8 };
#define MT_RXD1_NORMAL_WLAN_IDX		MT_GENMASK(9, 0)
#define MT_RXD1_NORMAL_GROUP_1		MT_BIT(11)
#define MT_RXD1_NORMAL_GROUP_2		MT_BIT(12)
#define MT_RXD1_NORMAL_GROUP_3		MT_BIT(13)
#define MT_RXD1_NORMAL_GROUP_4		MT_BIT(14)
#define MT_RXD1_NORMAL_GROUP_5		MT_BIT(15)
#define MT_RXD1_NORMAL_SEC_MODE		MT_GENMASK(20, 16)
#define MT_RXD1_NORMAL_KEY_ID		MT_GENMASK(22, 21)
#define MT_RXD1_NORMAL_CM		MT_BIT(23)
#define MT_RXD1_NORMAL_CLM		MT_BIT(24)
#define MT_RXD1_NORMAL_ICV_ERR		MT_BIT(25)
#define MT_RXD1_NORMAL_FCS_ERR		MT_BIT(27)
#define MT_RXD1_NORMAL_BAND_IDX		MT_BIT(28)
#define MT_RXD2_NORMAL_HDR_TRANS	MT_BIT(13)
#define MT_RXD2_NORMAL_HDR_OFFSET	MT_GENMASK(15, 14)
#define MT_RXD2_NORMAL_AMSDU_ERR	MT_BIT(23)
#define MT_RXD2_NORMAL_MAX_LEN_ERROR	MT_BIT(24)
#define MT_RXD2_NORMAL_HDR_TRANS_ERROR	MT_BIT(25)
#define MT_RXD3_NORMAL_CH_FREQ		MT_GENMASK(15, 8)
#define MT_RXD3_NORMAL_ADDR_TYPE	MT_GENMASK(17, 16)
#define MT_RXD3_NORMAL_U2M		1
#define MT_RXD6_FRAME_CONTROL		MT_GENMASK(15, 0)
#define MT_CIPHER_AES_CCMP		4
#define MT_PRXV_RCPI0			MT_GENMASK(7, 0)
#define MT_PRXV_RCPI1			MT_GENMASK(15, 8)
static inline int mt76_rcpi_to_dbm(uint32_t rcpi) { return ((int)rcpi - 220) / 2; }

struct mt76_connac_tx_free {
	uint16_t rx_byte_cnt;
	uint16_t ctrl;
	uint32_t txd;
} MT_PACKED;
#define MT_TX_FREE_MSDU_CNT		MT_GENMASK(9, 0)
#define MT_TX_FREE_PAIR			MT_BIT(31)
#define MT_TX_FREE_MSDU_ID		MT_GENMASK(30, 16)
#define MT_TX_FREE_STATUS		MT_GENMASK(14, 13)

/* ---- the MCU command and event headers -------------------------------------------------------------------- */
#define MCU_PQ_ID(p, q)			(((p) << 15) | ((q) << 10))
#define MCU_PKT_ID			0xa0
enum { MCU_Q_QUERY, MCU_Q_SET, MCU_Q_RESERVED, MCU_Q_NA };
#define MCU_S2D_H2N			0
#define MCU_CMD_UNI_EXT_ACK		7	/* ack | unified | set */

struct mt76_connac2_mcu_txd {
	uint32_t txd[8];
	uint16_t len;
	uint16_t pq_id;
	uint8_t cid;
	uint8_t pkt_type;
	uint8_t set_query;
	uint8_t seq;
	uint8_t uc_d2b0_rev;
	uint8_t ext_cid;
	uint8_t s2d_index;
	uint8_t ext_cid_ack;
	uint32_t rsv[5];
} MT_PACKED;
struct mt76_connac2_mcu_uni_txd {
	uint32_t txd[8];
	uint16_t len;
	uint16_t cid;
	uint8_t rsv;
	uint8_t pkt_type;
	uint8_t frag_n;
	uint8_t seq;
	uint16_t checksum;
	uint8_t s2d_index;
	uint8_t option;
	uint8_t rsv1[4];
} MT_PACKED;
struct mt76_connac2_mcu_rxd {
	uint32_t rxd[6];
	uint16_t len;
	uint16_t pkt_type_id;
	uint8_t eid;
	uint8_t seq;
	uint8_t option;
	uint8_t rsv;
	uint8_t ext_eid;
	uint8_t rsv1[2];
	uint8_t s2d_index;
} MT_PACKED;
#define MCU_UNI_CMD_UNSOLICITED_EVENT	MT_BIT(2)

/* command words: the id in the low byte, and how it is sent (as Linux's MCU_*_CMD macros) */
enum : uint32_t {
	MCU_KIND_CMD = 1u << 16,		/* boot ROM and plain commands */
	MCU_KIND_CE = 1u << 17,			/* "connectivity" commands to the running firmware */
	MCU_KIND_EXT = 1u << 18,		/* extended: cid 0xed, the id in ext_cid */
	MCU_KIND_UNI = 1u << 19,		/* unified */
	MCU_KIND_QUERY = 1u << 20,
};
#define MCU_CMD(id)			(MCU_KIND_CMD | (id))
#define MCU_CE_CMD(id)			(MCU_KIND_CE | (id))
#define MCU_EXT_CMD(id)			(MCU_KIND_EXT | (id))
#define MCU_UNI_CMD(id)			(MCU_KIND_UNI | (id))
#define MCU_CMD_EXT_CID			0xed

enum {
	MCU_CMD_TARGET_ADDRESS_LEN_REQ = 0x01,
	MCU_CMD_FW_START_REQ = 0x02,
	MCU_CMD_NIC_POWER_CTRL = 0x04,
	MCU_CMD_PATCH_START_REQ = 0x05,
	MCU_CMD_PATCH_FINISH_REQ = 0x07,
	MCU_CMD_PATCH_SEM_CONTROL = 0x10,
	MCU_CE_CMD_START_HW_SCAN = 0x03,
	MCU_CE_CMD_SET_RX_FILTER = 0x0a,
	MCU_CE_CMD_SET_CHAN_DOMAIN = 0x0f,
	MCU_CE_CMD_CANCEL_HW_SCAN = 0x1b,
	MCU_CE_CMD_SET_EDCA_PARMS = 0x1d,
	MCU_CE_CMD_SET_CLC = 0x5c,
	MCU_CE_CMD_SET_RATE_TX_POWER = 0x5d,
	MCU_CE_CMD_GET_NIC_CAPAB = 0x8a,
	MCU_CE_CMD_REG_READ = 0xc0,
	MCU_CE_CMD_FWLOG_2_HOST = 0xc5,
	MCU_CE_CMD_CHIP_CONFIG = 0xca,
	MCU_CE_CMD_GET_TXPWR = 0xd0,
	MCU_EXT_CMD_EFUSE_ACCESS = 0x01,
	MCU_EXT_CMD_ID_RADIO_ON_OFF_CTRL = 0x05,
	MCU_EXT_CMD_EFUSE_BUFFER_MODE = 0x21,
	MCU_EXT_CMD_PROTECT_CTRL = 0x3e,
	MCU_EXT_CMD_MAC_INIT_CTRL = 0x46,
	MCU_EXT_CMD_SET_RX_PATH = 0x4e,
	MCU_EXT_CMD_WF_RF_PIN_CTRL = 0xbd,
	MCU_UNI_CMD_DEV_INFO_UPDATE = 0x01,
	MCU_UNI_CMD_BSS_INFO_UPDATE = 0x02,
	MCU_UNI_CMD_STA_REC_UPDATE = 0x03,
	MCU_UNI_CMD_ROC = 0x27,
};
enum {
	MCU_EVENT_LP_INFO = 0x07,
	MCU_EVENT_SCAN_DONE = 0x0d,
	MCU_EVENT_TX_DONE = 0x0f,
	MCU_EVENT_BSS_BEACON_LOSS = 0x13,
	MCU_EVENT_SCHED_SCAN_DONE = 0x23,
	MCU_EVENT_DBG_MSG = 0x27,
	MCU_EVENT_RSSI_NOTIFY = 0x96,
	MCU_EVENT_COREDUMP = 0xf0,
	MCU_EXT_EVENT_RATE_REPORT = 0x87,
	MCU_UNI_EVENT_ROC = 0x27,
};

/* ---- firmware images: the ROM patch (big endian) and the RAM code (little endian, described at its end) ---- */
enum { PATCH_SEM_RELEASE, PATCH_SEM_GET };
enum { PATCH_NOT_DL_SEM_FAIL, PATCH_IS_DL, PATCH_NOT_DL_SEM_SUCCESS, PATCH_REL_SEM_SUCCESS };
#define PATCH_SEC_TYPE_MASK		MT_GENMASK(15, 0)
#define PATCH_SEC_TYPE_INFO		0x2
#define PATCH_SEC_NOT_SUPPORT		0xffffffffu
#define PATCH_SEC_ENC_TYPE_MASK		MT_GENMASK(31, 24)
#define PATCH_SEC_ENC_TYPE_PLAIN	0x00
#define PATCH_SEC_ENC_TYPE_AES		0x01
#define PATCH_SEC_ENC_TYPE_SCRAMBLE	0x02
#define PATCH_SEC_ENC_AES_KEY_MASK	MT_GENMASK(7, 0)
#define FW_FEATURE_SET_ENCRYPT		MT_BIT(0)
#define FW_FEATURE_SET_KEY_IDX		MT_GENMASK(2, 1)
#define FW_FEATURE_ENCRY_MODE		MT_BIT(4)
#define FW_FEATURE_OVERRIDE_ADDR	MT_BIT(5)
#define FW_FEATURE_NON_DL		MT_BIT(6)
#define DL_MODE_ENCRYPT			MT_BIT(0)
#define DL_MODE_KEY_IDX			MT_GENMASK(2, 1)
#define DL_MODE_RESET_SEC_IV		MT_BIT(3)
#define DL_CONFIG_ENCRY_MODE_SEL	MT_BIT(6)
#define DL_MODE_NEED_RSP		MT_BIT(31)
#define FW_START_OVERRIDE		MT_BIT(0)
#define MT7921_PATCH_ADDRESS		0x900000	/* a patch section there is announced with PATCH_START_REQ */

struct mt76_connac2_patch_hdr {
	char build_date[16];
	char platform[4];
	uint32_t hw_sw_ver;
	uint32_t patch_ver;
	uint16_t checksum;
	uint16_t rsv;
	struct {
		uint32_t patch_ver;
		uint32_t subsys;
		uint32_t feature;
		uint32_t n_region;
		uint32_t crc;
		uint32_t rsv[11];
	} desc;
} MT_PACKED;
struct mt76_connac2_patch_sec {
	uint32_t type;
	uint32_t offs;
	uint32_t size;
	struct {
		uint32_t addr;
		uint32_t len;
		uint32_t sec_key_idx;
		uint32_t align_len;
		uint32_t rsv[9];
	} info;
} MT_PACKED;
struct mt76_connac2_fw_trailer {
	uint8_t chip_id;
	uint8_t eco_code;
	uint8_t n_region;
	uint8_t format_ver;
	uint8_t format_flag;
	uint8_t rsv[2];
	char fw_ver[10];
	char build_date[15];
	uint32_t crc;
} MT_PACKED;
struct mt76_connac2_fw_region {
	uint32_t decomp_crc;
	uint32_t decomp_len;
	uint32_t decomp_blk_sz;
	uint8_t rsv[4];
	uint32_t addr;
	uint32_t len;
	uint8_t feature_set;
	uint8_t type;
	uint8_t rsv1[14];
} MT_PACKED;

/* ---- commands ---------------------------------------------------------------------------------------------- */
struct mt76_tlv {
	uint16_t tag;
	uint16_t len;
} MT_PACKED;

enum { EE_MODE_EFUSE };
enum { EE_FORMAT_WHOLE = 1 };
enum { CH_SWITCH_NORMAL };
enum { CMD_CBW_20MHZ };
enum { MT_BAND_2G_HW = 1, MT_BAND_5G_HW = 2 };	/* scan and ROC requests */
enum { MT_CHAN_BAND_2G = 0, MT_CHAN_BAND_5G = 1 };	/* channel and BSS commands */

struct mt7921_chan_info_req {
	uint8_t control_ch;
	uint8_t center_ch;
	uint8_t bw;
	uint8_t tx_streams_num;
	uint8_t rx_streams;
	uint8_t switch_reason;
	uint8_t band_idx;
	uint8_t center_ch2;
	uint16_t cac_case;
	uint8_t channel_band;
	uint8_t rsv0;
	uint32_t outband_freq;
	uint8_t txpower_drop;
	uint8_t ap_bw;
	uint8_t ap_center_ch;
	uint8_t rsv1[57];
} MT_PACKED;

struct mt76_connac_mcu_channel_domain {
	uint8_t alpha2[4];
	uint8_t bw_2g;			/* 0: 20/40 MHz */
	uint8_t bw_5g;			/* 3: 20/40/80/160 MHz */
	uint8_t bw_6g;
	uint8_t pad;
	uint8_t n_2ch;
	uint8_t n_5ch;
	uint8_t n_6ch;
	uint8_t pad2;
} MT_PACKED;
struct mt76_connac_mcu_chan {
	uint16_t hw_value;
	uint16_t pad;
	uint32_t flags;
} MT_PACKED;

#define MT76_CONNAC_SCAN_IE_LEN		600
struct mt76_connac_mcu_scan_ssid {
	uint32_t ssid_len;
	uint8_t ssid[32];
} MT_PACKED;
struct mt76_connac_mcu_scan_channel {
	uint8_t band;			/* MT_BAND_*_HW */
	uint8_t channel_num;
} MT_PACKED;
struct mt76_connac_hw_scan_req {
	uint8_t seq_num;
	uint8_t bss_idx;
	uint8_t scan_type;		/* 0 passive, 1 active */
	uint8_t ssid_type;		/* bit 0 wildcard, bit 2 the SSIDs below */
	uint8_t ssids_num;
	uint8_t probe_req_num;
	uint8_t scan_func;
	uint8_t version;		/* 1: the fields after the elements are valid */
	struct mt76_connac_mcu_scan_ssid ssids[4];
	uint16_t probe_delay_time;
	uint16_t channel_dwell_time;
	uint16_t timeout_value;
	uint8_t channel_type;		/* 0 all, 4 the list */
	uint8_t channels_num;
	struct mt76_connac_mcu_scan_channel channels[32];
	uint16_t ies_len;
	uint8_t ies[MT76_CONNAC_SCAN_IE_LEN];
	uint8_t ext_channels_num;
	uint8_t ext_ssids_num;
	uint16_t channel_min_dwell_time;
	struct mt76_connac_mcu_scan_channel ext_channels[32];
	struct mt76_connac_mcu_scan_ssid ext_ssids[6];
	uint8_t bssid[6];
	uint8_t random_mac[6];
	uint8_t pad[63];
	uint8_t ssid_type_ext;		/* bit 0: only the listed SSIDs */
} MT_PACKED;
#define SCAN_FUNC_SPLIT_SCAN		MT_BIT(5)

/* unified DEV_INFO_UPDATE / BSS_INFO_UPDATE */
#define DEV_INFO_ACTIVE			0
#define UNI_BSS_INFO_BASIC		0
#define UNI_BSS_INFO_RLM		2
#define UNI_BSS_INFO_QBSS		15
#define UNI_BSS_INFO_PS			21
struct mt76_dev_info_req {
	uint8_t omac_idx, band_idx;
	uint16_t pad;
	uint16_t tag, len;
	uint8_t active;
	uint8_t link_idx;
	uint8_t omac_addr[6];
} MT_PACKED;
struct mt76_connac_bss_basic_tlv {
	uint16_t tag, len;
	uint8_t active;
	uint8_t omac_idx;
	uint8_t hw_bss_idx;
	uint8_t band_idx;
	uint32_t conn_type;
	uint8_t conn_state;
	uint8_t wmm_idx;
	uint8_t bssid[6];
	uint16_t bmc_tx_wlan_idx;
	uint16_t bcn_interval;
	uint8_t dtim_period;
	uint8_t phymode;
	uint16_t sta_idx;
	uint16_t nonht_basic_phy;
	uint8_t phymode_ext;
	uint8_t link_idx;
} MT_PACKED;
struct mt76_bss_hdr {
	uint8_t bss_idx;
	uint8_t pad[3];
} MT_PACKED;
struct mt76_bss_basic_req {
	struct mt76_bss_hdr hdr;
	struct mt76_connac_bss_basic_tlv basic;
	struct { uint16_t tag, len; uint8_t qos; uint8_t pad[3]; } MT_PACKED qos;
} MT_PACKED;
struct mt76_bss_rlm_req {
	struct mt76_bss_hdr hdr;
	struct {
		uint16_t tag, len;
		uint8_t control_channel;
		uint8_t center_chan;
		uint8_t center_chan2;
		uint8_t bw;
		uint8_t tx_streams;
		uint8_t rx_streams;
		uint8_t short_st;
		uint8_t ht_op_info;
		uint8_t sco;
		uint8_t band;
		uint8_t pad[2];
	} MT_PACKED rlm;
} MT_PACKED;
struct mt76_bss_ps_req {
	struct mt76_bss_hdr hdr;
	struct { uint16_t tag, len; uint8_t ps_state; uint8_t pad[3]; } MT_PACKED ps;
} MT_PACKED;
#define STA_TYPE_STA			MT_BIT(0)
#define STA_TYPE_AP			MT_BIT(1)
#define STA_TYPE_BC			MT_BIT(5)
#define NETWORK_INFRA			MT_BIT(16)
#define CONNECTION_INFRA_STA		(STA_TYPE_STA | NETWORK_INFRA)
#define CONNECTION_INFRA_AP		(STA_TYPE_AP | NETWORK_INFRA)
#define CONNECTION_INFRA_BC		(STA_TYPE_BC | NETWORK_INFRA)
#define PHY_MODE_A			MT_BIT(0)
#define PHY_MODE_B			MT_BIT(1)
#define PHY_MODE_G			MT_BIT(2)
#define PHY_TYPE_BIT_HR_DSSS		MT_BIT(0)
#define PHY_TYPE_BIT_ERP		MT_BIT(1)
#define PHY_TYPE_BIT_OFDM		MT_BIT(3)

/* unified STA_REC_UPDATE */
#define STA_REC_BASIC			0x00
#define STA_REC_RA			0x01
#define STA_REC_STATE			0x07
#define STA_REC_WTBL			0x0d
#define STA_REC_KEY_V2			0x11
#define STA_REC_PHY			0x15
#define CONN_STATE_DISCONNECT		0
#define CONN_STATE_PORT_SECURE		2
#define EXTRA_INFO_VER			MT_BIT(0)
#define EXTRA_INFO_NEW			MT_BIT(1)
enum { MT76_STA_INFO_STATE_NONE, MT76_STA_INFO_STATE_AUTH, MT76_STA_INFO_STATE_ASSOC };
struct mt76_sta_req_hdr {
	uint8_t bss_idx;
	uint8_t wlan_idx_lo;
	uint16_t tlv_num;
	uint8_t is_tlv_append;
	uint8_t muar_idx;
	uint8_t wlan_idx_hi;
	uint8_t rsv;
} MT_PACKED;
struct mt76_sta_rec_basic {
	uint16_t tag, len;
	uint32_t conn_type;
	uint8_t conn_state;
	uint8_t qos;
	uint16_t aid;
	uint8_t peer_addr[6];
	uint16_t extra_info;
} MT_PACKED;
#define RA_LEGACY_OFDM			MT_GENMASK(13, 6)
#define RA_LEGACY_CCK			MT_GENMASK(3, 0)
struct mt76_sta_rec_ra_info {
	uint16_t tag, len;
	uint16_t legacy;
	uint8_t rx_mcs_bitmask[10];
} MT_PACKED;
struct mt76_sta_rec_phy {
	uint16_t tag, len;
	uint16_t basic_rate;
	uint8_t phy_type;
	uint8_t ampdu;
	uint8_t rts_policy;
	uint8_t rcpi;
	uint8_t max_ampdu_len;
	uint8_t rsv;
} MT_PACKED;
struct mt76_sta_rec_state {
	uint16_t tag, len;
	uint32_t flags;
	uint8_t state;
	uint8_t vht_opmode;
	uint8_t action;
	uint8_t rsv;
} MT_PACKED;
struct mt76_sec_key {
	uint8_t cipher_id;
	uint8_t cipher_len;
	uint8_t key_id;
	uint8_t key_len;
	uint8_t key[32];
} MT_PACKED;
struct mt76_sta_rec_sec {
	uint16_t tag, len;
	uint8_t add;			/* 0 set, 1 remove */
	uint8_t n_cipher;
	uint8_t rsv[2];
	struct mt76_sec_key key[2];
} MT_PACKED;
#define MCU_CIPHER_AES_CCMP		5
#define MCU_CIPHER_BIP_CMAC_128		10
/* the WTBL part of a station record: a nested request with its own TLVs */
#define WTBL_RESET_AND_SET		1
#define WTBL_GENERIC			0
#define WTBL_RX				1
#define WTBL_HDR_TRANS			6
#define WTBL_SMPS			13
struct mt76_wtbl_req_hdr {
	uint8_t wlan_idx_lo;
	uint8_t operation;
	uint16_t tlv_num;
	uint8_t wlan_idx_hi;
	uint8_t rsv[3];
} MT_PACKED;
struct mt76_wtbl_generic {
	uint16_t tag, len;
	uint8_t peer_addr[6];
	uint8_t muar_idx;
	uint8_t skip_tx;
	uint8_t cf_ack;
	uint8_t qos;
	uint8_t mesh;
	uint8_t adm;
	uint16_t partial_aid;
	uint8_t baf_en;
	uint8_t aad_om;
} MT_PACKED;
struct mt76_wtbl_rx {
	uint16_t tag, len;
	uint8_t rcid;
	uint8_t rca1;
	uint8_t rca2;
	uint8_t rv;
	uint8_t rsv[4];
} MT_PACKED;
struct mt76_wtbl_hdr_trans {
	uint16_t tag, len;
	uint8_t to_ds;
	uint8_t from_ds;
	uint8_t no_rx_trans;
	uint8_t rsv;
} MT_PACKED;

/* unified ROC: stay on the AP's channel while joining */
#define UNI_ROC_ACQUIRE			0
#define UNI_ROC_ABORT			1
#define UNI_EVENT_ROC_GRANT		0
#define MT7921_ROC_REQ_JOIN		0
struct mt7921_roc_acquire {
	uint8_t rsv[4];
	uint16_t tag, len;
	uint8_t bss_idx;
	uint8_t tokenid;
	uint8_t control_channel;
	uint8_t sco;
	uint8_t band;
	uint8_t bw;
	uint8_t center_chan;
	uint8_t center_chan2;
	uint8_t bw_from_ap;
	uint8_t center_chan_from_ap;
	uint8_t center_chan2_from_ap;
	uint8_t reqtype;
	uint32_t maxinterval;
	uint8_t dbdcband;
	uint8_t rsv2[3];
} MT_PACKED;
struct mt7921_roc_abort {
	uint8_t rsv[4];
	uint16_t tag, len;
	uint8_t bss_idx;
	uint8_t tokenid;
	uint8_t dbdcband;
	uint8_t rsv2[5];
} MT_PACKED;
struct mt7921_roc_grant_tlv {
	uint16_t tag, len;
	uint8_t bss_idx;
	uint8_t tokenid;
	uint8_t status;
	uint8_t primarychannel;
	uint8_t rfsco;
	uint8_t rfband;
	uint8_t channelwidth;
	uint8_t centerfreqseg1;
	uint8_t centerfreqseg2;
	uint8_t reqtype;
	uint8_t dbdcband;
	uint8_t rsv;
	uint32_t max_interval;
} MT_PACKED;

/* the edca part of SET_EDCA_PARMS (mt7921_mcu_set_tx); indexed by the firmware's AC: BK BE VI VO */
struct mt7921_edca {
	uint16_t cw_min;
	uint16_t cw_max;
	uint16_t txop;
	uint16_t aifs;
	uint8_t guardtime;
	uint8_t acm;
} MT_PACKED;
struct mt7921_mcu_tx {
	struct mt7921_edca edca[4];
	uint8_t bss_idx;
	uint8_t qos;
	uint8_t wmm_idx;
	uint8_t pad;
} MT_PACKED;

struct mt7921_rxfilter_req {
	uint8_t rsv[4];
	uint8_t mode;			/* 1: the fif flags, 2: the bit map */
	uint8_t rsv2[3];
	uint32_t fif;
	uint32_t bit_map;
	uint8_t bit_op;
	uint8_t pad[51];
} MT_PACKED;
#define MT7921_FILTER_ENABLE		MT_BIT(31)

/* GET_NIC_CAPAB elements */
#define MT_NIC_CAP_MAC_ADDR		7
#define MT_NIC_CAP_PHY			8
#define MT_NIC_CAP_6G			0x18
#define MT_NIC_CAP_CHIP_CAP		0x20
#define MT792x_CHIP_CAP_CLC_EVT_EN	MT_BIT(0)	/* SET_CLC is answered */
#define MT792x_CHIP_CAP_WF_RF_PIN_CTRL_EVT_EN	MT_BIT(3)	/* a pin for the machine's radio switch */
#define WF_RF_PIN_INIT			0x0
#define WF_RF_PIN_POLL			0x1
struct mt7921_phy_cap {
	uint8_t ht, vht, _5g, max_bw, nss, dbdc, tx_ldpc, rx_ldpc, tx_stbc, rx_stbc, hw_path, he;
} MT_PACKED;

struct mt76_wtbl_smps {
	uint16_t tag, len;
	uint8_t smps;
	uint8_t rsv[3];
} MT_PACKED;

/* the efuse: 16 bytes at a time */
struct mt7921_mcu_eeprom_info {
	uint32_t addr;
	uint32_t valid;
	uint8_t data[16];
} MT_PACKED;
#define MT_EE_HW_TYPE			0x55b
#define MT_EE_HW_TYPE_ENCAP		MT_BIT(0)

#define EXT_CMD_RADIO_LED_CTRL_ENABLE	1
#define EXT_CMD_RADIO_ON_LED		2
#define EXT_CMD_RADIO_OFF_LED		3

struct mt76_connac_config {
	uint16_t id;
	uint8_t type;
	uint8_t resp_type;
	uint16_t data_size;
	uint16_t resv;
	uint8_t data[320];
} MT_PACKED;

/* country records from the firmware file (struct mt7921_clc, mt7921_clc_rule), as SET_CLC sends them */
#define MT7921_CLC_POWER		0
#define MT7921_CLC_INDEXES		3	/* power, channels, BE control (mt792x.h); newer records are skipped */
#define FW_TYPE_CLC			2
struct mt7921_clc_req {
	uint8_t ver;
	uint8_t pad0;
	uint16_t len;
	uint8_t idx;
	uint8_t env;
	uint8_t acpi_conf;
	uint8_t cap;			/* bit 0: answer with an event */
	uint8_t alpha2[2];
	uint8_t type[2];
	uint8_t env_6g;
	uint8_t mtcl_conf;
	uint8_t rsvd[62];
} MT_PACKED;

/* SET_RATE_TX_POWER: up to 8 channels, 161 rates each (4 CCK, 8 OFDM, 17 HT, 48 VHT, 84 HE), in half dBm */
#define MT_SKU_POWER_LIMIT		161
struct mt76_connac_sku_tlv {
	uint8_t channel;
	int8_t pwr_limit[MT_SKU_POWER_LIMIT];
} MT_PACKED;
struct mt76_connac_tx_power_limit_tlv {
	uint8_t ver;
	uint8_t pad0;
	uint16_t len;
	uint8_t n_chan;
	uint8_t band;			/* 1: 2.4, 2: 5, 3: 6 GHz */
	uint8_t last_msg;
	uint8_t pad1;
	uint8_t alpha2[4];
	uint8_t pad2[32];
} MT_PACKED;

/* GET_TXPWR: what the firmware holds for the channel it is on: the limits it was given, the efuse's, the MAC's */
struct mt7921_txpwr_req {
	uint8_t ver;
	uint8_t action;
	uint16_t len;
	uint8_t dbdc_idx;
	uint8_t rsv[3];
} MT_PACKED;
enum { TXPWR_USER, TXPWR_EEPROM, TXPWR_MAC, TXPWR_MAX_NUM };
struct mt7921_txpwr_event {
	uint8_t ver;
	uint8_t action;
	uint16_t len;
	uint8_t ch;
	uint8_t rsv[3];
	struct {
		uint8_t ch;
		uint8_t cck[4];
		uint8_t ofdm[8];
		uint8_t rest[8 + 9 + 11 * 12];
	} MT_PACKED data[TXPWR_MAX_NUM];
} MT_PACKED;

#endif /* ANX_MT76_MCU_H */
