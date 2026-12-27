/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2005-2014, 2018-2025 Intel Corporation
 * Copyright (C) 2013-2015 Intel Mobile Communications GmbH
 * Copyright (C) 2016-2017 Intel Deutschland GmbH
 *
 * Anathema: register offsets, command ids and firmware structure layouts for the 22000-family (AX200, "cc-a0";
 * AX201/AX101/AX203, "Qu/QuZ-hr-b0") PCIe transport and the -77 firmware API, collected from Linux 7.3.8
 * drivers/net/wireless/intel/iwlwifi: iwl-csr.h, iwl-fh.h, iwl-prph.h, pcie/iwl-context-info.h, the pcie
 * internal.h (the TFD layout) and fw/api/{alive,binding,cmdhdr,coex,commands,config,datapath,filter,mac,nvm-reg,
 * phy-ctxt,power,rs,rx,scan,sta,system,time-event,tx,txq}.h, as the section comments below say. Those files
 * carry "SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause" in Linux. Anathema elects BSD-3-Clause, which is what
 * the SPDX line of this file names; this file is not offered under the GPL:
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted provided that
 * the following conditions are met:
 *  * Redistributions of source code must retain the above copyright notice, this list of conditions and the
 *    following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
 *    following disclaimer in the documentation and/or other materials provided with the distribution.
 *  * Neither the name Intel Corporation nor the names of its contributors may be used to endorse or promote
 *    products derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 * PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * Only the definitions the Anathema backend uses are here, with Linux's names; layouts are unchanged.
 */
#ifndef ANX_IWL_API_H
#define ANX_IWL_API_H
#include <stdint.h>

#define IWL_PACKED __attribute__((packed))
#define IWL_BIT(n) (1u << (n))

/* ---- iwl-csr.h */
#define CSR_HW_IF_CONFIG_REG            0x000
#define CSR_INT                         0x008
#define CSR_INT_MASK                    0x00c
#define CSR_FH_INT_STATUS               0x010
#define CSR_RESET                       0x020
#define CSR_GP_CNTRL                    0x024
#define CSR_HW_REV                      0x028
#define CSR_UCODE_DRV_GP1_CLR           0x05c
#define CSR_HW_RF_ID                    0x09c
#define CSR_LTR_LONG_VAL_AD             0x0d4
/* bring-up and stop (pcie/gen1_2/trans.c, trans-gen2.c) */
#define CSR_GIO_REG                     0x03c
#define CSR_GIO_REG_VAL_L0S_DISABLED            0x00000002
#define CSR_GIO_CHICKEN_BITS            0x100
#define CSR_GIO_CHICKEN_BITS_REG_BIT_L1A_NO_L0S_RX 0x00800000
#define CSR_DBG_HPET_MEM_REG            0x240
#define CSR_DBG_HPET_MEM_REG_VAL                0xffff0000
#define CSR_HW_IF_CONFIG_REG_HAP_WAKE           0x00080000
#define CSR_RESET_REG_FLAG_MASTER_DISABLED      0x00000100
#define CSR_RESET_REG_FLAG_STOP_MASTER          0x00000200
#define HPM_DEBUG                       0xa03440
#define PERSISTENCE_BIT                         0x00001000
#define PREG_PRPH_WPROT_22000           0xa04d00
#define PREG_WFPM_ACCESS                        0x00001000
#define HPM_HIPM_GEN_CFG                0xa03458
#define HPM_HIPM_GEN_CFG_CR_PG_EN               0x00000001
#define HPM_HIPM_GEN_CFG_CR_SLP_EN              0x00000002
#define HPM_HIPM_GEN_CFG_CR_FORCE_ACTIVE        0x00000400
#define RFH_GEN_STATUS                  0xa09808
#define RXF_DMA_IDLE                            0x80000000
#define RFH_RXF_DMA_CFG                 0xa09820
#define CSR_LTR_LONG_VAL_AD_NO_SNOOP_REQ        0x80000000
#define CSR_LTR_LONG_VAL_AD_SNOOP_REQ           0x00008000
#define CSR_LTR_LONG_VAL_AD_SCALE_USEC          2
#define CSR_MAC_SHADOW_REG_CTRL         0x0a8
#define CSR_MAC_ADDR0_OTP               0x380
#define CSR_MAC_ADDR1_OTP               0x384
#define CSR_MAC_ADDR0_STRAP             0x388
#define CSR_MAC_ADDR1_STRAP             0x38c
#define CSR_HW_IF_CONFIG_REG_BIT_NIC_READY      0x00400000
#define CSR_HW_IF_CONFIG_REG_PREPARE            0x08000000
#define CSR_RESET_REG_FLAG_SW_RESET             0x00000080
#define CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY   0x00000001
#define CSR_GP_CNTRL_REG_FLAG_INIT_DONE         0x00000004
#define CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ    0x00000008
#define CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW     0x08000000
#define CSR_UCODE_SW_BIT_RFKILL                 0x00000002
#define CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED       0x00000004
#define CSR_CTXT_INFO_BA                0x040

