/* SPDX-License-Identifier: BSD-3-Clause AND ISC */
/*
 * Copyright (C) 2005-2014, 2018-2025 Intel Corporation
 * Copyright (C) 2013-2015 Intel Mobile Communications GmbH
 * Copyright (C) 2015-2017 Intel Deutschland GmbH
 * Copyright (c) 2014, 2016 genua gmbh <info@genua.de>
 * Copyright (c) 2014 Fixup Software Ltd.
 * Copyright (c) 2017 Stefan Sperling <stsp@openbsd.org>
 *
 * Anathema: registers, command ids and firmware structures of the 9000 family (Wireless-AC 9260, 9560, 9462, 9461)
 * that differ from the 22000 family's in ../iwl_api.h: the gen1 PCIe transport, the INIT/runtime firmware images,
 * and the firmware API of iwlwifi-9260-th-b0-jf-b0-46 and iwlwifi-9000-pu-b0-jf-b0-46. Collected from Linux 7.3.8
 * drivers/net/wireless/intel/iwlwifi (iwl-csr.h, iwl-fh.h, iwl-prph.h, iwl-scd.h, iwl-nvm-parse.c, iwl-phy-db.c,
 * mvm/scan.c, fw/api/{binding,coex,commands,config,nvm-reg,paging,phy-ctxt,phy,power,rs,scan,sf,sta,system,
 * time-event,tx,txq}.h, each "GPL-2.0 OR BSD-3-Clause", used here under BSD-3-Clause, whose full terms are in
 * iwl_api.h) and from OpenBSD sys/dev/pci/if_iwm.c, if_iwmreg.h and if_iwmvar.h (if_iwm.c 1.419, if_iwmreg.h
 * 1.70), whose notice is:
 *
 * Permission to use, copy, modify, and distribute this software for any purpose with or without fee is hereby
 * granted, provided that the above copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING
 * ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL,
 * DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR
 * PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION
 * WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Only what the gen1 code uses is here, with Linux's names; layouts are unchanged (checked against pahole of the
 * Linux objects).
 */
#ifndef ANX_IWL_GEN1_H
#define ANX_IWL_GEN1_H
#include <stdint.h>
#include "../iwl_api.h"
#include "../rx_legacy.h"

/* ---- CSR (iwl-csr.h) */
#define CSR_GIO_REG                     0x03c
#define CSR_GIO_REG_VAL_L0S_DISABLED    0x00000002
#define CSR_GIO_CHICKEN_BITS            0x100
#define CSR_GIO_CHICKEN_BITS_REG_BIT_L1A_NO_L0S_RX 0x00800000
#define CSR_DBG_HPET_MEM_REG            0x240
#define CSR_DBG_HPET_MEM_REG_VAL        0xffff0000
#define CSR_HW_IF_CONFIG_REG_HAP_WAKE   0x00080000
#define CSR_HW_IF_CONFIG_REG_MSK_MAC_STEP_DASH 0x0000000f
#define CSR_HW_IF_CONFIG_REG_BIT_MAC_SI 0x00000100
#define CSR_HW_IF_CONFIG_REG_BIT_RADIO_SI 0x00000200
#define CSR_HW_IF_CONFIG_REG_MSK_PHY_TYPE 0x00000c00
#define CSR_HW_IF_CONFIG_REG_MSK_PHY_DASH 0x00003000
#define CSR_HW_IF_CONFIG_REG_MSK_PHY_STEP 0x0000c000
#define CSR_HW_IF_CONFIG_REG_POS_PHY_TYPE 10
#define CSR_HW_IF_CONFIG_REG_POS_PHY_DASH 12
#define CSR_HW_IF_CONFIG_REG_POS_PHY_STEP 14
#define MSIX_FH_INT_CAUSES_D2S_CH0_NUM  IWL_BIT(16)
#define CSR_MBOX_SET_REG                0x088
#define CSR_MBOX_SET_REG_OS_ALIVE       IWL_BIT(5)
#define CSR_GP_CNTRL_REG_FLAG_RFKILL_WAKE_L1A_EN 0x04000000

/* ---- FH, the DMA engine in front of the gen1 queues (iwl-fh.h); direct registers */
#define FH_KW_MEM_ADDR_REG              0x197c
#define FH_SRVC_CHNL                    9
#define FH_SRVC_CHNL_SRAM_ADDR_REG      0x19c8
#define FH_TFDIB_CTRL0_REG(ch)          (0x1900 + 8 * (ch))
#define FH_TFDIB_CTRL1_REG(ch)          (0x1904 + 8 * (ch))
#define FH_MEM_TFDIB_REG1_ADDR_BITSHIFT 28
#define FH_MEM_TB_MAX_LENGTH            0x00020000
#define FH_UCODE_LOAD_STATUS            0x1af0
#define FH_TX_CHICKEN_BITS_REG          0x1e98
#define FH_TX_CHICKEN_BITS_SCD_AUTO_RETRY_EN 0x00000002
#define FH_TSSR_TX_STATUS_REG           0x1eb0
#define FH_TSSR_TX_STATUS_REG_MSK_CHNL_IDLE(ch) ((1u << (ch)) << 16)
#define FH_TCSR_CHNL_NUM                8
#define FH_TCSR_CHNL_TX_CONFIG_REG(ch)  (0x1d00 + 0x20 * (ch))
#define FH_TCSR_CHNL_TX_BUF_STS_REG(ch) (0x1d08 + 0x20 * (ch))
#define FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_PAUSE    0x00000000
#define FH_TCSR_TX_CONFIG_REG_VAL_DMA_CREDIT_DISABLE 0x00000000
#define FH_TCSR_TX_CONFIG_REG_VAL_DMA_CREDIT_ENABLE 0x00000008
#define FH_TCSR_TX_CONFIG_REG_VAL_CIRQ_HOST_ENDTFD  0x00100000
#define FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_ENABLE   0x80000000
#define FH_TCSR_CHNL_TX_BUF_STS_REG_VAL_TFDB_VALID  0x00000003
#define FH_TCSR_CHNL_TX_BUF_STS_REG_POS_TB_NUM      20
#define FH_TCSR_CHNL_TX_BUF_STS_REG_POS_TB_IDX      12
#define FH_MEM_CBBC_QUEUE(q)            ((q) < 16 ? 0x19d0 + 4 * (q) : (q) < 20 ? 0x1bf0 + 4 * ((q) - 16) : \
                                         0x1b20 + 4 * ((q) - 20))
