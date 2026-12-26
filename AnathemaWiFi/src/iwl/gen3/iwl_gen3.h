/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2018-2025 Intel Corporation
 *
 * Anathema: what the AX210 generation (Ty and So MACs: AX210, AX211, and the AX201/AX203/AX101 of 12th-generation
 * and later platforms) does differently at the PCIe side and in the firmware interface from the AX200 (iwl_api.h).
 * Collected from Linux 7.3.8 drivers/net/wireless/intel/iwlwifi: pcie/iwl-context-info-v2.h, iwl-csr.h, iwl-prph.h,
 * pcie/gen1_2/internal.h (the receive descriptors, the gen3 byte-count entry), fw/api/{rx,tx,nvm-reg,alive}.h and
 * fw/file.h. Those files carry "SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause"; Anathema uses them under
 * BSD-3-Clause (the full terms are in ../iwl_api.h). OpenBSD's if_iwxreg.h (dual BSD/GPLv2, the BSD terms used here)
 * was the cross-check. Only the definitions the backend uses are here; layouts are unchanged.
 */
#ifndef ANX_IWL_GEN3_H
#define ANX_IWL_GEN3_H

#include "../iwl_api.h"
#include "pnvm.h"

/* boot: the context information, the image loader (IML), then the boot bit in CSR_HW_IF_CONFIG_REG */
#define CSR_CTXT_INFO_BOOT_CTRL         0x000
#define CSR_CTXT_INFO_ADDR              0x118
#define CSR_IML_DATA_ADDR               0x120
#define CSR_IML_SIZE_ADDR               0x128
#define CSR_AUTO_FUNC_BOOT_ENA          IWL_BIT(1)
#define CSR_LTR_LAST_MSG                0x0dc
#define MSIX_HW_INT_CAUSES_REG_IML      IWL_BIT(1)
#define MSIX_HW_INT_CAUSES_REG_RESET_DONE IWL_BIT(2)

/* what Bz and Gl (BE201, BE200) have elsewhere (iwl-csr.h, iwl-prph.h) */
#define CSR_FUNC_SCRATCH                0x02c
#define CSR_FUNC_SCRATCH_INIT_VALUE     0x01010101
#define CSR_FUNC_SCRATCH_POWER_OFF_MASK 0xffff
#define CSR_MAC_ADDR_BASE_BZ            0x030
#define CSR_DOORBELL_VECTOR             0x130
#define CSR_GP_CNTRL_REG_FLAG_MAC_INIT                  IWL_BIT(6)
#define CSR_GP_CNTRL_REG_FLAG_ROM_START                 IWL_BIT(7)
#define CSR_GP_CNTRL_REG_FLAG_MAC_STATUS                IWL_BIT(20)
#define CSR_GP_CNTRL_REG_FLAG_BZ_MAC_ACCESS_REQ         IWL_BIT(21)
#define CSR_GP_CNTRL_REG_FLAG_BUS_MASTER_DISABLE_STATUS IWL_BIT(28)
#define CSR_GP_CNTRL_REG_FLAG_BUS_MASTER_DISABLE_REQ    IWL_BIT(29)
#define CSR_GP_CNTRL_REG_FLAG_BZ_SW_RESET               IWL_BIT(31)
#define HBUS_TARG_WRPTR_RX_Q0           (512u << 16)
#define MSIX_HW_INT_CAUSES_REG_TOP_FATAL_ERR IWL_BIT(3)
#define MSIX_HW_INT_CAUSES_REG_SW_ERR_BZ IWL_BIT(5)
#define CNVI_AUX_MISC_CHIP              0xa200b0
#define CNVI_AUX_MISC_CHIP_MAC_STEP(v)  (((v) & 0xf000000) >> 24)
#define CNVI_AUX_MISC_CHIP_PROD_TYPE(v) ((v) & 0xfff)
#define CNVI_AUX_MISC_CHIP_PROD_TYPE_BZ_U 0x930
#define REG_CRF_ID_TYPE_FM              0x910

/* the UMAC's peripheral registers are 0x300000 higher than on the 22000 family (umac_prph_offset) */
#define IWL_GEN3_UMAC_PRPH_OFFSET       0x300000
#define UREG_DOORBELL_TO_ISR6           0xa05c04
#define UREG_DOORBELL_TO_ISR6_RESET_HANDSHAKE (IWL_BIT(0) | IWL_BIT(1))
#define UREG_DOORBELL_TO_ISR6_PNVM      IWL_BIT(20)