/* MSI-X (iwl-csr.h) */
#define CSR_MSIX_FH_INT_CAUSES_AD       0x2800
#define CSR_MSIX_FH_INT_MASK_AD         0x2804
#define CSR_MSIX_HW_INT_CAUSES_AD       0x2808
#define CSR_MSIX_HW_INT_MASK_AD         0x280c
#define CSR_MSIX_AUTOMASK_ST_AD         0x2810
#define CSR_MSIX_RX_IVAR(q)             (0x2880 + (q))
#define CSR_MSIX_IVAR(c)                (0x2890 + (c))
#define MSIX_NON_AUTO_CLEAR_CAUSE       IWL_BIT(7)
#define MSIX_FH_INT_CAUSES_Q0           IWL_BIT(0)
#define MSIX_FH_INT_CAUSES_FH_ERR       IWL_BIT(21)
#define MSIX_HW_INT_CAUSES_REG_CT_KILL  IWL_BIT(6)
#define MSIX_HW_INT_CAUSES_REG_ALIVE    IWL_BIT(0)
#define MSIX_HW_INT_CAUSES_REG_RF_KILL  IWL_BIT(7)
#define MSIX_HW_INT_CAUSES_REG_SW_ERR   IWL_BIT(25)
#define MSIX_HW_INT_CAUSES_REG_HW_ERR   IWL_BIT(29)

/* HBUS (iwl-fh.h / iwl-csr.h) */
#define HBUS_TARG_MEM_RADDR             0x40c
#define HBUS_TARG_MEM_RDAT              0x41c
#define HBUS_TARG_PRPH_WADDR            0x444
#define HBUS_TARG_PRPH_RADDR            0x448
#define HBUS_TARG_PRPH_WDAT             0x44c
#define HBUS_TARG_PRPH_RDAT             0x450
#define HBUS_TARG_WRPTR                 0x460
/* iwl-prph.h */
#define UREG_CHICK                      0xa05c00
#define UREG_CHICK_MSIX_ENABLE          IWL_BIT(25)
#define UREG_CPU_INIT_RUN               0xa05c44
#define HPM_UMAC_LTR                    0xa03480        /* integrated (CNVi) parts: the boot-time LTR */
#define HPM_MAC_LTR_CSR                 0xa0348c
#define HPM_MAC_LRT_ENABLE_ALL          0xf
/* iwl-fh.h: RX free-buffer write index (22000) */
#define RFH_Q0_FRBDCB_WIDX_TRG          0x1c80
#define FH_RSCSR_FRAME_SIZE_MSK         0x00003fff
#define FH_RSCSR_FRAME_INVALID          0x55550000
#define FH_RSCSR_FRAME_ALIGN            0x40

/* ---- pcie/iwl-context-info.h */
#define IWL_MAX_DRAM_ENTRY              64
#define IWL_CTXT_INFO_TFD_FORMAT_LONG   0x0100
#define IWL_CTXT_INFO_RB_CB_SIZE_POS    4
#define IWL_CTXT_INFO_RB_SIZE_POS       9
#define IWL_CTXT_INFO_RB_SIZE_4K        0x4

struct iwl_context_info {
	uint16_t mac_id;                /* struct iwl_context_info_version */
	uint16_t version;
	uint16_t size;
	uint16_t reserved;
	uint32_t control_flags;         /* struct iwl_context_info_control */
	uint32_t control_reserved;
	uint64_t reserved0;
	uint64_t free_rbd_addr;         /* struct iwl_context_info_rbd_cfg */
	uint64_t used_rbd_addr;
	uint64_t status_wr_ptr;
	uint64_t cmd_queue_addr;        /* struct iwl_context_info_hcmd_cfg */
	uint8_t cmd_queue_size;
	uint8_t hcmd_reserved[7];
	uint32_t reserved1[4];
	uint8_t dump_cfg[16];
	uint8_t edbg_cfg[16];
	uint8_t pnvm_cfg[16];
	uint32_t reserved2[16];
	uint64_t umac_img[IWL_MAX_DRAM_ENTRY]; /* struct iwl_context_info_dram_nonfseq */
	uint64_t lmac_img[IWL_MAX_DRAM_ENTRY];
	uint64_t virtual_img[IWL_MAX_DRAM_ENTRY];
	uint32_t reserved3[16];
} IWL_PACKED;

/* ---- TFDs (pcie internal.h: struct iwl_tfh_tb / iwl_tfh_tfd) */
#define IWL_TFH_NUM_TBS                 25
struct iwl_tfh_tb {
	uint16_t tb_len;
	uint64_t addr;
} IWL_PACKED;
struct iwl_tfh_tfd {
	uint16_t num_tbs;
	struct iwl_tfh_tb tbs[IWL_TFH_NUM_TBS];
	uint32_t __pad;
} IWL_PACKED;

/* pcie tx-gen2.c: iwl_pcie_gen2_update_byte_tbl, before the AX210. A data queue's byte-count table has one le16 per
 * TFD. Bits 0-11: the length of the 802.11 frame, the TX command's len (header and payload; not the command, its
 * header or the padding), in dwords rounded up. Bits 12-15: the 64-byte chunks of the TFD itself (not of the frame)
 * that are in use, minus one: 0 for up to 6 TBs. */
static inline uint16_t iwl_gen2_bc_entry(uint32_t frameLen, uint32_t numTbs)
{
	uint32_t tfd = (uint32_t)sizeof(uint16_t) + numTbs * (uint32_t)sizeof(struct iwl_tfh_tb);
	return (uint16_t)(((frameLen + 3) / 4) | (((tfd + 63) / 64 - 1) << 12));
}