#define TFD_QUEUE_SIZE_MAX              256
#define TFD_QUEUE_SIZE_BC_DUP           64
#define TFD_QUEUE_BC_SIZE               (TFD_QUEUE_SIZE_MAX + TFD_QUEUE_SIZE_BC_DUP)
#define IWL_NUM_OF_TBS                  20
#define IWL_FIRST_TB_SIZE               20      /* the first buffer of a TFD holds exactly this much */
#define IWL_TX_CRC_SIZE                 4
#define IWL_TX_DELIMITER_SIZE           4
#define IWL_GEN1_NUM_QUEUES             31
/* a byte-count entry (iwl_txq_gen1_update_byte_cnt_tbl): LEN is the TX command's len plus the MIC when the device
 * encrypts; with CRC and delimiter, in dwords on the 7000 to 22000 families; the station on top */
static inline uint16_t iwl_gen1_bc_entry(uint32_t len, uint32_t sta)
{
	return (uint16_t)(((len + IWL_TX_CRC_SIZE + IWL_TX_DELIMITER_SIZE + 3) / 4) | sta << 12);
}
/* gen1 TFD (struct iwl_tfd): 36-bit addresses, a 12-bit length per buffer */
struct iwl_tfd_tb {
	uint32_t lo;
	uint16_t hi_n_len;              /* address bits 32..35, length << 4 */
} IWL_PACKED;
struct iwl_tfd {
	uint8_t reserved1[3];
	uint8_t num_tbs;                /* low 5 bits */
	struct iwl_tfd_tb tbs[IWL_NUM_OF_TBS];
	uint32_t pad;
} IWL_PACKED;
static_assert(sizeof(struct iwl_tfd) == 128, "gen1 TFD");

/* ---- peripheral registers (iwl-prph.h); wrPrph() masks them to 20 bits */
#define RELEASE_CPU_RESET               0x300c
#define RELEASE_CPU_RESET_BIT           IWL_BIT(24)
#define LMPM_CHICK                      0xa01ff8
#define LMPM_CHICK_EXTENDED_ADDR_SPACE  IWL_BIT(0)
#define IWL_FW_MEM_EXTENDED_START       0x40000
#define IWL_FW_MEM_EXTENDED_END         0x57fff
#define PREG_PRPH_WPROT_9000            0xa04ce0
#define WFMP_MAC_ADDR_0                 0xa03080
#define WFMP_MAC_ADDR_1                 0xa03084
#define SB_CPU_1_STATUS                 0xa01e30
#define SB_CPU_2_STATUS                 0xa01e34
#define SCD_BASE                        0xa02c00
#define SCD_SRAM_BASE_ADDR              (SCD_BASE + 0x000)
#define SCD_DRAM_BASE_ADDR              (SCD_BASE + 0x008)
#define SCD_TXFACT                      (SCD_BASE + 0x010)
#define SCD_QUEUE_RDPTR(q)              (SCD_BASE + 0x068 + (q) * 4)            /* q < 20 */
#define SCD_QUEUE_STATUS_BITS(q)        (SCD_BASE + 0x10c + (q) * 4)            /* q < 20 */
#define SCD_GP_CTRL                     (SCD_BASE + 0x1a8)
#define SCD_GP_CTRL_ENABLE_31_QUEUES    IWL_BIT(0)
#define SCD_GP_CTRL_AUTO_ACTIVE_MODE    IWL_BIT(18)
#define SCD_CHAINEXT_EN                 (SCD_BASE + 0x244)
#define SCD_AGGR_SEL                    (SCD_BASE + 0x248)
#define SCD_EN_CTRL                     (SCD_BASE + 0x254)
#define SCD_QUEUE_STTS_REG_POS_TXF      0
#define SCD_QUEUE_STTS_REG_POS_ACTIVE   3
#define SCD_QUEUE_STTS_REG_POS_WSL      4
#define SCD_QUEUE_STTS_REG_POS_SCD_ACT_EN 19
#define SCD_QUEUE_STTS_REG_MSK          0x017f0000
#define SCD_QUEUE_CTX_REG2(win, frames) (((win) & 0x7f) | (((frames) & 0x7f) << 16))
/* the scheduler's SRAM, from SCD_SRAM_BASE_ADDR */
#define SCD_CONTEXT_MEM_LOWER_BOUND     0x600
#define SCD_CONTEXT_QUEUE_OFFSET(q)     (SCD_CONTEXT_MEM_LOWER_BOUND + (q) * 8)
#define SCD_TRANS_TBL_MEM_UPPER_BOUND   0x808
/* RFH, the RX DMA (one queue) */
#define RFH_Q0_FRBDCB_BA_LSB            0xa08000
#define RFH_Q0_FRBDCB_WIDX              0xa08080
#define RFH_Q0_FRBDCB_RIDX              0xa080c0
#define RFH_Q0_URBDCB_BA_LSB            0xa08100
#define RFH_Q0_URBDCB_WIDX              0xa08180
#define RFH_Q0_URBD_STTS_WPTR_LSB       0xa08200
#define RFH_GEN_CFG                     0xa09800
#define RFH_GEN_CFG_SERVICE_DMA_SNOOP   IWL_BIT(0)
#define RFH_GEN_CFG_RFH_DMA_SNOOP       IWL_BIT(1)
#define RFH_GEN_CFG_RB_CHUNK_SIZE_128   IWL_BIT(4)      /* PCIe; CNVi (IOSF) takes 64-byte chunks: 0 */
#define RFH_RXF_RXQ_ACTIVE              0xa0980c
#define RFH_RXF_DMA_RB_SIZE_4K          (0x4u << 16)
#define RFH_RXF_DMA_RBDCB_SIZE_256      (0x8u << 20)
#define RFH_RXF_DMA_MIN_RB_4_8          (3u << 24)
#define RFH_RXF_DMA_DROP_TOO_LARGE_MASK 0x04000000u
#define RFH_DMA_EN_ENABLE_VAL           IWL_BIT(31)