/* the receive DMA, stopped before a reset (iwl_pcie_rx_stop; at the UMAC offset) */
#define RFH_GEN_STATUS_AX210            0xa07824
#define RFH_RXF_DMA_CFG_AX210           0xa07880

/* the radio module's (CRF) own id, for a card whose OTP leaves the RF type of CSR_HW_RF_ID zero (iwl-prph.h) */
#define SD_REG_VER                      0xa29600        /* 22000 family */
#define SD_REG_VER_GEN2                 0xa2b800        /* AX210 generation */
#define WFPM_CTRL_REG                   0xa03030        /* this one and the next at the UMAC offset */
#define WFPM_OTP_CFG1_ADDR              0xa03098
#define WFPM_AUX_CTL_AUX_IF_MAC_OWNER_MSK IWL_BIT(31)
#define WFPM_OTP_CFG1_IS_CDB(v)         (((v) >> 4) & 1)
#define REG_CRF_ID_TYPE(v)              ((v) & 0xfff)
#define REG_CRF_ID_SLAVE(v)             (((v) >> 19) & 1)
#define REG_CRF_ID_STEP(v)              (((v) >> 24) & 0xf)
#define REG_CRF_ID_TYPE_JF_1            0x201
#define REG_CRF_ID_TYPE_JF_2            0x202
#define REG_CRF_ID_TYPE_GF              0x410
#define REG_CRF_ID_TYPE_HR_NONE_CDB_1X1 0x501
#define REG_CRF_ID_TYPE_HR_CDB          0x503
#define REG_CRF_ID_TYPE_HR_NONE_CDB     0x504

/* prph scratch control flags */
#define IWL_PRPH_SCRATCH_IMR_DEBUG_EN   IWL_BIT(1)
#define IWL_PRPH_SCRATCH_RB_SIZE_4K     IWL_BIT(16)
#define IWL_PRPH_SCRATCH_MTR_MODE       IWL_BIT(17)
#define IWL_PRPH_MTR_FORMAT_256B        0xc0000

#define IWL_UCODE_TLV_CAPA_FRAGMENTED_PNVM_IMG 32

struct iwl_prph_scratch_version { uint16_t mac_id, version, size, reserved; } IWL_PACKED;
struct iwl_prph_scratch_control { uint32_t control_flags, control_flags_ext; } IWL_PACKED;
struct iwl_prph_scratch_pnvm_cfg { uint64_t pnvm_base_addr; uint32_t pnvm_size, reserved; } IWL_PACKED;
struct iwl_prph_scratch_hwm_cfg { uint64_t hwm_base_addr; uint32_t hwm_size, debug_token_config; } IWL_PACKED;
struct iwl_prph_scratch_rbd_cfg { uint64_t free_rbd_addr; uint32_t reserved; } IWL_PACKED;
struct iwl_prph_scratch_uefi_cfg { uint64_t base_addr; uint32_t size, reserved; } IWL_PACKED;
struct iwl_prph_scratch_step_cfg { uint32_t mbx_addr_0, mbx_addr_1; } IWL_PACKED;
struct iwl_prph_scratch_ctrl_cfg {
	struct iwl_prph_scratch_version version;
	struct iwl_prph_scratch_control control;
	struct iwl_prph_scratch_pnvm_cfg pnvm_cfg;
	struct iwl_prph_scratch_hwm_cfg hwm_cfg;
	struct iwl_prph_scratch_rbd_cfg rbd_cfg;
	struct iwl_prph_scratch_uefi_cfg reduce_power_cfg;
	struct iwl_prph_scratch_step_cfg step_cfg;
} IWL_PACKED;
/* iwl_prph_scratch up to dram.common (the FSEQ images after it are for later parts) */
struct iwl_prph_scratch {
	struct iwl_prph_scratch_ctrl_cfg ctrl_cfg;
	uint32_t fseq_override;
	uint32_t step_analog_params;
	uint32_t reserved[8];
	uint64_t umac_img[IWL_MAX_DRAM_ENTRY];
	uint64_t lmac_img[IWL_MAX_DRAM_ENTRY];
	uint64_t virtual_img[IWL_MAX_DRAM_ENTRY];
} IWL_PACKED;
static_assert(__builtin_offsetof(struct iwl_prph_scratch, umac_img) == 124, "prph scratch layout");