/* struct iwl_rb_status */
struct iwl_rb_status {
	uint16_t closed_rb_num;
	uint16_t closed_fr_num;
	uint16_t finished_rb_num;
	uint16_t finished_fr_nam;
	uint32_t __spare;
} IWL_PACKED;

/* ---- fw/api/cmdhdr.h */
#define SEQ_RX_FRAME                    0x8000
#define QUEUE_TO_SEQ(q)                 (((q) & 0x1f) << 8)
#define INDEX_TO_SEQ(i)                 ((i) & 0xff)
#define SEQ_TO_QUEUE(s)                 (((s) >> 8) & 0x1f)
#define SEQ_TO_INDEX(s)                 ((s) & 0xff)
struct iwl_cmd_header {
	uint8_t cmd;
	uint8_t group_id;
	uint16_t sequence;
} IWL_PACKED;
struct iwl_cmd_header_wide {
	uint8_t cmd;
	uint8_t group_id;
	uint16_t sequence;
	uint16_t length;
	uint8_t reserved;
	uint8_t version;
} IWL_PACKED;

/* ---- fw/api/commands.h: groups and ids */
#define LEGACY_GROUP                    0x0
#define LONG_GROUP                      0x1
#define SYSTEM_GROUP                    0x2
#define MAC_CONF_GROUP                  0x3
#define PHY_OPS_GROUP                   0x4
#define DATA_PATH_GROUP                 0x5
#define REGULATORY_AND_NVM_GROUP        0xc
#define WIDE_ID(grp, opcode)            ((uint16_t)(((grp) << 8) | (opcode)))

#define UCODE_ALIVE_NTFY                0x1
#define REPLY_ERROR                     0x2
#define INIT_COMPLETE_NOTIF             0x4
#define PHY_CONTEXT_CMD                 0x8
#define SCAN_CFG_CMD                    0xc
#define SCAN_REQ_UMAC                   0xd
#define SCAN_ABORT_UMAC                 0xe
#define SCAN_COMPLETE_UMAC              0xf
#define ADD_STA                         0x18
#define IWL_ADD_STA_SUCCESS             1       /* its answer, in the low byte; most others say 0 */
#define REMOVE_STA                      0x19
#define TX_CMD                          0x1c
#define TXPATH_FLUSH                    0x1e
#define MAC_CONTEXT_CMD                 0x28
#define BINDING_CONTEXT_CMD             0x2b
#define PHY_CONFIGURATION_CMD           0x6a
#define TX_ANT_CONFIGURATION_CMD        0x98
#define STATISTICS_NOTIFICATION         0x9d
#define MISSED_BEACONS_NOTIFICATION     0xa2    /* iwl_missed_beacons_notif v3/v4: id, since last rx, consecutive, expected, received */
#define REPLY_RX_MPDU_CMD               0xc1
#define INIT_EXTENDED_CFG_CMD           0x03    /* SYSTEM_GROUP */
#define SOC_CONFIGURATION_CMD           0x01    /* SYSTEM_GROUP */
#define BT_CONFIG                       0x9b
#define DEVICE_POWER_CMD                0x77
#define REPLY_BEACON_FILTERING_CMD      0xd2
#define MCAST_FILTER_CMD                0xd0
#define MCC_UPDATE_CMD                  0xc8
#define MCC_CHUB_UPDATE_CMD             0xc9    /* notification: the firmware found out the country */
#define TEMP_REPORTING_THRESHOLDS_CMD   0x04    /* PHY_OPS_GROUP */
#define CT_KILL_NOTIFICATION            0xfe    /* PHY_OPS_GROUP */
#define CHANNEL_SWITCH_START_NOTIF      0xff    /* MAC_CONF_GROUP */
#define IWL_UCODE_TLV_CAPA_CT_KILL_BY_FW 74
#define IWL_UCODE_TLV_CAPA_MULTI_QUEUE_RX_SUPPORT 68
#define IWL_UCODE_TLV_CAPA_STA_EXP_MFP_SUPPORT 114
/* fw/api/nvm-reg.h (GPL-2.0 OR BSD-3-Clause) */
#define MCC_SOURCE_OLD_FW               0
#define MCC_SOURCE_GET_CURRENT          0x10
#define MCC_SOURCE_WIFI                 5       /* from the beacons around */
#define MCC_SOURCE_MCC_API              9       /* the user or the system said so */
#define IWL_UCODE_TLV_API_WIFI_MCC_UPDATE 9
struct iwl_mcc_update_cmd { uint16_t mcc; uint8_t source_id, reserved; uint32_t key; uint8_t reserved2[20]; }
    __attribute__((packed));                                                                          /* VER_2 */
struct iwl_mcc_update_resp_v4 {                                                                       /* VER_4 */
	uint32_t status;
	uint16_t mcc, cap, time, geo_info;
	uint8_t source_id, reserved[3];
	uint32_t n_channels;
	/* uint32_t channels[n_channels] */
} __attribute__((packed));
static_assert(sizeof(iwl_mcc_update_cmd) == 28, "mcc update cmd");
static_assert(sizeof(iwl_mcc_update_resp_v4) == 20, "mcc update resp v4");
/* fw/api/nvm-reg.h (GPL-2.0 OR BSD-3-Clause): the capabilities grew to 32 bits */
struct iwl_mcc_update_resp_v8 {                                                                       /* VER_8 */
	uint32_t status;
	uint16_t mcc, padding;
	uint32_t cap;
	uint16_t time, geo_info;
	uint8_t source_id, reserved[3];
	uint32_t n_channels;
	/* uint32_t channels[n_channels] */
} __attribute__((packed));
static_assert(sizeof(iwl_mcc_update_resp_v8) == 24, "mcc update resp v8");