/* ---- firmware file: what the runtime-only parser (fw.c) leaves out */
#define IWL_UCODE_TLV_SEC_INIT          20
#define IWL_UCODE_TLV_DEF_CALIB         22
#define IWL_UCODE_TLV_PAGING            32
#define FW_PHY_CFG_RADIO_TYPE(v)        ((v) & 3)
#define FW_PHY_CFG_RADIO_STEP(v)        (((v) >> 2) & 3)
#define FW_PHY_CFG_RADIO_DASH(v)        (((v) >> 4) & 3)
#define FW_PHY_CFG_TX_CHAIN(v)          (((v) >> 16) & 0xf)
#define FW_PHY_CFG_RX_CHAIN(v)          (((v) >> 20) & 0xf)
#define FW_PHY_CFG_SHARED_CLK           IWL_BIT(31)

/* ---- commands (fw/api/commands.h); legacy ids go out in LONG_GROUP */
#define NVM_ACCESS_CMD                  0x88
#define PHY_DB_CMD                      0x6c
#define CALIB_RES_NOTIF_PHY_DB          0x6b
#define FW_PAGING_BLOCK_CMD             0x4f
#define REPLY_SF_CFG_CMD                0xd1
#define LQ_CMD                          0x4e
#define SCD_QUEUE_CFG                   0x1d
#define ADD_STA_KEY                     0x17
#define MGMT_MCAST_KEY                  0x1f
#define TIME_EVENT_CMD                  0x29
#define TIME_EVENT_NOTIFICATION         0x2a
#define DQA_ENABLE_CMD                  0x00    /* DATA_PATH_GROUP */
#define TEMP_REPORTING_THRESHOLDS_CMD   0x04    /* PHY_OPS_GROUP */
#define ADD_STA_SUCCESS                 0x1

/* fw/api/txq.h: the queues of "dynamic queue allocation" the driver chooses itself */
#define IWL_MVM_DQA_CMD_QUEUE           0
#define IWL_MVM_DQA_AUX_QUEUE           1
#define IWL_MVM_DQA_MIN_MGMT_QUEUE      5
#define IWL_MVM_TX_FIFO_BE              1
#define IWL_MVM_TX_FIFO_MCAST           5
#define IWL_MVM_TX_FIFO_CMD             7
#define IWL_MAX_TID_COUNT               8       /* "no QoS" */
#define IWL_FRAME_LIMIT                 64

struct iwl_dqa_enable_cmd { uint32_t cmd_queue; } IWL_PACKED;
/* SCD_QUEUE_CFG (0x1d) */
struct iwl_scd_txq_cfg_cmd {
	uint8_t token;
	uint8_t sta_id;
	uint8_t tid;
	uint8_t scd_queue;
	uint8_t action;                 /* 0 off, 1 on, 2 change the TID */
	uint8_t aggregate;
	uint8_t tx_fifo;
	uint8_t window;
	uint16_t ssn;
	uint16_t reserved;
} IWL_PACKED;

/* fw/api/nvm-reg.h: NVM sections read through the INIT image */
enum { NVM_READ_OPCODE = 0 };
enum { READ_NVM_CHUNK_SUCCEED = 0 };
enum {
	NVM_SECTION_TYPE_SW = 1,
	NVM_SECTION_TYPE_REGULATORY = 3,
	NVM_SECTION_TYPE_HW_9000 = 10,
	NVM_SECTION_TYPE_MAC_OVERRIDE = 11,
	NVM_SECTION_TYPE_PHY_SKU = 12,
};
#define IWL_NVM_DEFAULT_CHUNK_SIZE      2048
struct iwl_nvm_access_cmd {
	uint8_t op_code;
	uint8_t target;
	uint16_t type;
	uint16_t offset;
	uint16_t length;
} IWL_PACKED;
struct iwl_nvm_access_resp {
	uint16_t offset;
	uint16_t length;
	uint16_t type;
	uint16_t status;
	/* uint8_t data[] */
} IWL_PACKED;
/* iwl-nvm-parse.c, "extended" NVM: word offsets */
#define NVM_VERSION_EXT_NVM             0       /* SW section, le32 */
#define RADIO_CFG_FAMILY_EXT_NVM        0       /* PHY_SKU section, le32 */
#define EXT_NVM_RF_CFG_TX_ANT_MSK(x)    (((x) >> 24) & 0xf)
#define EXT_NVM_RF_CFG_RX_ANT_MSK(x)    (((x) >> 28) & 0xf)
#define MAC_ADDRESS_OVERRIDE_EXT_NVM    1       /* MAC_OVERRIDE section */
#define NVM_CHANNELS_EXTENDED           0       /* REGULATORY section, le16 each */
#define IWL_NVM_NUM_CHANNELS_EXT        51
#define NVM_LAR_OFFSET_OLD              0x4c7   /* REGULATORY section, before version 0xe39 */
#define NVM_LAR_OFFSET                  0x507
#define NVM_LAR_ENABLED                 0x7