struct iwl_prph_info { uint32_t boot_stage_mirror, ipc_status_mirror, sleep_notif, reserved; } IWL_PACKED;

struct iwl_context_info_v2 {
	uint16_t version, size;
	uint32_t config;
	uint64_t prph_info_base_addr;
	uint64_t cr_head_idx_arr_base_addr;
	uint64_t tr_tail_idx_arr_base_addr;
	uint64_t cr_tail_idx_arr_base_addr;
	uint64_t tr_head_idx_arr_base_addr;
	uint16_t cr_idx_arr_size, tr_idx_arr_size;
	uint64_t mtr_base_addr;
	uint64_t mcr_base_addr;
	uint16_t mtr_size, mcr_size;
	uint16_t mtr_doorbell_vec, mcr_doorbell_vec;
	uint16_t mtr_msi_vec, mcr_msi_vec;
	uint8_t mtr_opt_header_size, mtr_opt_footer_size, mcr_opt_header_size, mcr_opt_footer_size;
	uint16_t msg_rings_ctrl_flags;
	uint16_t prph_info_msi_vec;
	uint64_t prph_scratch_base_addr;
	uint32_t prph_scratch_size;
	uint32_t reserved;
} IWL_PACKED;
static_assert(sizeof(struct iwl_context_info_v2) == 104, "context info layout");

/* one 4 KiB page: the prph info, then two index arrays the device may touch (we do not use them) */
#define IWL_GEN3_PRPH_INFO_TR_TAIL      2048
#define IWL_GEN3_PRPH_INFO_CR_TAIL      3072

/* receive: a free buffer (the tag is our 1-based id) and a filled one */
struct iwl_rx_transfer_desc { uint16_t rbid; uint16_t reserved[3]; uint64_t addr; } IWL_PACKED;
struct iwl_rx_completion_desc { uint32_t reserved1; uint16_t rbid; uint8_t flags; uint8_t reserved2[25]; } IWL_PACKED;
struct iwl_rx_completion_desc_bz { uint16_t rbid; uint8_t flags; uint8_t reserved; } IWL_PACKED;
#define IWL_RX_CD_FLAGS_FRAGMENTED      IWL_BIT(0)      /* the packet goes on in the next buffer */
static_assert(sizeof(struct iwl_rx_transfer_desc) == 16 && sizeof(struct iwl_rx_completion_desc) == 32, "rx desc");

/* TX_CMD v10 */
struct iwl_tx_cmd_gen3 {
	uint16_t len;
	uint16_t flags;
	uint32_t offload_assist;
	uint32_t pn_low;                /* struct iwl_dram_sec_info */
	uint16_t pn_high, aux_info;
	uint32_t rate_n_flags;
	uint8_t reserved[8];
} IWL_PACKED;
static_assert(sizeof(struct iwl_tx_cmd_gen3) == 28, "tx cmd gen3");
/* iwl_pcie_gen2_update_byte_tbl from the AX210 on: the 802.11 frame's length (the TX command's len) in bytes in bits
 * 0..13, and the 64-byte chunks of the TFD itself that are in use, less one, in bits 14..15 */
static inline uint16_t iwl_gen3_bc_entry(uint32_t frameLen, uint32_t numTbs)
{
	uint32_t tfd = (uint32_t)sizeof(uint16_t) + numTbs * (uint32_t)sizeof(struct iwl_tfh_tb);
	return (uint16_t)(frameLen | (((tfd + 63) / 64 - 1) << 14));
}

/* struct iwl_rx_mpdu_desc with the v3 tail (REPLY_RX_MPDU_CMD notification version 5) */
#define IWL_RX_DESC_SIZE_V3             64
#define RX_MPDU_V3_MAC_PHY_BAND_OFF     7       /* PHY band in bits 6..7: PHY_BAND_24 1, PHY_BAND_5 0, PHY_BAND_6 2 */
#define RX_MPDU_V3_ENERGY_A_OFF         40
#define RX_MPDU_V3_CHANNEL_OFF          42
#define RX_MPDU_V3_GP2_OFF              44

#define PNVM_INIT_COMPLETE_NTFY         0xfe    /* REGULATORY_AND_NVM_GROUP: iwl_pnvm_init_complete_ntfy (status) */

/* the SKU id in ALIVE (iwl_alive_ntf_v6, after the two LMAC blocks and the UMAC block) */
#define IWL_ALIVE_V6_SKU_ID_OFF         116

#endif