struct iwl_mcc_answer { uint32_t status, n_channels, channels; uint16_t mcc; uint8_t source_id; };    /* channels: offset */
/* the answer's header by the version the firmware declares; false: too short, a layout we do not know, or more channels
 * than arrived (n is what arrived, never more than the buffer) */
static inline bool iwl_mcc_parse(uint8_t ver, const void *rsp, uint32_t n, struct iwl_mcc_answer *a)
{
	if (ver > 8)
		return false;
	if (ver == 8) {
		const struct iwl_mcc_update_resp_v8 *r = (const struct iwl_mcc_update_resp_v8 *)rsp;
		if (n < sizeof *r)
			return false;
		a->status = r->status; a->mcc = r->mcc; a->source_id = r->source_id;
		a->n_channels = r->n_channels; a->channels = (uint32_t)sizeof *r;
	} else {
		const struct iwl_mcc_update_resp_v4 *r = (const struct iwl_mcc_update_resp_v4 *)rsp;
		if (n < sizeof *r)
			return false;
		a->status = r->status; a->mcc = r->mcc; a->source_id = r->source_id;
		a->n_channels = r->n_channels; a->channels = (uint32_t)sizeof *r;
	}
	return a->n_channels <= (n - a->channels) / 4;
}

/* PHY_CONTEXT version 5 is version 4 with the second word of rxchain_info given to 320 MHz, which we leave 0 */
static inline uint8_t iwl_phy_context_version(uint8_t declared) { return declared == 5 ? 5 : 4; }

/* fw/api/coex.h, system.h, power.h, scan.h (GPL-2.0 OR BSD-3-Clause) */
#define BT_COEX_WIFI                    0x3
#define SOC_CONFIG_CMD_FLAGS_DISCRETE   (1u << 0)
#define SOC_CONFIG_CMD_FLAGS_LOW_LATENCY (1u << 1)
#define SOC_FLAGS_LTR_APPLY_DELAY_MASK  0xc
struct iwl_bt_coex_cmd { uint32_t mode; uint32_t enabled_modules; } __attribute__((packed));          /* VER_6 */
struct iwl_soc_configuration_cmd { uint32_t flags; uint32_t latency; } __attribute__((packed));       /* VER_1/2 */
struct iwl_device_power_cmd { uint16_t flags; uint16_t reserved; } __attribute__((packed));           /* VER_7 */
struct iwl_scan_config_v5 {                                                                            /* VER_5 */
	uint8_t enable_cam_mode, enable_promiscouos_mode, bcast_sta_id, reserved;
	uint32_t tx_chains, rx_chains;
} __attribute__((packed));
/* fw/api/filter.h, MCAST_FILTERING_CMD_API_S_VER_1 (no address list: pass_all) */
struct iwl_mcast_filter_cmd {
	uint8_t filter_own, port_id, count, pass_all;
	uint8_t bssid[6];
	uint8_t reserved[2];
} __attribute__((packed));
struct iwl_beacon_filter_cmd {                                                                         /* VER_4 */
	uint32_t bf_energy_delta, bf_roaming_energy_delta, bf_roaming_state, bf_temp_threshold, bf_temp_fast_filter,
	    bf_temp_slow_filter, bf_enable_beacon_filter, bf_debug_flag, bf_escape_timer, ba_escape_timer,
	    ba_enable_beacon_abort;
	uint32_t bf_threshold_absolute_low[2], bf_threshold_absolute_high[2];
} __attribute__((packed));
static_assert(sizeof(iwl_scan_config_v5) == 12, "scan config");
static_assert(sizeof(iwl_beacon_filter_cmd) == 60, "beacon filter v4");
#define SESSION_PROTECTION_CMD          0x05    /* MAC_CONF_GROUP */
#define SESSION_PROTECTION_NOTIF        0xfb    /* MAC_CONF_GROUP */
#define SCD_QUEUE_CONFIG_CMD            0x17    /* DATA_PATH_GROUP */
#define SEC_KEY_CMD                     0x18    /* DATA_PATH_GROUP */
#define RLC_CONFIG_CMD                  0x08    /* DATA_PATH_GROUP */
#define TLC_MNG_CONFIG_CMD              0x0f    /* DATA_PATH_GROUP; cc-a0-77 has v4 */
#define NVM_ACCESS_COMPLETE             0x00    /* REGULATORY_AND_NVM_GROUP */
#define NVM_GET_INFO                    0x02    /* REGULATORY_AND_NVM_GROUP */

/* ---- fw/api/alive.h */
#define IWL_ALIVE_STATUS_OK             0xcafe
#define IWL_INIT_NVM                    1       /* bit in iwl_init_extended_cfg_cmd.init_flags */
struct iwl_init_extended_cfg_cmd {
	uint32_t init_flags;
} IWL_PACKED;