/* cmdhdr.h: the PHY calibration results the INIT image gives and the runtime image takes */
enum { IWL_PHY_DB_CFG = 1, IWL_PHY_DB_CALIB_NCH, IWL_PHY_DB_UNUSED, IWL_PHY_DB_CALIB_CHG_PAPD,
       IWL_PHY_DB_CALIB_CHG_TXP };
struct iwl_phy_db_hdr { uint16_t type; uint16_t length; } IWL_PACKED;   /* then the data; the command likewise */

/* fw/api/config.h: PHY_CONFIGURATION_CMD without the per-chain filters (no version-3 command here) */
struct iwl_phy_cfg_cmd_v1 {
	uint32_t phy_cfg;
	uint32_t flow_trigger;          /* struct iwl_calib_ctrl */
	uint32_t event_trigger;
} IWL_PACKED;

/* fw/api/paging.h: the runtime image's paged part stays in host memory */
#define FW_PAGING_SIZE                  4096
#define NUM_OF_PAGE_PER_GROUP           8
#define PAGING_BLOCK_SIZE               (NUM_OF_PAGE_PER_GROUP * FW_PAGING_SIZE)
#define BLOCK_2_EXP_SIZE                15
#define PAGE_2_EXP_SIZE                 12
#define NUM_OF_FW_PAGING_BLOCKS         33
#define PAGING_CMD_IS_SECURED           IWL_BIT(9)
#define PAGING_CMD_IS_ENABLED           IWL_BIT(8)
#define PAGING_CMD_NUM_OF_PAGES_IN_LAST_GRP_POS 0
struct iwl_fw_paging_cmd {
	uint32_t flags;
	uint32_t block_size;
	uint32_t block_num;
	uint32_t device_phy_addr[NUM_OF_FW_PAGING_BLOCKS];
} IWL_PACKED;

/* fw/api/sf.h: the smart FIFO's watermarks and timers */
enum { SF_FULL_ON = 1, SF_UNINIT = 2, SF_INIT_OFF = 3 };
enum { SF_NUM_SCENARIO = 5 };
#define SF_W_MARK_MIMO2                 8192
#define SF_W_MARK_LEGACY                4096
#define SF_W_MARK_SCAN                  4096
#define SF_LONG_DELAY_AGING_TIMER       1000000
struct iwl_sf_cfg_cmd {
	uint32_t state;
	uint32_t watermark[2];                          /* long delay, full on */
	uint32_t long_delay_timeouts[SF_NUM_SCENARIO][2];
	uint32_t full_on_timeouts[SF_NUM_SCENARIO][2];  /* aging, idle */
} IWL_PACKED;
static_assert(sizeof(struct iwl_sf_cfg_cmd) == 92, "sf cfg");

/* fw/api/phy-ctxt.h: PHY_CONTEXT_CMD versions 1 and 2 (before the LMAC id and the chains moved) */
#define PHY_RX_CHAIN_VALID_POS          1
#define PHY_RX_CHAIN_CNT_POS            10
#define PHY_RX_CHAIN_MIMO_CNT_POS       12
struct iwl_phy_context_cmd_v1 {
	uint32_t id_and_color;
	uint32_t action;
	uint32_t apply_time;
	uint32_t tx_param_color;
	struct iwl_fw_channel_info ci;
	uint32_t txchain_info;          /* struct iwl_phy_context_cmd_tail */
	uint32_t rxchain_info;
	uint32_t acquisition_data;
	uint32_t dsp_cfg_flags;
} IWL_PACKED;
static_assert(sizeof(struct iwl_phy_context_cmd_v1) == 40, "phy context v1");
#define IWL_BINDING_CMD_SIZE_V1         24      /* iwl_binding_cmd without the LMAC id */

/* fw/api/sta.h */
enum { IWL_STA_AUX_ACTIVITY = 4 };
#define STA_MODIFY_TID_DISABLE_TX       IWL_BIT(1)
#define STA_MODIFY_QUEUES               IWL_BIT(7)
#define IWL_MVM_AUX_STA_ID              1
#define MAC_INDEX_AUX                   4
#define STA_KEY_FLG_NO_ENC              0
#define STA_KEY_FLG_CCM                 2
#define STA_KEY_FLG_WEP_KEY_MAP         IWL_BIT(3)
#define STA_KEY_FLG_KEYID_POS           8
#define STA_KEY_FLG_KEYID_MSK           (3 << STA_KEY_FLG_KEYID_POS)
#define STA_KEY_NOT_VALID               IWL_BIT(11)
#define STA_KEY_MULTICAST               IWL_BIT(14)
#define STA_KEY_MFP                     IWL_BIT(15)     /* management frames as well */
struct iwl_mvm_add_sta_key_cmd_v1 {
	uint8_t sta_id;                 /* struct iwl_mvm_add_sta_key_common */
	uint8_t key_offset;             /* the slot in the firmware's key table */
	uint16_t key_flags;
	uint8_t key[32];
	uint8_t rx_secur_seq_cnt[16];   /* the PN with a 2-byte hole after its first 2 bytes */
	uint8_t tkip_rx_tsc_byte2;
	uint8_t reserved;
	uint16_t tkip_rx_ttak[5];
} IWL_PACKED;
static_assert(sizeof(struct iwl_mvm_add_sta_key_cmd_v1) == 64, "add sta key v1");
/* fw/api/sta.h, version 2, for firmware with IWL_UCODE_TLV_CAPA_MULTI_QUEUE_RX_SUPPORT (both "-46" files have it) */
struct iwl_mvm_mgmt_mcast_key_cmd {
	uint32_t ctrl_flags;
	uint8_t igtk[32];
	uint32_t key_id;
	uint32_t sta_id;
	uint64_t receive_seq_cnt;
} IWL_PACKED;
static_assert(sizeof(struct iwl_mvm_mgmt_mcast_key_cmd) == 52, "mgmt mcast key v2");
/* version 1, for firmware without it (the 7000 family's): K1 and K2 are the firmware's own business and stay 0 */
struct iwl_mvm_mgmt_mcast_key_cmd_v1 {
	uint32_t ctrl_flags;
	uint8_t igtk[16], k1[16], k2[16];
	uint32_t key_id;
	uint32_t sta_id;
	uint64_t receive_seq_cnt;
} IWL_PACKED;
static_assert(sizeof(struct iwl_mvm_mgmt_mcast_key_cmd_v1) == 68, "mgmt mcast key v1");

