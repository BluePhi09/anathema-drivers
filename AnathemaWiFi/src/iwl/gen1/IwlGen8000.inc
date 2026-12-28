/* SPDX-License-Identifier: BSD-3-Clause AND ISC */
/*
 * The 8000 family (Wireless-AC 8260, 8265) as far as it differs from the 9000 family in IwlGen1.inc, after OpenBSD
 * if_iwm.c 1.419 (ISC; its notice is in iwl_gen1.h): plain CSR_INT interrupts over MSI, one receive ring with 32-bit
 * descriptors, another power-down, the older scan request and the time quota. Parts follow Linux iwlwifi as
 * IwlGen1.inc says. NEVER RUN ON A REAL CARD: off without boot-arg anxwifi_8000=1.
 *
 * Copyright (c) 2026 the Anathema project.
 */

/* ---- power ----------------------------------------------------------------------------------------------------- */

/* iwm_prepare_card_hw, iwm_set_hw_ready: ours once NIC_READY reads back */
bool IwlGen1Backend::prepareCard8000()
{
	auto ready = [this] {
		setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY);
		if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, 50))
			return false;
		setBit(CSR_MBOX_SET_REG, CSR_MBOX_SET_REG_OS_ALIVE);
		return true;
	};
	if (ready())
		return true;
	setBit(CSR_DBG_LINK_PWR_MGMT_REG, CSR_RESET_LINK_PWR_MGMT_DISABLED);
	IOSleep(1);
	for (int tries = 0, t = 0; tries < 10; tries++) {
		setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_PREPARE);
		do {
			if (ready())
				return true;
			IODelay(200);
			t += 200;
		} while (t < 150000);
		IOSleep(25);
	}
	LOG("NIC not ready (HW_IF_CONFIG 0x%08x)", rd(CSR_HW_IF_CONFIG_REG));
	return false;
}

/* iwm_attach: no radio id to read; the step, which the AUX bus tells apart from what CSR_HW_REV says */
bool IwlGen1Backend::readRfId()
{
	if (!f8000)
		return IwlBackend::readRfId();
	/* the 7265D has the 7265's PCI ids and only its revision tells: another firmware, which this driver does not have */
	if (f7000 && (hwRev & 0xfff0) == 0x210) {
		LOG("this is a 7265D (HW_REV 0x%08x), not a 7265: it needs iwlwifi-7265D firmware and is not supported yet", hwRev);
		return false;
	}
	if (!prepareCard8000())
		return false;
	if (f7000)
		return true;                            /* no step to look up: the registers below are the 8000's */
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_INIT_DONE);
	IODelay(2);
	if (!poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 25000)) {
		LOG("MAC clock not ready at probe (GP_CNTRL 0x%08x)", rd(CSR_GP_CNTRL));
		return false;
	}
	wrPrph(WFPM_CTRL_REG, rdPrph(WFPM_CTRL_REG) | ENABLE_WFPM);
	cStep = ((rdPrph(AUX_MISC_REG) >> HW_STEP_LOCATION_BITS) & 0xf) == 3;
	/* Intel made the 8260's firmware for step C only (iwlwifi refuses the others) */
	if (dev->device != 0x24fd && !cStep && (hwRev & 3) != SILICON_C_STEP) {
		LOG("Intel 8260 of a step other than C (HW_REV 0x%08x): there is no firmware for it", hwRev);
		return false;
	}
	return true;
}

void IwlGen1Backend::stopRxDma8000()
{
	if (!grabNic())
		return;
	wr(FH_MEM_RCSR_CHNL0_CONFIG_REG, 0);
	if (!poll(FH_MEM_RSSR_RX_STATUS_REG, FH_RSSR_CHNL0_RX_STATUS_CHNL_IDLE, FH_RSSR_CHNL0_RX_STATUS_CHNL_IDLE, 10000))
		LOG("the receive DMA did not come to rest");
	releaseNic();
}

