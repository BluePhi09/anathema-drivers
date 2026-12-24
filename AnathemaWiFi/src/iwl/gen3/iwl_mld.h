/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2022-2025 Intel Corporation
 *
 * Anathema: the firmware's "MLD API" for the MAC, the link and the station, which replaces MAC_CONTEXT, BINDING and
 * ADD_STA in firmware -83 and later; the Ma parts (Meteor Lake CNVi, 8086:7e40, and 2729) have nothing older.
 * Layouts from Linux 7.3.8 drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (GPL-2.0 OR BSD-3-Clause, used under
 * BSD-3-Clause: terms in ../iwl_api.h); the flow also follows OpenBSD's if_iwx.c (iwx_mld_*, ISC).
 */
#ifndef ANX_IWL_MLD_H
#define ANX_IWL_MLD_H
#include "../iwl_api.h"

/* MAC_CONF_GROUP */
#define MAC_CONFIG_CMD                  0x08
#define LINK_CONFIG_CMD                 0x09
#define STA_CONFIG_CMD                  0x0a
#define STA_REMOVE_CMD                  0x0c

#define MAC_CFG_FILTER_ACCEPT_GRP       IWL_BIT(2)
#define MAC_CFG_FILTER_ACCEPT_BEACON    IWL_BIT(3)
#define LINK_CONTEXT_MODIFY_ACTIVE      IWL_BIT(0)
#define LINK_CONTEXT_MODIFY_RATES_INFO  IWL_BIT(1)
#define LINK_CONTEXT_MODIFY_PROTECT_FLAGS IWL_BIT(2)
#define LINK_CONTEXT_MODIFY_QOS_PARAMS  IWL_BIT(3)
#define LINK_CONTEXT_MODIFY_BEACON_TIMING IWL_BIT(4)
#define LINK_PROT_FLG_TGG_PROTECT       IWL_BIT(0)      /* not the bit MAC_CONTEXT_CMD has for it */

/* MAC_CONTEXT_CONFIG_CMD_API_S_VER_2, for a BSS client */
struct iwl_mac_config_cmd_v2_client {
	uint32_t id_and_color, action, mac_type;
	uint8_t local_mld_addr[6]; uint16_t reserved_for_local_mld_addr;
	uint32_t filter_flags;
	uint16_t he_support, he_ap_support; uint32_t eht_support;
	uint32_t nic_not_ack_enabled;
	struct {
		uint8_t is_assoc, esr_transition_timeout;
		uint16_t medium_sync_delay, assoc_id, reserved1, data_policy, reserved2;
		uint32_t ctwin;
	} IWL_PACKED client;
} IWL_PACKED;
static_assert(sizeof(struct iwl_mac_config_cmd_v2_client) == 52, "MAC_CONFIG_CMD v2");

struct iwl_link_ac_qos { uint16_t cw_min, cw_max; uint8_t aifsn, fifos_mask; uint16_t edca_txop; } IWL_PACKED;
/* LINK_CONTEXT_CONFIG_CMD_API_S, 208 bytes in every version; versions below 7 have reserved words at the end */
struct iwl_link_config_cmd {
	uint32_t action, link_id, mac_id, phy_id;
	uint8_t local_link_addr[6]; uint16_t reserved_for_local_link_addr;
	uint32_t modify_mask, active, listen_lmac;
	uint32_t cck_rates, ofdm_rates, cck_short_preamble, short_slot, protection_flags, qos_flags;
	struct iwl_link_ac_qos ac[5];
	uint8_t htc_trig_based_pkt_ext, rand_alloc_ecwmin, rand_alloc_ecwmax, ndp_fdbk_buff_th_exp;
	struct { uint16_t cwmin, cwmax, aifsn, mu_time; } IWL_PACKED trig_based_txf[4];
	uint32_t bi, dtim_interval;
	uint16_t puncture_mask, frame_time_rts_th;
	uint32_t flags, flags_mask;
	uint8_t ref_bssid_addr[6]; uint16_t reserved_for_ref_bssid_addr;
	uint8_t bssid_index, bss_color, spec_link_id, ul_mu_data_disable;
	uint8_t ibss_bssid_addr[6]; uint16_t reserved_for_ibss_bssid_addr;
	uint32_t reserved3[8];
} IWL_PACKED;
static_assert(sizeof(struct iwl_link_config_cmd) == 208, "LINK_CONFIG_CMD");

/* STA_CMD_API_S_VER_1 */
struct iwl_sta_cfg_cmd_v1 {
	uint32_t sta_id, link_id;
	uint8_t peer_mld_address[6]; uint16_t reserved_for_peer_mld_address;
	uint8_t peer_link_address[6]; uint16_t reserved_for_peer_link_address;
	uint32_t station_type, assoc_id, beamform_flags, mfp, mimo, mimo_protection, ack_enabled, trig_rnd_alloc;
	uint32_t tx_ampdu_spacing, tx_ampdu_max_size, sp_length, uapsd_acs;
	uint8_t pkt_ext_qam_th[20];
	uint32_t htc_flags;
} IWL_PACKED;
static_assert(sizeof(struct iwl_sta_cfg_cmd_v1) == 96, "STA_CONFIG_CMD v1");
#define STATION_TYPE_PEER               0

#endif