/* fw/api/time-event.h, version 2 */
enum { TE_BSS_STA_AGGRESSIVE_ASSOC = 0 };
#define TE_V2_FRAG_NONE                 0
#define TE_V2_NOTIF_HOST_EVENT_START    IWL_BIT(0)
#define TE_V2_NOTIF_HOST_EVENT_END      IWL_BIT(1)
#define TE_V2_START_IMMEDIATELY         IWL_BIT(11)
struct iwl_time_event_cmd {
	uint32_t id_and_color;
	uint32_t action;
	uint32_t id;                    /* add: the event type; modify, remove: its unique id */
	uint32_t apply_time;
	uint32_t max_delay;
	uint32_t depends_on;
	uint32_t interval;
	uint32_t duration;              /* TU */
	uint8_t repeat;
	uint8_t max_frags;
	uint16_t policy;
} IWL_PACKED;
struct iwl_time_event_resp {
	uint32_t status;
	uint32_t id;
	uint32_t unique_id;
	uint32_t id_and_color;
} IWL_PACKED;
struct iwl_time_event_notif {
	uint32_t timestamp;
	uint32_t session_id;
	uint32_t unique_id;
	uint32_t id_and_color;
	uint32_t action;
	uint32_t status;
} IWL_PACKED;

/* fw/api/tx.h: TX_CMD version 6, the response in the version-3 layout */
#define TX_STATUS_DIRECT_DONE           0x02
#define TX_STATUS_FAIL_SHORT_LIMIT      0x82
#define TX_STATUS_FAIL_LONG_LIMIT       0x83
#define TX_CMD_FLG_PROT_REQUIRE         IWL_BIT(0)
#define TX_CMD_FLG_ACK                  IWL_BIT(3)
#define TX_CMD_FLG_STA_RATE             IWL_BIT(4)
#define TX_CMD_FLG_BT_DIS               IWL_BIT(12)
#define TX_CMD_FLG_SEQ_CTL              IWL_BIT(13)
#define TX_CMD_FLG_MH_PAD               IWL_BIT(20)
#define TX_CMD_SEC_CCM                  0x02
#define TX_CMD_LIFE_TIME_INFINITE       0xffffffff
#define IWL_RTS_DFAULT_RETRY_LIMIT      3
#define IWL_DEFAULT_TX_RETRY            15      /* one attempt for nearly every entry of the rate table */
#define IWL_MGMT_DFAULT_RETRY_LIMIT     3
struct iwl_tx_cmd_v6 {
	uint16_t len;                   /* MAC header, CCMP header, payload; not the padding */
	uint16_t offload_assist;
	uint32_t tx_flags;
	uint32_t scratch;               /* try_cnt, btkill_cnt: the device writes it back through dram_*_ptr */
	uint32_t rate_n_flags;
	uint8_t sta_id;
	uint8_t sec_ctl;
	uint8_t initial_rate_index;
	uint8_t reserved2;
	uint8_t key[16];
	uint32_t reserved3;
	uint32_t life_time;
	uint32_t dram_lsb_ptr;
	uint8_t dram_msb_ptr;
	uint8_t rts_retry_limit;
	uint8_t data_retry_limit;
	uint8_t tid_tspec;
	uint16_t pm_frame_timeout;
	uint16_t reserved4;
} IWL_PACKED;
static_assert(sizeof(struct iwl_tx_cmd_v6) == 56, "tx cmd v6");
#define TX_RESP_V3_FAILURE_FRAME_OFF    3       /* attempts that were not acknowledged */
#define TX_RESP_V3_STATUS_OFF           36
#define TX_RESP_V3_SSN_OFF              40
/* TXPATH_FLUSH version 1 */
#define DUMP_TX_FIFO_FLUSH              IWL_BIT(1)
struct iwl_tx_path_flush_cmd_v1 { uint32_t queues_ctl; uint16_t flush_ctl; uint16_t reserved; } IWL_PACKED;

/* fw/api/rs.h: rates in the version-1 format, and the link quality command (the driver's rate table) */
#define RATE_MCS_CCK_MSK_V1             IWL_BIT(9)
#define RATE_MCS_ANT_A_MSK_V1           IWL_BIT(14)
#define RATE_MCS_ANT_B_MSK_V1           IWL_BIT(15)
#define LINK_QUAL_MAX_RETRY_NUM         16
#define LQ_FLAG_USE_RTS_MSK             0x01
#define LINK_QUAL_AGG_TIME_LIMIT_DEF    4000
#define LINK_QUAL_AGG_DISABLE_START_DEF 3
#define LINK_QUAL_AGG_FRAME_LIMIT_DEF   63
struct iwl_lq_cmd {
	uint8_t sta_id;
	uint8_t reduced_tpc;
	uint16_t control;
	uint8_t flags;
	uint8_t mimo_delim;
	uint8_t single_stream_ant_msk;
	uint8_t dual_stream_ant_msk;
	uint8_t initial_rate_index[4];
	uint16_t agg_time_limit;
	uint8_t agg_disable_start_th;
	uint8_t agg_frame_cnt_limit;
	uint32_t reserved2;
	uint32_t rs_table[LINK_QUAL_MAX_RETRY_NUM];
	uint32_t ss_params;
} IWL_PACKED;
static_assert(sizeof(struct iwl_lq_cmd) == 88, "lq cmd");