/* iwm_stop_device with iwm_apm_stop */
void IwlGen1Backend::stopCard8000()
{
	setIntMask(0);
	wr(CSR_INT, 0xffffffff);
	wr(CSR_FH_INT_STATUS, 0xffffffff);
	if (grabNic()) {
		wrPrphHeld(SCD_TXFACT, 0);
		for (int ch = 0; ch < FH_TCSR_CHNL_NUM; ch++) {
			wr(FH_TCSR_CHNL_TX_CONFIG_REG(ch), 0);
			poll(FH_TSSR_TX_STATUS_REG, FH_TSSR_TX_STATUS_REG_MSK_CHNL_IDLE(ch),
			    FH_TSSR_TX_STATUS_REG_MSK_CHNL_IDLE(ch), 4000);
		}
		releaseNic();
	}
	stopRxDma8000();
	if (f7000)
		apmgStop();
	else
		releaseNic();                           /* (the 7000's are counted: this one would be somebody else's) */
	setBit(CSR_DBG_LINK_PWR_MGMT_REG, CSR_RESET_LINK_PWR_MGMT_DISABLED);
	setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_PREPARE | CSR_HW_IF_CONFIG_REG_ENABLE_PME);
	IOSleep(1);
	wr(CSR_DBG_LINK_PWR_MGMT_REG, rd(CSR_DBG_LINK_PWR_MGMT_REG) & ~CSR_RESET_LINK_PWR_MGMT_DISABLED);
	IOSleep(5);
	stopMaster();
	wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~CSR_GP_CNTRL_REG_FLAG_INIT_DONE);
	swReset();
	listenRfKill();                                 /* the radio switch is still heard */
	prepareCard8000();
}

/* ---- interrupts ------------------------------------------------------------------------------------------------ */

void IwlGen1Backend::maskRfKill()
{
	if (f8000)
		setIntMask(0);
	else
		IwlBackend::maskRfKill();
}

/* iwm_enable_rfkill_int */
void IwlGen1Backend::listenRfKill()
{
	if (!f8000) {
		IwlBackend::listenRfKill();
		return;
	}
	wr(CSR_INT, 0xffffffff);
	setIntMask(CSR_INT_BIT_RF_KILL);
}

/* A card whose cause can't be taken back sends the next message the moment its mask opens, and one gone wrong sends them
 * without being asked: shared/irq_storm_wifi.h keeps it quiet then, and pollTick() looks instead. The 7000 family only */
bool IwlGen1Backend::legacyInterrupt(int count)
{
	if (!f8000)
		return false;
	uint32_t before = rxRead;
	legacyCauses();
	if (f7000 && count > 0 && irqOn &&
	    anaStormCount(&storm, nowMs() * 1000000, count, (rxRead - before) & (kRxQueueSize - 1), pci, irq)) {
		if (storm.times == 1)
			LOG("the card interrupts without end: polling for %d s each time", kAnaStormSeconds);
		poller->setTimeoutMS(1);
	}
	return true;
}

bool IwlGen1Backend::stormTick()
{
	return f7000 && anaStormTick(&storm, nowMs() * 1000000, pci, irqOn ? irq : nullptr);
}

/* from the control thread: in the work loop, so that no message is being counted */
void IwlGen1Backend::stormOver()
{
	if (!f7000 || !wl)
		return;
	wl->runAction([](OSObject *, void *be, void *, void *, void *) -> IOReturn {
		auto *b = (IwlGen1Backend *)be;
		anaStormOver(&b->storm, b->pci, nullptr);
		return kIOReturnSuccess;
	}, target, this);
}

