/* SPDX-License-Identifier: BSD-3-Clause AND ISC */
/*
 * The 7000 family (Wireless-AC 7260, 3160, 7265, 7265D) as far as it differs from the 8000 family in IwlGen8000.inc, after
 * OpenBSD if_iwm.c 1.419 (ISC; its notice is in iwl_gen1.h): the APMG power block, one CPU whose firmware is loaded
 * without a secure boot, the shorter ALIVE notices. NEVER RUN ON A REAL CARD: off without boot-arg anxwifi_7000=1.
 *
 * Copyright (c) 2026 the Anathema project.
 */

/* ---- the MAC held awake --------------------------------------------------------------------------------------- */

/* The other families may let the MAC go after each register access. Here a command holds it until its answer, while the
 * interrupt side and other threads reach for registers: the request goes away with the last who needs it. */
bool IwlGen1Backend::grabNic()
{
	if (!nicLock)
		return IwlBackend::grabNic();
	IOSimpleLockLock(nicLock);
	nicHold++;
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
	IOSimpleLockUnlock(nicLock);
	if (poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 15000))
		return true;
	releaseNic();
	return false;
}

void IwlGen1Backend::releaseNic()
{
	if (!nicLock) {
		IwlBackend::releaseNic();
		return;
	}
	IOSimpleLockLock(nicLock);
	if (nicHold)
		nicHold--;
	if (!nicHold)
		IwlBackend::releaseNic();
	IOSimpleLockUnlock(nicLock);
}

/* ---- power ----------------------------------------------------------------------------------------------------- */

/* iwm_apm_init, after the MAC clock runs */
void IwlGen1Backend::apmgStart()
{
	if (oscCard()) {
		/* the oscillator goes on in the link's low power states; the reads around it are the delay it wants */
		rdPrph(OSC_CLK);
		rdPrph(OSC_CLK);
		setPrph(OSC_CLK, OSC_CLK_FORCE_CONTROL, 0);
		rdPrph(OSC_CLK);
		rdPrph(OSC_CLK);
	}
	wrPrph(APMG_CLK_EN_REG, APMG_CLK_VAL_DMA_CLK_RQT);
	IODelay(20);
	setPrph(APMG_PCIDEV_STT_REG, APMG_PCIDEV_STT_VAL_L1_ACT_DIS, 0);
	wrPrph(APMG_RTC_INT_STT_REG, APMG_RTC_INT_STT_RFKILL);
	setPrph(APMG_PS_CTRL_REG, 0, APMG_PS_CTRL_MSK_PWR_SRC);         /* iwm_nic_init: from VMAIN */
}

/* iwm_stop_device: with the DMA channels at rest */
void IwlGen1Backend::apmgStop()
{
	wrPrph(APMG_CLK_DIS_REG, APMG_CLK_VAL_DMA_CLK_RQT);
	IODelay(5);
}

/* ---- firmware load --------------------------------------------------------------------------------------------- */

/* iwm_load_firmware_7000: one section after another up to the separator, then the CPU is let go */
bool IwlGen1Backend::loadImage7000(const FwSec *sec, unsigned n)
{
	unsigned done = 0;
	for (; done < n && sec[done].addr != IWL_SEP_CPU1_CPU2 && sec[done].addr != IWL_SEP_PAGING; done++)
		for (uint32_t o = 0; o < sec[done].len; o += kFwBounce)
			if (!loadChunk(sec[done].addr + o, sec[done].data + o,
			    sec[done].len - o < kFwBounce ? sec[done].len - o : (uint32_t)kFwBounce))
				return false;
	if (!done) {
		LOG("%s: an image without sections", fwName);
		return false;
	}
	setIntMask(CSR_INI_SET_MASK);
	wr(CSR_RESET, 0);
	return true;
}

/* The three forms of the notice that iwm_rx_pkt tells apart, by their length. The scheduler's memory and the first error
 * table are at the same place in all of them. */
void IwlGen1Backend::alive7000(const uint8_t *p, uint32_t n)
{
	uint32_t umac;
	if (n == ALIVE_RESP_V1_LEN)
		umac = 0;
	else if (n == ALIVE_RESP_V2_LEN)
		umac = le32(p + 56);
	else if (n == ALIVE_RESP_V3_LEN)
		umac = le32(p + 60);
	else {
		LOG("firmware ALIVE of %u bytes: no form of it that is known", n);
		post(EV_FW_ERROR);
		return;
	}
	if (le16(p) != IWL_ALIVE_STATUS_OK) {
		LOG("firmware ALIVE with bad status 0x%04x", le16(p));
		post(EV_FW_ERROR);
		return;
	}
	if (n == ALIVE_RESP_V3_LEN)
		LOG("firmware ALIVE (%u.%u, %u bytes)", le32(p + 8), le32(p + 4), n);
	else
		LOG("firmware ALIVE (%u.%u, %u bytes)", p[5], p[4], n);
	lmacErrTable = le32(p + 20);
	umacErrTable = umac;
	aliveScd = le32(p + 40);
	alive = true;
	post(EV_ALIVE);
}