/* fw/api/scan.h: SCAN_CFG_CMD version 1 and SCAN_REQ_UMAC version 8 (adaptive dwell v2) */
#define SCAN_CONFIG_FLAG_ACTIVATE               IWL_BIT(0)
#define SCAN_CONFIG_FLAG_ALLOW_CHUB_REQS        IWL_BIT(3)
#define SCAN_CONFIG_FLAG_SET_TX_CHAINS          IWL_BIT(8)
#define SCAN_CONFIG_FLAG_SET_RX_CHAINS          IWL_BIT(9)
#define SCAN_CONFIG_FLAG_SET_AUX_STA_ID         IWL_BIT(10)
#define SCAN_CONFIG_FLAG_SET_ALL_TIMES          IWL_BIT(11)
#define SCAN_CONFIG_FLAG_SET_CHANNEL_FLAGS      IWL_BIT(13)
#define SCAN_CONFIG_FLAG_SET_LEGACY_RATES       IWL_BIT(14)
#define SCAN_CONFIG_FLAG_SET_MAC_ADDR           IWL_BIT(15)
#define SCAN_CONFIG_FLAG_CLEAR_FRAGMENTED       IWL_BIT(17)
#define SCAN_CONFIG_N_CHANNELS(n)               ((uint32_t)(n) << 26)
#define SCAN_CONFIG_ALL_LEGACY_RATES            0x0fffu         /* OFDM 6..54 (bits 0..7), CCK 1..11 (8..11) */
#define SCAN_CONFIG_SUPPORTED_RATE(r)           ((r) << 16)
struct iwl_scan_config_v1 {
	uint32_t flags;
	uint32_t tx_chains;
	uint32_t rx_chains;
	uint32_t legacy_rates;
	uint32_t out_of_channel_time;
	uint32_t suspend_time;
	uint8_t dwell_active, dwell_passive, dwell_fragmented, dwell_extended;
	uint8_t mac_addr[6];
	uint8_t bcast_sta_id;
	uint8_t channel_flags;
	uint8_t channel_array[52];      /* the firmware's N_SCAN_CHANNELS, used or not */
} IWL_PACKED;
static_assert(sizeof(struct iwl_scan_config_v1) == 88, "scan config v1");
#define IWL_UMAC_SCAN_GEN_FLAGS_PASS_ALL        IWL_BIT(2)
#define IWL_UMAC_SCAN_GEN_FLAGS_PASSIVE         IWL_BIT(3)
#define IWL_UMAC_SCAN_GEN_FLAGS_PRE_CONNECT     IWL_BIT(4)
#define IWL_UMAC_SCAN_GEN_FLAGS_ITER_COMPLETE   IWL_BIT(5)
#define IWL_UMAC_SCAN_GEN_FLAGS_ADAPTIVE_DWELL  IWL_BIT(13)
#define IWL_UMAC_SCAN_GEN_FLAGS2_ALLOW_CHNL_REORDER IWL_BIT(1)
#define IWL_SCAN_PRIORITY_EXT_6                 6
#define IWL_SCAN_ADWELL_DEFAULT_LB_N_APS        2
#define IWL_SCAN_ADWELL_DEFAULT_N_APS_SOCIAL    10
#define IWL_SCAN_ADWELL_MAX_BUDGET_FULL_SCAN    300
#define IWL_SCAN_ADWELL_MAX_BUDGET_DIRECTED_SCAN 100
#define IWL_SCAN_V8_MAX_CHANNELS                52      /* the firmware's N_SCAN_CHANNELS: the slots are there, used or not */
struct iwl_scan_channel_cfg_umac_v1 {
	uint32_t flags;                 /* bit n: send a probe with direct_scan[n]'s SSID */
	uint8_t channel_num;
	uint8_t iter_count;
	uint16_t iter_interval;
} IWL_PACKED;
struct iwl_scan_probe_req_v1 {
	struct iwl_scan_probe_segment mac_header;
	struct iwl_scan_probe_segment band_data[2];
	struct iwl_scan_probe_segment common_data;
	uint8_t buf[SCAN_OFFLOAD_PROBE_REQ_SIZE];
} IWL_PACKED;
struct iwl_scan_req_umac_v8 {
	uint32_t flags;
	uint32_t uid;
	uint32_t ooc_priority;
	uint16_t general_flags;
	uint8_t reserved;
	uint8_t scan_start_mac_id;
	uint8_t active_dwell[2];
	uint8_t reserved2;
	uint8_t adwell_default_n_aps;
	uint8_t adwell_default_n_aps_social;
	uint8_t general_flags2;
	uint16_t adwell_max_budget;
	uint32_t max_out_time[2];
	uint32_t suspend_time[2];
	uint32_t scan_priority;
	uint8_t passive_dwell[2];
	uint8_t num_of_fragments[2];
	uint8_t channel_flags;          /* struct iwl_scan_umac_chan_param */
	uint8_t channel_count;
	uint16_t channel_reserved;
	struct iwl_scan_channel_cfg_umac_v1 channels[IWL_SCAN_V8_MAX_CHANNELS];
	/* struct iwl_scan_req_umac_tail_v1 */
	struct iwl_scan_umac_schedule schedule[IWL_MAX_SCHED_SCAN_PLANS];
	uint16_t delay;
	uint16_t tail_reserved;
	struct iwl_scan_probe_req_v1 preq;
	struct iwl_ssid_ie direct_scan[PROBE_OPTION_MAX];
} IWL_PACKED;
static_assert(__builtin_offsetof(struct iwl_scan_req_umac_v8, channels) == 52, "scan request v8");
static_assert(__builtin_offsetof(struct iwl_scan_req_umac_v8, direct_scan) == 1008, "scan request v8 tail");