/* iwm_intr, without the interrupt cause table: CSR_INT itself is read */
void IwlGen1Backend::legacyCauses()
{
	if (!regs)
		return;
	wr(CSR_INT_MASK, 0);
	uint32_t r1 = rd(CSR_INT), r2 = rd(CSR_FH_INT_STATUS);
	if (r1 == 0xffffffff || (r1 & 0xfffffff0) == 0xa5a5a5a0) {
		/* gone or without power: it stays masked, and the control thread hears of it, as with the MSI-X cards */
		if (!fwDead) {
			LOG("the card does not answer (0x%08x)", r1);
			fwDead = true;
			post(EV_FW_ERROR);
		}
		return;
	}
	if (irq)
		irqCount++;
	if (r1 || r2)
		wr(CSR_INT, r1 | ~intMask);
	/* errors count while they are asked for: not while the firmware loads */
	if (r1 & intMask & (CSR_INT_BIT_SW_ERR | CSR_INT_BIT_HW_ERR)) {
		LOG("%s error (causes 0x%08x, fh 0x%08x)", r1 & CSR_INT_BIT_HW_ERR ? "hardware" : "firmware", r1, r2);
		fwDead = true;
		post(EV_FW_ERROR);
		return;                                 /* masked until the next start */
	}
	if (r1 & CSR_INT_BIT_RF_KILL)
		post(EV_RF_KILL);
	if (r1 & intMask & CSR_INT_BIT_CT_KILL)
		post(EV_CT_KILL);
	if (r1 & CSR_INT_BIT_FH_TX) {                   /* a firmware chunk is in */
		wr(CSR_FH_INT_STATUS, CSR_FH_INT_TX_MASK);
		post(EV_CHUNK);
	}
	if (r1 & (CSR_INT_BIT_FH_RX | CSR_INT_BIT_SW_RX | CSR_INT_BIT_RX_PERIODIC)) {
		if (r1 & (CSR_INT_BIT_FH_RX | CSR_INT_BIT_SW_RX))
			wr(CSR_FH_INT_STATUS, CSR_FH_INT_RX_MASK);
		if (r1 & CSR_INT_BIT_RX_PERIODIC)
			wr(CSR_INT, CSR_INT_BIT_RX_PERIODIC);
		/* one periodic interrupt 8 ms after real traffic, for a frame left behind */
		wr8(CSR_INT_PERIODIC_REG, CSR_INT_PERIODIC_DIS);
		if (r1 & (CSR_INT_BIT_FH_RX | CSR_INT_BIT_SW_RX))
			wr8(CSR_INT_PERIODIC_REG, CSR_INT_PERIODIC_ENA);
	}
	rxHandle();
	wr(CSR_INT_MASK, intMask);
}

/* for pollTick(): these cards have none of the MSI-X registers */
bool IwlGen1Backend::causesWait() const
{
	return f8000 ? rd(CSR_INT) & intMask : IwlBackend::causesWait();
}

/* ---- receive --------------------------------------------------------------------------------------------------- */

/* iwm_nic_rx_legacy_init: one ring of 32-bit buffer addresses (>> 8) and a status word; no used ring, the buffers
 * fill in the ring's order and each stays in its slot */
bool IwlGen1Backend::rxInit8000()
{
	stopRxDma8000();
	if (!allocRings()) {
		LOG("no memory for the rings");
		return false;
	}
	rxFill();
	__sync_synchronize();
	if (!grabNic()) {
		LOG("no access to the NIC for the RX set-up");
		return false;
	}
	wr(FH_MEM_RCSR_CHNL0_RBDCB_WPTR, 0);
	wr(FH_MEM_RCSR_CHNL0_FLUSH_RB_REQ, 0);
	wr(FH_RSCSR_CHNL0_RDPTR, 0);
	wr(FH_RSCSR_CHNL0_WPTR, 0);
	wr(FH_RSCSR_CHNL0_RBDCB_BASE_REG, (uint32_t)(rxFree.pa >> 8));
	wr(FH_RSCSR_CHNL0_STTS_WPTR_REG, (uint32_t)(rxStatus.pa >> 4));
	wr(FH_MEM_RCSR_CHNL0_CONFIG_REG, FH_RCSR_RX_CONFIG_8000);
	wr8(CSR_INT_COALESCING, IWL_HOST_INT_TIMEOUT_DEF);
	releaseNic();
	if (oscCard())
		setBit(CSR_INT_COALESCING, IWL_HOST_INT_OPER_MODE);
	wr(FH_RSCSR_CHNL0_WPTR, 8);
	return true;
}