/* ---- fw/api/config.h */
struct iwl_tx_ant_cfg_cmd {
	uint32_t valid;
} IWL_PACKED;
struct iwl_phy_cfg_cmd_v3 {
	uint32_t phy_cfg;
	uint32_t flow_trigger;          /* struct iwl_calib_ctrl */
	uint32_t event_trigger;
	uint32_t filter_cfg_chains[4];  /* struct iwl_phy_specific_cfg */
} IWL_PACKED;

/* ---- fw/api/nvm-reg.h */
struct iwl_nvm_get_info {
	uint32_t reserved;
} IWL_PACKED;
struct iwl_nvm_get_info_rsp_v4 {
	uint32_t flags;                 /* struct iwl_nvm_get_info_general */
	uint16_t nvm_version;
	uint8_t board_type;
	uint8_t n_hw_addrs;
	uint32_t mac_sku_flags;         /* struct iwl_nvm_get_info_sku */
	uint32_t valid_tx_ant;          /* struct iwl_nvm_get_info_phy */
	uint32_t valid_rx_ant;
	uint32_t lar_enabled;           /* struct iwl_nvm_get_info_regulatory_v1 */
	uint32_t n_channels;
	uint32_t channel_profile[110];
} IWL_PACKED;
#define NVM_CHANNEL_VALID               IWL_BIT(0)
#define NVM_CHANNEL_ACTIVE              IWL_BIT(3)
#define NVM_CHANNEL_RADAR               IWL_BIT(4)

/* ---- fw/api/phy-ctxt.h, binding.h, mac.h, sta.h */
#define FW_CTXT_ACTION_ADD              1
#define FW_CTXT_ACTION_MODIFY           2
#define FW_CTXT_ACTION_REMOVE           3
#define PHY_BAND_5                      0
#define PHY_BAND_24                     1
#define IWL_PHY_CHANNEL_MODE20          0
#define IWL_PHY_CTRL_POS_ABOVE          0
struct iwl_fw_channel_info {
	uint32_t channel;
	uint8_t band;
	uint8_t width;
	uint8_t ctrl_pos;
	uint8_t reserved;
} IWL_PACKED;
struct iwl_phy_context_cmd {
	uint32_t id_and_color;
	uint32_t action;
	struct iwl_fw_channel_info ci;
	uint32_t lmac_id;
	uint32_t rxchain_info;
	uint32_t dsp_cfg_flags;
	uint8_t secondary_ctrl_chnl_loc;
	uint8_t reserved[3];
} IWL_PACKED;
/* RLC_CONFIG_CMD_API_S_VER_2 (fw/api/datapath.h): the receive chains of a PHY context, which on firmware that has this
 * version are not in PHY_CONTEXT_CMD any more. rx_chain_info as in fw/api/phy-ctxt.h */
#define PHY_RX_CHAIN_VALID_POS          1
#define PHY_RX_CHAIN_CNT_POS            10
#define PHY_RX_CHAIN_MIMO_CNT_POS       12
struct iwl_rlc_config_cmd {
	uint32_t phy_id;
	uint32_t rx_chain_info, reserved;               /* struct iwl_rlc_properties */
	uint32_t sad[4];                                /* struct iwl_sad_properties: antenna diversity, not used */
	uint8_t flags, reserved2[3];
} IWL_PACKED;
static_assert(sizeof(struct iwl_rlc_config_cmd) == 32, "RLC_CONFIG_CMD v2");
#define MAX_MACS_IN_BINDING             3
#define FW_CTXT_INVALID                 0xffffffffu
struct iwl_binding_cmd {
	uint32_t id_and_color;
	uint32_t action;
	uint32_t macs[MAX_MACS_IN_BINDING];
	uint32_t phy;
	uint32_t lmac_id;
} IWL_PACKED;
#define FW_MAC_TYPE_BSS_STA             5
#define MAC_FILTER_IN_BEACON            IWL_BIT(6)
#define MAC_FILTER_ACCEPT_GRP           IWL_BIT(2)
#define MAC_PROT_FLG_TGG_PROTECT        IWL_BIT(3)
#define MAC_FLG_SHORT_SLOT              IWL_BIT(4)
#define MAC_FLG_SHORT_PREAMBLE          IWL_BIT(5)
#define NVM_MAC_SKU_FLAGS_BAND_2_4_ENABLED IWL_BIT(0)
#define NVM_MAC_SKU_FLAGS_BAND_5_2_ENABLED IWL_BIT(1)
struct iwl_ac_qos {
	uint16_t cw_min;
	uint16_t cw_max;
	uint8_t aifsn;
	uint8_t fifos_mask;
	uint16_t edca_txop;
} IWL_PACKED;
struct iwl_mac_data_sta {
	uint32_t is_assoc;
	uint32_t dtim_time;
	uint64_t dtim_tsf;
	uint32_t bi;
	uint32_t reserved1;
	uint32_t dtim_interval;
	uint32_t data_policy;
	uint32_t listen_interval;
	uint32_t assoc_id;
	uint32_t assoc_beacon_arrive_time;
} IWL_PACKED;
struct iwl_mac_ctx_cmd {
	uint32_t id_and_color;
	uint32_t action;
	uint32_t mac_type;
	uint32_t tsf_id;
	uint8_t node_addr[6];
	uint16_t reserved_for_node_addr;
	uint8_t bssid_addr[6];
	uint16_t reserved_for_bssid_addr;
	uint32_t cck_rates;
	uint32_t ofdm_rates;
	uint32_t protection_flags;
	uint32_t cck_short_preamble;
	uint32_t short_slot;
	uint32_t filter_flags;
	uint32_t qos_flags;
	struct iwl_ac_qos ac[5];
	union {
		struct iwl_mac_data_sta sta;
		uint8_t other[48];          /* the largest of the other mode unions (iwl_mac_data_go) */
	};
} IWL_PACKED;
#define STA_MODE_ADD                    0
#define STA_MODE_MODIFY                 1
#define IWL_STA_LINK                    0
#define STA_FLG_MAX_AGG_SIZE_64K        (3 << 19)
struct iwl_mvm_add_sta_cmd {
	uint8_t add_modify;
	uint8_t awake_acs;
	uint16_t tid_disable_tx;
	uint32_t mac_id_n_color;
	uint8_t addr[6];
	uint16_t reserved2;
	uint8_t sta_id;
	uint8_t modify_mask;
	uint16_t reserved3;
	uint32_t station_flags;
	uint32_t station_flags_msk;
	uint8_t add_immediate_ba_tid;
	uint8_t remove_immediate_ba_tid;
	uint16_t add_immediate_ba_ssn;
	uint16_t sleep_tx_count;
	uint8_t sleep_state_flags;
	uint8_t station_type;
	uint16_t assoc_id;
	uint16_t beamform_flags;
	uint32_t tfd_queue_msk;
	uint16_t rx_ba_window;
	uint8_t sp_length;
	uint8_t uapsd_acs;
} IWL_PACKED;
struct iwl_mvm_rm_sta_cmd {
	uint8_t sta_id;
	uint8_t reserved[3];
} IWL_PACKED;