/* ---- the 8000 family: what the 9000 family does another way (if_iwmreg.h) */
#define CSR_INT_BIT_ALIVE               IWL_BIT(0)
#define CSR_INT_BIT_SW_RX               IWL_BIT(3)
#define CSR_INT_BIT_CT_KILL             IWL_BIT(6)
#define CSR_INT_BIT_RF_KILL             IWL_BIT(7)
#define CSR_INT_BIT_SW_ERR              IWL_BIT(25)
#define CSR_INT_BIT_FH_TX               IWL_BIT(27)
#define CSR_INT_BIT_RX_PERIODIC         IWL_BIT(28)
#define CSR_INT_BIT_HW_ERR              IWL_BIT(29)
#define CSR_INT_BIT_FH_RX               IWL_BIT(31)
#define CSR_INT_BIT_WAKEUP              IWL_BIT(1)
#define CSR_INI_SET_MASK                (CSR_INT_BIT_FH_RX | CSR_INT_BIT_HW_ERR | CSR_INT_BIT_FH_TX | CSR_INT_BIT_SW_ERR | \
                                         CSR_INT_BIT_RF_KILL | CSR_INT_BIT_CT_KILL | CSR_INT_BIT_SW_RX | \
                                         CSR_INT_BIT_WAKEUP | CSR_INT_BIT_ALIVE | CSR_INT_BIT_RX_PERIODIC)
#define CSR_FH_INT_RX_MASK              (IWL_BIT(30) | IWL_BIT(17) | IWL_BIT(16))
#define CSR_FH_INT_TX_MASK              (IWL_BIT(1) | IWL_BIT(0))
#define CSR_INT_PERIODIC_REG            0x005
#define CSR_INT_PERIODIC_DIS            0x00
#define CSR_INT_PERIODIC_ENA            0xff
#define CSR_DBG_LINK_PWR_MGMT_REG       0x250
#define CSR_RESET_LINK_PWR_MGMT_DISABLED 0x80000000u
#define CSR_HW_IF_CONFIG_REG_ENABLE_PME 0x10000000
/* the one receive ring (FH channel 0) */
#define FH_RSCSR_CHNL0_STTS_WPTR_REG    0x1bc0
#define FH_RSCSR_CHNL0_RBDCB_BASE_REG   0x1bc4
#define FH_RSCSR_CHNL0_WPTR             0x1bc8
#define FH_RSCSR_CHNL0_RDPTR            0x1bcc
#define FH_MEM_RCSR_CHNL0_CONFIG_REG    0x1c00
#define FH_MEM_RCSR_CHNL0_RBDCB_WPTR    0x1c08
#define FH_MEM_RCSR_CHNL0_FLUSH_RB_REQ  0x1c10
#define FH_MEM_RSSR_RX_STATUS_REG       0x1c44
#define FH_RSSR_CHNL0_RX_STATUS_CHNL_IDLE 0x01000000
/* enabled, never stop for a full FIFO, interrupt the host after 0x11 units, 4 KiB buffers, 256 of them */
#define FH_RCSR_RX_CONFIG_8000          (0x80000000u | 0x00000004 | 0x00001000 | 0x11 << 4 | 8 << 20)
/* the MAC's step, which the AUX bus knows better than CSR_HW_REV (iwm_attach) */
#define WFPM_CTRL_REG                   0xa03030
#define ENABLE_WFPM                     0x80000000u
#define AUX_MISC_REG                    0xa200b0
#define HW_STEP_LOCATION_BITS           24
#define SILICON_C_STEP                  2u

/* ---- the 7000 family (7260, 3160, 7265, 7265D) ---- */
#define CSR_GIO_CHICKEN_BITS_REG_BIT_DIS_L0S_EXIT_TIMER 0x20000000
#define IWL_HOST_INT_OPER_MODE          0x80000000u     /* in CSR_INT_COALESCING */
/* the power management block */
#define APMG_CLK_EN_REG                 0x3004
#define APMG_CLK_DIS_REG                0x3008
#define APMG_PS_CTRL_REG                0x300c
#define APMG_PCIDEV_STT_REG             0x3010
#define APMG_RTC_INT_STT_REG            0x301c
#define APMG_CLK_VAL_DMA_CLK_RQT        0x00000200
#define APMG_PS_CTRL_EARLY_PWR_OFF_RESET_DIS 0x00400000
#define APMG_PS_CTRL_MSK_PWR_SRC        0x03000000      /* 0: VMAIN */
#define APMG_PCIDEV_STT_VAL_L1_ACT_DIS  0x00000800
#define APMG_RTC_INT_STT_RFKILL         0x10000000
#define OSC_CLK                         0xa04068
#define OSC_CLK_FORCE_CONTROL           0x8
/* UCODE_ALIVE_NTFY of these firmware versions: struct iwm_alive_resp_v1, _v2, _v3 */
#define ALIVE_RESP_V1_LEN               44
#define ALIVE_RESP_V2_LEN               64
#define ALIVE_RESP_V3_LEN               68

#define REPLY_RX_PHY_CMD                0xc0
#define TIME_QUOTA_CMD                  0x2c
#define IWL_MAX_QUOTA                   128
#define IWL_MAX_BINDINGS                4
/* TIME_QUOTA_CMD with the low latency field (API 38, which the -36 files have) */
struct iwl_time_quota_cmd {
	struct { uint32_t id_and_color, quota, max_duration, low_latency; } quotas[IWL_MAX_BINDINGS];
} IWL_PACKED;
static_assert(sizeof(struct iwl_time_quota_cmd) == 64, "time quota");
/* ... and without it: the 7000 family's -17 files */
struct iwl_time_quota_cmd_v1 {
	struct { uint32_t id_and_color, quota, max_duration; } quotas[IWL_MAX_BINDINGS];
} IWL_PACKED;
static_assert(sizeof(struct iwl_time_quota_cmd_v1) == 48, "time quota v1");