void IwlGen1Backend::rxPut(uint32_t slot, uint32_t vid)
{
	if (!f8000) {
		IwlBackend::rxPut(slot, vid);
		return;
	}
	/* cleared for the next use: nothing an earlier frame's sender chose may read as a packet behind the new ones */
	bzero(rxBufs.va + (size_t)(vid - 1) * kRbSize, kRbSize);
	((uint32_t *)rxFree.va)[slot] = (uint32_t)((rxBufs.pa + (uint64_t)(vid - 1) * kRbSize) >> 8);
	rxGiven[slot] = (uint16_t)vid;
}

/* iwm_notif_intr: the last buffer done with, in steps of 8 */
void IwlGen1Backend::rxKick()
{
	if (!f8000) {
		IwlBackend::rxKick();
		return;
	}
	wr(FH_RSCSR_CHNL0_WPTR, ((rxRead + kRxQueueSize - 1) & (kRxQueueSize - 1)) & ~7u);
}

static_assert(ANX_RXL_CRC_OK == IWL_RX_MPDU_STATUS_CRC_OK && ANX_RXL_OVERRUN_OK == IWL_RX_MPDU_STATUS_OVERRUN_OK &&
    ANX_RXL_MIC_OK == IWL_RX_MPDU_STATUS_MIC_OK && ANX_RXL_DEC_DONE == IWL_RX_MPDU_STATUS_DECRYPTED, "status bits");

void IwlGen1Backend::rxLegacy(const uint8_t *p, uint32_t n)
{
	struct anx_rx_legacy_frame r;
	int e = anx_rx_legacy_mpdu(&lastPhy, p, n, &r);
	if (e) {
		if (e == ANX_RXL_BAD_CRC)
			stats.rxErrors++;
		return;
	}
	rxGp2 = r.gp2;
	deliverMpdu(r.f, r.len, r.status, r.rssi, r.channel);
}

/* ---- firmware operation ------------------------------------------------------------------------------------------ */

/* iwm_mac_ctxt_cmd_fill_sta: this firmware is given the reciprocals too, in fields that later ones reserve */
void IwlGen1Backend::finishMacCtx(iwl_mac_ctx_cmd &m)
{
	if (!f8000 || !m.sta.bi)
		return;
	m.sta.reserved1 = 0xffffffffu / m.sta.bi;
	m.sta.data_policy = m.sta.dtim_interval ? 0xffffffffu / m.sta.dtim_interval : 0;
}

/* iwm_update_quotas: this firmware has no dynamic quota, so the binding's share of the air is told to it */
int IwlGen1Backend::timeQuota(bool running)
{
	if (f7000)
		return timeQuota7000(running);
	iwl_time_quota_cmd c;
	bzero(&c, sizeof c);
	for (auto &q : c.quotas)
		q.id_and_color = FW_CTXT_INVALID;
	c.quotas[0].id_and_color = kPhyId;              /* the binding's id is the PHY context's */
	c.quotas[0].quota = running ? IWL_MAX_QUOTA : 0;
	return sendCmd(TIME_QUOTA_CMD, 0, &c, sizeof c);
}

/* iwm_run: after the station and the MAC context know of the association */
void IwlGen1Backend::setAssociated()
{
	/* "associated" goes to the firmware with the time of a beacon (iwm_mac_ctxt_cmd_fill_sta always has one). A join
	 * can be over before the access point's first beacon: two intervals of patience, the session is still ours */
	for (int ms = 0; f7000 && ms < 250 && !fwDead && !quitting; ms += 5) {
		IOLockLock(evLock);
		bool clock = (bcnSeen && bssNow.hasTim) || (events & (EV_DEAUTH | EV_FW_ERROR));
		IOLockUnlock(evLock);
		if (clock)
			break;
		IOSleep(5);
	}
	IwlBackend::setAssociated();
	if (!f8000)
		return;
	quotaOn = true;
	if (timeQuota(true))
		LOG("time quota refused");
}