#define STA_FLG_DRAIN_FLOW              (1 << 12)
/* phy.h: struct temp_report_ths_cmd; empty, it hands CT-kill and TX backoff to the firmware */
struct iwl_temp_report_ths_cmd {
	uint32_t num_temps;
	uint16_t thresholds[8];
} IWL_PACKED;
static_assert(sizeof(struct iwl_temp_report_ths_cmd) == 20, "temp report thresholds");

/* ---- fw/api/time-event.h */
#define SESSION_PROTECT_CONF_ASSOC      0
struct iwl_mvm_session_prot_cmd {
	uint32_t id_and_color;
	uint32_t action;
	uint32_t conf_id;
	uint32_t duration_tu;
	uint32_t repetition_count;
	uint32_t interval;
} IWL_PACKED;
struct iwl_mvm_session_prot_notif {
	uint32_t mac_link_id;
	uint32_t status;
	uint32_t start;
	uint32_t conf_id;
} IWL_PACKED;

/* ---- fw/api/datapath.h / txq.h */
#define IWL_SCD_QUEUE_ADD               0
#define IWL_SCD_QUEUE_REMOVE            1
#define IWL_MGMT_TID                    15
struct iwl_scd_queue_cfg_cmd {
	uint32_t operation;
	union {
		struct {
			uint32_t sta_mask;
			uint8_t tid;
			uint8_t reserved[3];
			uint32_t flags;
			uint32_t cb_size;
			uint64_t bc_dram_addr;
			uint64_t tfdq_dram_addr;
		} IWL_PACKED add;
		struct {
			uint32_t sta_mask;
			uint32_t tid;
		} IWL_PACKED remove;
	} IWL_PACKED u;
} IWL_PACKED;
struct iwl_tx_queue_cfg_rsp {
	uint16_t queue_number;
	uint16_t flags;
	uint16_t write_pointer;
	uint16_t reserved;
} IWL_PACKED;
/* the queue the firmware made, or -1. flags repeat the queue's configuration: a real AX201 answers 1, "enabled", with
 * every good queue. iwx and iwlwifi do not look at them either */
static inline int iwl_scd_queue_made(const struct iwl_tx_queue_cfg_rsp *r, uint32_t len)
{
	return len == sizeof *r && r->queue_number != 0 && r->queue_number < 512 ? r->queue_number : -1;
}
#define IWL_SEC_KEY_FLAG_CIPHER_CCMP    0x02
#define IWL_SEC_KEY_FLAG_MFP            IWL_BIT(5)      /* the key is for management frames as well */
#define IWL_SEC_KEY_FLAG_MCAST_KEY      IWL_BIT(6)
struct iwl_sec_key_cmd {
	uint32_t action;
	union {
		struct {
			uint32_t sta_mask;
			uint32_t key_id;
			uint32_t key_flags;
			uint8_t key[32];
			uint8_t tkip_mic_rx_key[8];
			uint8_t tkip_mic_tx_key[8];
			uint64_t rx_seq;
			uint64_t tx_seq;
		} IWL_PACKED add;
		struct {
			uint32_t sta_mask;
			uint32_t key_id;
			uint32_t key_flags;
		} IWL_PACKED remove;
	} IWL_PACKED u;
} IWL_PACKED;
struct iwl_tx_path_flush_cmd {
	uint32_t sta_id;
	uint16_t tid_mask;
	uint16_t reserved;
} IWL_PACKED;