/* ---- the 7000 family's scan (iwm_lmac_scan) ---- */
#define SCAN_OFFLOAD_REQUEST_CMD        0x51
#define SCAN_OFFLOAD_ABORT_CMD          0x52
#define SCAN_OFFLOAD_COMPLETE           0x6d
#define REPLY_THERMAL_MNG_BACKOFF       0x7e
#define CAN_ABORT_STATUS                1
#define LMAC_SCAN_MAX_CHANNELS          40
#define LMAC_SCAN_FLAG_PASS_ALL         IWL_BIT(0)
#define LMAC_SCAN_FLAG_PASSIVE          IWL_BIT(1)
#define LMAC_SCAN_FLAG_PRE_CONNECTION   IWL_BIT(2)
#define LMAC_SCAN_FLAG_ITER_COMPLETE    IWL_BIT(3)
#define LMAC_SCAN_FLAG_EXTENDED_DWELL   IWL_BIT(7)
#define LMAC_SCAN_CHANNEL_SSID0         IWL_BIT(1)
#define LMAC_SCAN_CHANNEL_PARTIAL       IWL_BIT(28)
struct iwl_scan_req_tx_cmd { uint32_t tx_flags, rate_n_flags; uint8_t sta_id, reserved[3]; } IWL_PACKED;
struct iwl_scan_req_lmac {
	uint32_t reserved1;
	uint8_t n_channels, active_dwell, passive_dwell, fragmented_dwell, extended_dwell, reserved2;
	uint16_t rx_chain_select;
	uint32_t scan_flags, max_out_time, suspend_time;
	uint32_t flags;                 /* the first channel's band: 1 = 2.4 GHz */
	uint32_t filter_flags;
	struct iwl_scan_req_tx_cmd tx_cmd[2];
	struct iwl_ssid_ie direct_scan[20];
	uint32_t scan_prio, iter_num, delay;
	struct { uint16_t delay; uint8_t iterations, full_scan_mul; } schedule[2];
	struct { uint16_t flags, non_ebs_ratio; } channel_opt[2];
	struct { uint32_t flags; uint16_t channel_num, iter_count; uint32_t iter_interval; } channels[LMAC_SCAN_MAX_CHANNELS];
	struct iwl_scan_probe_req_v1 preq;
} IWL_PACKED;
static_assert(__builtin_offsetof(struct iwl_scan_req_lmac, channels) == 764 && sizeof(struct iwl_scan_req_lmac) == 1772, "scan request");

/* ---- its NVM, in words (iwm_nvm_section_type, iwm_nvm_offsets, iwm_nvm_channels) ---- */
#define NVM_SECTION_TYPE_HW_7000        0
#define NVM_7000_HW_ADDR                0x15
#define NVM_7000_VERSION                0
#define NVM_7000_RADIO_CFG              1
#define NVM_7000_SKU                    2
#define NVM_7000_CHANNELS               0x20
#define NVM_7000_N_CHANNELS             39
/* where a channel is in this family's lists, the NVM's and the country answer's (iwm_nvm_channels); -1: in none */
static inline int nvm7000Index(uint8_t ch)
{
	return ch <= 14 ? ch - 1 : ch <= 64 ? 14 + (ch - 36) / 4 : ch >= 100 && ch <= 144 ? 22 + (ch - 100) / 4 :
	    ch >= 149 && ch <= 165 ? 34 + (ch - 149) / 4 : -1;
}

#define CAPA_LAR_SUPPORT                1
#define CAPA_DS_PARAM_SET_IE_SUPPORT    9
#define CAPA_WFA_TPC_REP_IE_SUPPORT     10
#define CAPA_SOC_LATENCY_SUPPORT        37
#define CAPA_ULTRA_HB_CHANNELS          48

/* PHY_CONTEXT_CMD of a firmware without ULTRA_HB_CHANNELS: the channel in four bytes */
struct iwl_phy_context_cmd_8000 {
	uint32_t id_and_color;
	uint32_t action;
	uint32_t apply_time;
	uint32_t tx_param_color;
	uint8_t band, channel, width, ctrl_pos;
	uint32_t txchain_info;
	uint32_t rxchain_info;
	uint32_t acquisition_data;
	uint32_t dsp_cfg_flags;
} IWL_PACKED;
static_assert(sizeof(struct iwl_phy_context_cmd_8000) == 36, "phy context, 8000");

/* SCAN_REQ_UMAC version 7 (adaptive dwell, API 32 without 42 and 58: iwm_umac_scan) */
#define IWL_UMAC_SCAN_GEN_FLAGS_RRM_ENABLED     IWL_BIT(8)
#define IWL_SCAN_PRIORITY_HIGH                  2
struct iwl_scan_req_umac_v7 {
	uint32_t flags;
	uint32_t uid;
	uint32_t ooc_priority;
	uint16_t general_flags;
	uint8_t reserved;
	uint8_t scan_start_mac_id;
	uint8_t active_dwell;
	uint8_t passive_dwell;
	uint8_t fragmented_dwell;
	uint8_t adwell_default_n_aps;
	uint8_t adwell_default_n_aps_social;
	uint8_t reserved3;
	uint16_t adwell_max_budget;
	uint32_t max_out_time[2];
	uint32_t suspend_time[2];
	uint32_t scan_priority;
	uint8_t channel_flags;
	uint8_t channel_count;
	uint16_t channel_reserved;
	struct iwl_scan_channel_cfg_umac_v1 channels[IWL_SCAN_V8_MAX_CHANNELS];
	struct iwl_scan_umac_schedule schedule[IWL_MAX_SCHED_SCAN_PLANS];
	uint16_t delay;
	uint16_t tail_reserved;
	struct iwl_scan_probe_req_v1 preq;
	struct iwl_ssid_ie direct_scan[PROBE_OPTION_MAX];
} IWL_PACKED;
static_assert(__builtin_offsetof(struct iwl_scan_req_umac_v7, channels) == 48, "scan request v7");
static_assert(sizeof(struct iwl_scan_req_umac_v7) == 48 + 52 * 8 + 1220, "scan request v7 size");

#endif