/* iwm_run_stop: the quota is taken back before the MAC context says "not associated" (or goes) */
int IwlGen1Backend::macContext(uint32_t action, bool assoc)
{
	if (quotaOn && !assoc) {
		quotaOn = false;
		timeQuota(false);
	}
	return IwlBackend::macContext(action, assoc);
}

/* iwm_umac_scan with SCAN_REQ_UMAC version 7 (adaptive dwell, one set of dwell times) */
int IwlGen1Backend::scan8000(const WiFiScanRequest &q)
{
	static_assert(sizeof(iwl_scan_req_umac_v7) <= sizeof(iwl_scan_req_umac_v17), "shares scanCmd");
	if (fw.n_scan_channels && fw.n_scan_channels != IWL_SCAN_V8_MAX_CHANNELS) {
		LOG("scan: the firmware takes %u channels, the request has room for %u", fw.n_scan_channels,
		    IWL_SCAN_V8_MAX_CHANNELS);
		return kWiFiErrUnsupported;
	}
	iwl_scan_req_umac_v7 &s = *(iwl_scan_req_umac_v7 *)&scanCmd;
	uint64_t scanStart = nowMs();
	const bool directed = q.ssidLen && q.ssidLen <= 32;
	bzero(&s, sizeof s);
	scanUid = (scanUid + 1) & 0xff;
	s.uid = scanUid;
	s.ooc_priority = s.scan_priority = IWL_SCAN_PRIORITY_HIGH;
	s.general_flags = IWL_UMAC_SCAN_GEN_FLAGS_PASS_ALL | IWL_UMAC_SCAN_GEN_FLAGS_ITER_COMPLETE |
	    IWL_UMAC_SCAN_GEN_FLAGS_ADAPTIVE_DWELL | (q.passive ? IWL_UMAC_SCAN_GEN_FLAGS_PASSIVE : 0) |
	    (directed ? IWL_UMAC_SCAN_GEN_FLAGS_PRE_CONNECT : 0) |
	    (capa(CAPA_DS_PARAM_SET_IE_SUPPORT) && capa(CAPA_WFA_TPC_REP_IE_SUPPORT) ?
	    IWL_UMAC_SCAN_GEN_FLAGS_RRM_ENABLED : 0);
	s.scan_start_mac_id = kMacId;
	s.active_dwell = 10;
	s.passive_dwell = 110;
	s.fragmented_dwell = 44;
	s.adwell_default_n_aps = IWL_SCAN_ADWELL_DEFAULT_LB_N_APS;
	s.adwell_default_n_aps_social = IWL_SCAN_ADWELL_DEFAULT_N_APS_SOCIAL;
	s.adwell_max_budget = directed ? IWL_SCAN_ADWELL_MAX_BUDGET_DIRECTED_SCAN : IWL_SCAN_ADWELL_MAX_BUDGET_FULL_SCAN;
	if (linkState >= kLinkKeying)                   /* back to our AP's channel between hops */
		s.max_out_time[0] = s.suspend_time[0] = 120;
	unsigned n = scanChannels(q, s.channels);
	if (!n) {
		LOG("scan: none of the asked channels is in the NVM's list");
		return kWiFiErrInval;
	}
	s.channel_count = (uint8_t)n;
	s.schedule[0].iter_count = 1;
	if (directed) {
		s.direct_scan[0].len = q.ssidLen;
		memcpy(s.direct_scan[0].ssid, q.ssid, q.ssidLen);
	}
	scanProbe(s.preq);

	scanning = true;
	IOLockLock(evLock);
	events &= ~EV_SCAN_DONE;
	IOLockUnlock(evLock);
	int r = sendCmd(WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC), 7, &s, sizeof s);
	if (r) {
		scanning = false;
		return r;
	}
	return finishScan(scanStart);
}