/* ---- the NVM ---------------------------------------------------------------------------------------------------- */

/* iwm_parse_nvm_data for this family: two sections, 16-bit channel flags in its own order. No word about
 * LAR in it: a firmware that has it (the 7265D's) always waits for a country (iwm_send_update_mcc_cmd) */
int IwlGen1Backend::readNvm7000()
{
	uint8_t hw[64], sw[2 * (NVM_7000_CHANNELS + NVM_7000_N_CHANNELS)];
	int nHw = nvmSection(NVM_SECTION_TYPE_HW_7000, hw, sizeof hw);
	int nSw = nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw);
	if (nHw < 2 * (NVM_7000_HW_ADDR + 3) || nSw < (int)sizeof sw) {
		LOG("the NVM is too short (sections of %d and %d bytes)", nHw, nSw);
		return kWiFiErrIO;
	}
	uint16_t radio = le16(sw + 2 * NVM_7000_RADIO_CFG);
	skuFlags = le16(sw + 2 * NVM_7000_SKU);
	validTx = (radio >> 8 & 0xf) & FW_PHY_CFG_TX_CHAIN(fw.phy_sku);
	validRx = (radio >> 12 & 0xf) & FW_PHY_CFG_RX_CHAIN(fw.phy_sku);
	if (!validTx) validTx = 1;
	if (!validRx) validRx = 1;

	uint32_t flags[sizeof nvmChannels] = {};
	for (unsigned i = 0; i < sizeof nvmChannels; i++) {
		int at = nvm7000Index(nvmChannels[i]);
		if (at >= 0)
			flags[i] = le16(sw + 2 * (NVM_7000_CHANNELS + at));
	}
	setChannelMap(flags, sizeof nvmChannels);
	keepChannelMap();
	nChan = 0;
	for (uint8_t ch : nvmChannels)
		if (channelOk(ch))
			chan[nChan++] = ch;
	lar = capa(CAPA_LAR_SUPPORT);
	if (!nChan) {
		LOG("the NVM lists no channels");
		return kWiFiErrIO;
	}

	uint8_t m[6];
	for (int i = 0; i < 6; i++)
		m[i] = hw[2 * NVM_7000_HW_ADDR + (i ^ 1)];
	bool sure = macOk(m);
	if (!sure && !macRead) {
		LOG("no MAC address in the NVM");
		return kWiFiErrIO;
	}
	keepMac(sure ? m : permMac, sure);
	LOG("NVM version 0x%04x, SKU 0x%x, tx/rx antennas 0x%x/0x%x, %u channels, LAR %s, MAC %02x:%02x:%02x:%02x:%02x:%02x",
	    le16(sw + 2 * NVM_7000_VERSION), skuFlags, validTx, validRx, nChan, lar ? "on" : "off", mac[0], mac[1], mac[2],
	    mac[3], mac[4], mac[5]);
	return kWiFiOK;
}

/* ---- commands --------------------------------------------------------------------------------------------------- */

/* ADD_STA: the 7000's ends before the block-ack window and the U-APSD bytes, and knows no station type */
int IwlGen1Backend::addSta(iwl_mvm_add_sta_cmd &a)
{
	static_assert(sizeof a == 48 && __builtin_offsetof(iwl_mvm_add_sta_cmd, rx_ba_window) == 44, "ADD_STA");
	if (f7000)
		a.station_type = 0;
	return sendCmd(ADD_STA, 0, &a, f7000 ? 44 : sizeof a);
}