/* ---- fw/api/tx.h */
#define IWL_TX_FLAGS_CMD_RATE           IWL_BIT(0)
#define IWL_TX_FLAGS_ENCRYPT_DIS        IWL_BIT(1)
#define IWL_TX_FLAGS_HIGH_PRI           IWL_BIT(2)
#define TX_CMD_OFFLD_MH_SIZE            8
#define TX_CMD_OFFLD_PAD                13
struct iwl_tx_cmd_gen2 {
	uint16_t len;
	uint16_t offload_assist;
	uint32_t flags;
	uint32_t pn_low;                /* struct iwl_dram_sec_info */
	uint16_t pn_high;
	uint16_t aux_info;
	uint32_t rate_n_flags;
} IWL_PACKED;
/* rate_n_flags, version 2 (fw/api/rs.h) */
#define RATE_MCS_ANT_POS                14
#define RATE_MCS_ANT_A_MSK              (1u << 14)
#define RATE_MCS_MOD_TYPE_CCK           (0u << 8)
#define RATE_MCS_MOD_TYPE_LEGACY_OFDM   (1u << 8)
/* struct iwl_tx_resp (version 7), single frame: offsets of what is used */
#define TX_RESP_STATUS_OFF              40
#define TX_RESP_SSN_OFF                 44
#define TX_STATUS_MSK                   0xff
#define TX_STATUS_SUCCESS               0x01

/* ---- fw/api/rx.h: struct iwl_rx_mpdu_desc (22000 "v1" layout, 48 bytes) */
#define IWL_RX_DESC_SIZE_V1             48
#define RX_MPDU_LEN_OFF                 0
#define RX_MPDU_MAC_FLAGS2_OFF          3
#define RX_MPDU_STATUS_OFF              12
#define RX_MPDU_ENERGY_A_OFF            32
#define RX_MPDU_ENERGY_B_OFF            33
#define RX_MPDU_CHANNEL_OFF             34
#define RX_MPDU_GP2_OFF                 36      /* the device's clock when the frame came, microseconds */
#define IWL_RX_MPDU_MFLG2_PAD           0x20
#define IWL_RX_MPDU_STATUS_CRC_OK       IWL_BIT(0)
#define IWL_RX_MPDU_STATUS_OVERRUN_OK   IWL_BIT(1)
#define IWL_RX_MPDU_STATUS_MIC_OK       IWL_BIT(6)
#define IWL_RX_MPDU_STATUS_SEC_MASK     (0x7 << 8)
#define IWL_RX_MPDU_STATUS_DECRYPTED    IWL_BIT(11)

/* ---- fw/api/scan.h: SCAN_REQ_UMAC version 15 (struct iwl_scan_req_umac_v17, "_VER_17 - 14") */
#define SCAN_TWO_LMACS                  2
#define SCAN_MAX_NUM_CHANS_V3           67
#define IWL_SCAN_MAX_OUT_OF_TIME        120     /* TU off the access point's channel at a time, and back on it */
#define IWL_SCAN_SUSPEND_TIME           120
#define PROBE_OPTION_MAX                20
#define SCAN_SHORT_SSID_MAX_SIZE        8
#define SCAN_BSSID_MAX_SIZE             16
#define SCAN_OFFLOAD_PROBE_REQ_SIZE     512
#define IWL_MAX_SCHED_SCAN_PLANS        2
#define IWL_UMAC_SCAN_GEN_FLAGS_V2_PASS_ALL       IWL_BIT(1)
#define IWL_UMAC_SCAN_GEN_FLAGS_V2_NTFY_ITER_COMPLETE IWL_BIT(2)
#define IWL_UMAC_SCAN_GEN_FLAGS_V2_USE_ALL_RX_CHAINS IWL_BIT(6)
#define IWL_UMAC_SCAN_GEN_FLAGS_V2_ADAPTIVE_DWELL IWL_BIT(7)
#define IWL_UMAC_SCAN_GEN_FLAGS_V2_FORCE_PASSIVE  IWL_BIT(11)
#define IWL_SCAN_CHANNEL_FLAG_ENABLE_CHAN_ORDER   IWL_BIT(5)
#define IWL_CHAN_CFG_FLAGS_BAND_POS     30
#define IWL_SCAN_OFFLOAD_COMPLETED      1
struct iwl_scan_general_params_v11 {
	uint16_t flags;
	uint8_t reserved;
	uint8_t scan_start_mac_or_link_id;
	uint8_t active_dwell[SCAN_TWO_LMACS];
	uint8_t adwell_default_2g;
	uint8_t adwell_default_5g;
	uint8_t adwell_default_social_chn;
	uint8_t flags2;
	uint16_t adwell_max_budget;
	uint32_t max_out_of_time[SCAN_TWO_LMACS];
	uint32_t suspend_time[SCAN_TWO_LMACS];
	uint32_t scan_priority;
	uint8_t passive_dwell[SCAN_TWO_LMACS];
	uint8_t num_of_fragments[SCAN_TWO_LMACS];
} IWL_PACKED;
struct iwl_scan_channel_cfg_umac {
	uint32_t flags;
	uint8_t channel_num;
	uint8_t band;                   /* v2..v4 */
	uint8_t iter_count;
	uint8_t iter_interval;
} IWL_PACKED;
/* One channel of a scan. Up to version 16 the band has a byte of its own and bits 30-31 of the flags must stay 0: a
 * real AX201 (QuZ, firmware 77, version 15) stops with 0x20103607 when they say "2.4 GHz". From version 17 on it is
 * the other way round: the byte is a power limit (0: none) and the band is in the flags.
 * directed: bit 0, send the probe of direct_scan[0] here (iwl_mvm_umac_scan_cfg_channels_v7). Without it no directed
 * probe goes out, so a hidden network is never found. Linux sets it for an active scan without a name, too. */
