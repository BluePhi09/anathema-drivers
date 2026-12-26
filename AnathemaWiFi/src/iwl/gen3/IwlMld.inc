/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The "MLD API" flow of the Intel backend, for firmware without MAC_CONTEXT, BINDING and ADD_STA (gen3/iwl_mld.h has
 * the layouts and sources): MAC_CONFIG, LINK_CONFIG and STA_CONFIG with one link, as Linux's mvm/mld-*.c and
 * OpenBSD's iwx_mld_* do for a plain BSS client. IwlBackend.cpp includes this file once, inside its namespace; the
 * old flow calls these when `mld` is set, so everything else (the MLME, keys, the data queue) is shared.
 *
 * Copyright (c) 2026 the Anathema project. Parts Copyright (C) 2022-2025 Intel Corporation.
 */

/* MAC_CONFIG for MAC 0: a client of the AP we join; assoc tells the firmware the association is there */
int IwlBackend::mldMacConfig(uint32_t action, bool assoc)
{
	iwl_mac_config_cmd_v2_client c;
	bzero(&c, sizeof c);
	c.id_and_color = kMacId;
	c.action = action;
	if (action != FW_CTXT_ACTION_REMOVE) {
		c.mac_type = FW_MAC_TYPE_BSS_STA;
		memcpy(c.local_mld_addr, mac, 6);
		c.filter_flags = MAC_CFG_FILTER_ACCEPT_GRP | MAC_CFG_FILTER_ACCEPT_BEACON;
		c.client.is_assoc = assoc;
		c.client.assoc_id = assoc ? aid : 0;
	}
	return sendCmd(WIDE_ID(MAC_CONF_GROUP, MAC_CONFIG_CMD), 2, &c, sizeof c);
}

int IwlBackend::mldLinkConfig(uint32_t action, uint32_t changes, bool active)
{
	iwl_link_config_cmd l;
	bzero(&l, sizeof l);
	l.action = action;
	l.link_id = 0;
	l.mac_id = kMacId;
	l.phy_id = action == FW_CTXT_ACTION_ADD ? FW_CTXT_INVALID : kPhyId;   /* the channel comes with activation */
	memcpy(l.local_link_addr, mac, 6);
	if (action == FW_CTXT_ACTION_MODIFY) {
		l.modify_mask = changes;
		l.active = active;
		/* what the access point's beacon asks for (iwl_mvm_link_changed); always the whole command, modify_mask says
		 * which parts the firmware takes */
		const anx_bss_params &bp = bssTold;
		l.cck_rates = bp.ackCck;
		l.ofdm_rates = bp.ackOfdm;
		l.cck_short_preamble = bp.shortPreamble;
		l.short_slot = bp.shortSlot;
		l.protection_flags = bp.erpProtect ? LINK_PROT_FLG_TGG_PROTECT : 0;
		for (int i = 0; i < 4; i++) {
			l.ac[i].cw_min = 15; l.ac[i].cw_max = 1023; l.ac[i].aifsn = 2; l.ac[i].fifos_mask = txFifoMask(i);
		}
		l.bi = cur.r.beaconInterval ? cur.r.beaconInterval : 100;
		l.dtim_interval = l.bi * bp.dtimPeriod;
	}
	return sendCmd(WIDE_ID(MAC_CONF_GROUP, LINK_CONFIG_CMD), 2, &l, sizeof l);
}

/* the AP: added before authentication, then again with its AID once associated */
int IwlBackend::mldStaConfig(bool assoc)
{
	iwl_sta_cfg_cmd_v1 s;
	bzero(&s, sizeof s);
	s.sta_id = kStaId;
	s.link_id = 0;
	memcpy(s.peer_mld_address, cur.r.bssid, 6);
	memcpy(s.peer_link_address, cur.r.bssid, 6);
	s.station_type = STATION_TYPE_PEER;
	s.assoc_id = assoc ? aid : 0;
	/* (iwl_mvm_mld_cfg_sta) firmware that knows the field drops frames in clear that should have come protected */
	s.mfp = pmf.on && (fw.capa[IWL_UCODE_TLV_CAPA_STA_EXP_MFP_SUPPORT / 32] & 1u << IWL_UCODE_TLV_CAPA_STA_EXP_MFP_SUPPORT % 32);
	int r = sendCmd(WIDE_ID(MAC_CONF_GROUP, STA_CONFIG_CMD), 0, &s, sizeof s);
	if (!r)
		staAdded = true;
	return r;
}

int IwlBackend::mldAddContexts()
{
	int r;
	if ((r = mldMacConfig(macAdded ? FW_CTXT_ACTION_MODIFY : FW_CTXT_ACTION_ADD, false))) return r;
	macAdded = true;
	if (!bound) {                           /* here "bound" says the link exists */
		if ((r = mldLinkConfig(FW_CTXT_ACTION_ADD, 0, false))) return r;
		bound = true;
	}
	return mldLinkConfig(FW_CTXT_ACTION_MODIFY, LINK_CONTEXT_MODIFY_ACTIVE | LINK_CONTEXT_MODIFY_RATES_INFO, true);
}

/* macContext() for this command set: the MAC learns that it is associated (with the AID) or not any more, the link what
 * the access point's beacon asks for. There is no DTIM clock to give: this firmware takes it from the beacons */
int IwlBackend::mldMacContext(uint32_t action, bool assoc)
{
	int r = mldMacConfig(action, assoc);
	if (r)
		return r;
	macAssoc = assoc;
	if (!assoc || !bound)
		return r;
	IOLockLock(evLock);
	timingTold = true;
	IOLockUnlock(evLock);
	/* not LINK_CONTEXT_MODIFY_ACTIVE: the link is active since mldAddContexts() and is not activated twice */
	return mldLinkConfig(FW_CTXT_ACTION_MODIFY, LINK_CONTEXT_MODIFY_RATES_INFO | LINK_CONTEXT_MODIFY_PROTECT_FLAGS |
	    LINK_CONTEXT_MODIFY_QOS_PARAMS | LINK_CONTEXT_MODIFY_BEACON_TIMING, true);
}

void IwlBackend::mldRemoveContexts()
{
	if (staAdded) {
		uint32_t sta = kStaId;
		sendCmd(WIDE_ID(MAC_CONF_GROUP, STA_REMOVE_CMD), 0, &sta, sizeof sta);
		staAdded = false;
	}
	if (bound) {
		mldLinkConfig(FW_CTXT_ACTION_MODIFY, LINK_CONTEXT_MODIFY_ACTIVE, false);
		mldLinkConfig(FW_CTXT_ACTION_REMOVE, 0, false);
		bound = false;
	}
	if (macAdded) {
		mldMacConfig(FW_CTXT_ACTION_REMOVE, false);
		macAdded = false;
	}
}