/* iwm_lmac_scan. Without a name to ask for the scan only listens, as iwm's does. */
int IwlGen1Backend::scan7000(const WiFiScanRequest &q)
{
	static_assert(sizeof(iwl_scan_req_lmac) <= sizeof scanCmd, "shares scanCmd");
	if (fw.n_scan_channels && fw.n_scan_channels != LMAC_SCAN_MAX_CHANNELS) {
		LOG("scan: the firmware takes %u channels, the request has room for %u", fw.n_scan_channels, LMAC_SCAN_MAX_CHANNELS);
		return kWiFiErrUnsupported;
	}
	iwl_scan_req_lmac &s = *(iwl_scan_req_lmac *)&scanCmd;
	uint64_t scanStart = nowMs();
	const bool directed = q.ssidLen && q.ssidLen <= 32 && !q.passive;
	iwl_scan_channel_cfg_umac_v1 c[IWL_SCAN_V8_MAX_CHANNELS];
	bzero(c, sizeof c);
	bzero(&s, sizeof s);
	unsigned n = scanChannels(q, c);
	static_assert(NVM_7000_N_CHANNELS <= LMAC_SCAN_MAX_CHANNELS, "readNvm7000 gives no more than there is room for");
	if (!n) {
		LOG("scan: none of the asked channels is in the NVM's list");
		return kWiFiErrInval;
	}
	s.n_channels = (uint8_t)n;
	for (unsigned i = 0; i < n; i++) {
		s.channels[i].flags = LMAC_SCAN_CHANNEL_PARTIAL | (directed ? LMAC_SCAN_CHANNEL_SSID0 : 0);
		s.channels[i].channel_num = c[i].channel_num;
		s.channels[i].iter_count = 1;
	}
	s.active_dwell = 10;
	s.passive_dwell = 110;
	s.fragmented_dwell = 44;
	s.extended_dwell = 90;
	s.rx_chain_select = (uint16_t)(1 | validRx << 1 | validRx << 4 | validRx << 7);
	s.scan_flags = LMAC_SCAN_FLAG_PASS_ALL | LMAC_SCAN_FLAG_ITER_COMPLETE | LMAC_SCAN_FLAG_EXTENDED_DWELL |
	    (directed ? LMAC_SCAN_FLAG_PRE_CONNECTION : LMAC_SCAN_FLAG_PASSIVE);
	if (linkState >= kLinkKeying)                   /* back to our AP's channel between hops */
		s.max_out_time = s.suspend_time = 120;
	s.flags = c[0].channel_num <= 14;
	s.filter_flags = 1u << 2 | 1u << 6;             /* group frames, beacons */
	uint32_t ant = 1u << (useAntB() ? 15 : 14);
	for (auto &t : s.tx_cmd) {
		t.tx_flags = 1u << 13 | 1u << 12;       /* the firmware numbers them, Bluetooth has no say */
		t.sta_id = IWL_MVM_AUX_STA_ID;
	}
	s.tx_cmd[0].rate_n_flags = 10 | 1u << 9 | ant;  /* 1 Mbit/s CCK */
	s.tx_cmd[1].rate_n_flags = 13 | ant;            /* 6 Mbit/s OFDM */
	if (directed) {
		s.direct_scan[0].len = q.ssidLen;
		memcpy(s.direct_scan[0].ssid, q.ssid, q.ssidLen);
	}
	s.scan_prio = 2;
	s.iter_num = 1;
	s.schedule[0].iterations = 1;
	s.schedule[0].full_scan_mul = 1;
	s.channel_opt[0].non_ebs_ratio = s.channel_opt[1].non_ebs_ratio = 1;
	scanProbe(s.preq);

	scanUid = (scanUid + 1) & 0xff;                 /* for the log; this firmware's scans have no number */
	scanning = true;
	IOLockLock(evLock);
	events &= ~EV_SCAN_DONE;
	IOLockUnlock(evLock);
	int r = sendCmd(SCAN_OFFLOAD_REQUEST_CMD, 0, &s, sizeof s);
	if (r) {
		scanning = false;
		return r;
	}
	return finishScan(scanStart);
}

/* iwm_lmac_scan_abort: 1 is yes, 2 "there is none", because it just ended. The end notice has no number either: one that
 * comes late would end the next scan, so the last who cares waits for it. */
int IwlGen1Backend::sendScanAbort(bool last)
{
	if (!f7000)
		return IwlBackend::sendScanAbort(last);
	uint8_t rsp[4] = {};
	uint32_t n = sizeof rsp;
	int r = sendCmd(SCAN_OFFLOAD_ABORT_CMD, 0, nullptr, 0, rsp, &n);
	if (r)
		return r;
	if (n < 4 || le32(rsp) != CAN_ABORT_STATUS)
		return kWiFiErrBusy;
	if (last)
		waitEvents(EV_SCAN_DONE, 1000);
	return kWiFiOK;
}

/* ---- association ---------------------------------------------------------------------------------------------- */

/* iwm_update_quotas: this firmware is of before the low latency field and wants the shorter entries */
int IwlGen1Backend::timeQuota7000(bool running)
{
	iwl_time_quota_cmd_v1 c;
	bzero(&c, sizeof c);
	for (auto &q : c.quotas)
		q.id_and_color = FW_CTXT_INVALID;
	c.quotas[0].id_and_color = kPhyId;              /* the binding's id is the PHY context's */
	c.quotas[0].quota = running ? IWL_MAX_QUOTA : 0;
	return sendCmd(TIME_QUOTA_CMD, 0, &c, sizeof c);
}

/* the key for broadcast management frames, in its first layout (struct iwm_mgmt_mcast_key_cmd) */
int IwlGen1Backend::installMgmtKey7000(uint8_t idx, const uint8_t key[16], const uint8_t ipn[6])
{
	iwl_mvm_mgmt_mcast_key_cmd_v1 k;
	bzero(&k, sizeof k);
	k.ctrl_flags = STA_KEY_FLG_CCM;
	memcpy(k.igtk, key, sizeof k.igtk);
	k.key_id = idx;
	k.sta_id = kStaId;
	k.receive_seq_cnt = anx_ccmp_pn_le(ipn);
	int r = sendCmd(MGMT_MCAST_KEY, 0, &k, sizeof k);
	anxWipe(&k, sizeof k);
	return r;
}