static inline void iwl_scan_set_channel(struct iwl_scan_channel_cfg_umac *c, uint8_t ver, uint8_t channel, uint8_t band,
    int directed)
{
	c->flags = directed ? 1u : 0;
	c->channel_num = channel;
	c->band = 0;
	if (ver < 17)
		c->band = band;
	else
		c->flags |= (uint32_t)band << IWL_CHAN_CFG_FLAGS_BAND_POS;
	c->iter_count = 1;
	c->iter_interval = 0;
}
struct iwl_scan_channel_params_v7 {
	uint8_t flags;
	uint8_t count;
	uint8_t n_aps_override[2];
	struct iwl_scan_channel_cfg_umac channel_config[SCAN_MAX_NUM_CHANS_V3];
} IWL_PACKED;
struct iwl_scan_umac_schedule {
	uint16_t interval;
	uint8_t iter_count;
	uint8_t reserved;
} IWL_PACKED;
struct iwl_scan_periodic_parms_v1 {
	struct iwl_scan_umac_schedule schedule[IWL_MAX_SCHED_SCAN_PLANS];
	uint16_t delay;
	uint16_t reserved;
} IWL_PACKED;
struct iwl_scan_probe_segment {
	uint16_t offset;
	uint16_t len;
} IWL_PACKED;
struct iwl_scan_probe_req {
	struct iwl_scan_probe_segment mac_header;
	struct iwl_scan_probe_segment band_data[3];
	struct iwl_scan_probe_segment common_data;
	uint8_t buf[SCAN_OFFLOAD_PROBE_REQ_SIZE];
} IWL_PACKED;
struct iwl_ssid_ie {
	uint8_t id;
	uint8_t len;
	uint8_t ssid[32];
} IWL_PACKED;
struct iwl_scan_probe_params_v4 {
	struct iwl_scan_probe_req preq;
	uint8_t short_ssid_num;
	uint8_t bssid_num;
	uint16_t reserved;
	struct iwl_ssid_ie direct_scan[PROBE_OPTION_MAX];
	uint32_t short_ssid[SCAN_SHORT_SSID_MAX_SIZE];
	uint8_t bssid_array[SCAN_BSSID_MAX_SIZE][6];
} IWL_PACKED;
struct iwl_scan_req_umac_v17 {
	uint32_t uid;
	uint32_t ooc_priority;
	struct iwl_scan_general_params_v11 general_params;
	struct iwl_scan_channel_params_v7 channel_params;
	struct iwl_scan_periodic_parms_v1 periodic_params;
	struct iwl_scan_probe_params_v4 probe_params;
} IWL_PACKED;
struct iwl_umac_scan_abort {
	uint32_t uid;
	uint32_t flags;
} IWL_PACKED;
struct iwl_umac_scan_complete {
	uint32_t uid;
	uint8_t last_schedule;
	uint8_t last_iter;
	uint8_t status;
	uint8_t ebs_status;
	uint32_t time_from_last_iter;
	uint32_t reserved;
} IWL_PACKED;

/* fw/api/rs.h: rate scaling in the firmware (TLC) */
enum { IWL_TLC_MNG_CH_WIDTH_20MHZ = 0 };
enum { IWL_TLC_MNG_CHAIN_A_MSK = 1 << 0, IWL_TLC_MNG_CHAIN_B_MSK = 1 << 1 };
enum { IWL_TLC_MNG_MODE_NON_HT = 0, IWL_TLC_MNG_MODE_HT = 1 };
enum { IWL_TLC_NSS_MAX = 2, IWL_TLC_MCS_PER_BW_NUM_V4 = 3 };
/* legacy rate indices (enum iwl_rates): bit n of non_ht_rates */
enum {
	IWL_RATE_1M_INDEX = 0, IWL_RATE_2M_INDEX, IWL_RATE_5M_INDEX, IWL_RATE_11M_INDEX, IWL_RATE_6M_INDEX,
	IWL_RATE_9M_INDEX, IWL_RATE_12M_INDEX, IWL_RATE_18M_INDEX, IWL_RATE_24M_INDEX, IWL_RATE_36M_INDEX,
	IWL_RATE_48M_INDEX, IWL_RATE_54M_INDEX,
};
struct iwl_tlc_config_cmd_v4 {
	uint8_t sta_id;
	uint8_t reserved1[3];
	uint8_t max_ch_width;
	uint8_t mode;
	uint8_t chains;
	uint8_t sgi_ch_width_supp;
	uint16_t flags;
	uint16_t non_ht_rates;
	uint16_t ht_rates[IWL_TLC_NSS_MAX][IWL_TLC_MCS_PER_BW_NUM_V4];
	uint16_t max_mpdu_len;
	uint16_t max_tx_op;
} IWL_PACKED;                           /* TLC_MNG_CONFIG_CMD_API_S_VER_4 */
static_assert(sizeof(struct iwl_tlc_config_cmd_v4) == 28, "iwl_tlc_config_cmd_v4");

#endif
