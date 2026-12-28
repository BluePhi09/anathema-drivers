/* SPDX-License-Identifier: BSD-3-Clause AND ISC */
/*
 * The 9000 family (Wireless-AC 9260; 9560, 9462, 9461 as CNVi) on the Intel backend, and the 8000 family (8260, 8265),
 * which shares all of it but what is in IwlGen8000.inc (flag f8000; never run on a real card). Included by IwlBackend.cpp at
 * the end of its anonymous namespace: IwlGen1Backend replaces the parts of IwlBackend this older generation does
 * differently and keeps the rest (control thread, scan results, authentication and association, 802.11 framing,
 * WPA2, the front-end interface).
 *
 * What differs, and where the sequences come from:
 *  - transport ("gen1"): the driver downloads the firmware itself through the FH service channel, an INIT image
 *    (NVM, calibration) and then the runtime image; it programs the RX queue (RFH), the byte-count table and the
 *    scheduler, and the 128-byte TFDs of the command queue (0) and one data queue (5). OpenBSD if_iwm.c (iwm(4):
 *    iwm_start_hw, iwm_apm_init, iwm_nic_init, iwm_nic_rx_mq_init, iwm_nic_tx_init, iwm_load_firmware_8000,
 *    iwm_post_alive, iwm_enable_ac_txq, iwm_stop_device), checked against Linux pcie/gen1_2/{trans,rx,tx}.c.
 *  - firmware operation, the API of core43 "-46": NVM sections through the INIT image, PHY DB, firmware paging,
 *    DQA queues, ADD_STA v10 and ADD_STA_KEY v1, PHY context v1, binding v1, TIME_EVENT_CMD, SCAN_REQ_UMAC v8,
 *    LQ_CMD rates, TX_CMD v6 with the CCMP header and key supplied per frame. iwm(4)'s iwm_run_init_mvm_ucode,
 *    iwm_init_hw, iwm_umac_scan, iwm_auth, iwm_tx and iwm_set_key_v1, with the layouts and the -46 command versions
 *    of Linux iwlwifi (mvm/{fw,nvm,sta,tx,scan,phy-ctxt,binding,time-event,sf}.c, iwl-nvm-parse.c, iwl-phy-db.c).
 *
 * Copyright (c) 2014, 2016 genua gmbh <info@genua.de>; Copyright (c) 2014 Fixup Software Ltd.; Copyright (c) 2017
 * Stefan Sperling <stsp@openbsd.org> (if_iwm.c, $OpenBSD: if_iwm.c,v 1.419 2025/12/01 16:30:46 stsp Exp $, ISC;
 * its notice is in iwl_gen1.h). Parts follow Linux iwlwifi, Copyright (C) 2005-2014, 2018-2025 Intel Corporation
 * and others, offered under GPL-2.0 OR BSD-3-Clause and used under BSD-3-Clause (terms in iwl_api.h).
 * Copyright (c) 2026 the Anathema project.
 */
#include "iwl_gen1.h"

#define HBUS_TARG_MEM_WADDR             0x410
#define HBUS_TARG_MEM_WDAT              0x418
#define CSR_INT_COALESCING              0x004
#define IWL_HOST_INT_TIMEOUT_DEF        0x40

class IwlGen1Backend final : public IwlBackend {
public:
	using IwlBackend::IwlBackend;
	~IwlGen1Backend() override;

	bool attach() override;
	bool transInit() override;
	void transStop() override;
	void fhCauses(uint32_t fh) override
	{
		if (fh & MSIX_FH_INT_CAUSES_D2S_CH0_NUM)
			post(EV_CHUNK);
	}
	int readNvm7000();
	int scan7000(const WiFiScanRequest &q);
	int sendScanAbort(bool last) override;
	int addSta(iwl_mvm_add_sta_cmd &a);
	bool grabNic() override;
	void releaseNic() override;
	void handlePacket(const uint8_t *pkt, uint32_t len) override;
	void handleTxResp(const uint8_t *p, uint32_t len) override;
	int sendCmd(uint16_t id, uint8_t version, const void *data, uint32_t len, void *resp = nullptr,
	    uint32_t *respLen = nullptr, uint32_t ms = 2000) override;
	int sendFrame(const uint8_t *hdr, uint32_t hdrLen, const uint8_t *body, uint32_t bodyLen, bool encrypt,
	    bool mgmt, bool tlcRate = false) override;
	int fwInit() override;
	int doScan(const WiFiScanRequest &r) override;
	int addContexts(const Bss &b) override;
	void removeContexts() override;
	int addStation(bool assoc) override;
	int addDataQueue() override;
	bool allocRings() override;
	int installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc) override;
	int installMgmtKey(uint8_t idx, const uint8_t key[16], const uint8_t ipn[6]) override;
	void removePairwiseKey() override;
	void configureTlc() override;
	int protectSession() override;
	uint8_t txFifoMask(int ac) const override { return (uint8_t)(1u << ac); }  /* FIFOs 0 to 3 here */
	int movePhyContext(uint8_t channel) override;
	void flushStation() override;
	void unprotectSession() override;
	int updateCountry(uint16_t mcc, uint8_t source) override;
	void periodic() override;
	void getLinkInfo(WiFiLinkInfo *info) const override;

	/* the 8000 family's side (IwlGen8000.inc); each hands on to IwlBackend for the 9000 family */
	bool readRfId() override;
	bool pre9000() const override { return f8000; }
	bool legacyInterrupt(int count) override;
	void legacyCauses();
	AnaStorm storm = {};
	bool stormTick() override;
	void stormOver() override;
	bool causesWait() const override;
	void maskRfKill() override;
	void listenRfKill() override;
	void rxPut(uint32_t slot, uint32_t vid) override;
	uint32_t rxVid(uint32_t slot) const override { return f8000 ? slot + 1 : IwlBackend::rxVid(slot); }
	void rxKick() override;
	void finishMacCtx(iwl_mac_ctx_cmd &m) override;
	void setAssociated() override;
	int macContext(uint32_t action, bool assoc) override;

private:
	const bool f7000 = (dev->flags & IWL_DEV_7000) != 0;
	const bool f8000 = f7000 || (dev->flags & IWL_DEV_8000);  /* what the 8000 and the 7000 family share */
	bool cStep = false;                             /* 8000: the MAC is of step C */
	uint32_t intMask = 0;                           /* 8000: CSR_INT_MASK as it should be */
	bool quotaOn = false;                           /* 8000: the association has its TIME_QUOTA */
	struct anx_rx_legacy_phy lastPhy = {};          /* 8000: of the frames that follow (RX path) */

	bool capa(unsigned bit) const { return fw.capa[bit / 32] >> (bit % 32) & 1; }
	void setIntMask(uint32_t m) { intMask = m; wr(CSR_INT_MASK, m); }
	bool prepareCard8000();
	/* the 7000 family's side (IwlGen7000.inc) */
	bool oscCard() const { return f7000 && dev->device < 0x095a; }  /* 7260 and 3160, not the 7265s */
	uint32_t aliveScd = 0;                          /* the scheduler's memory as the ALIVE notice names it */
	void apmgStart();
	IOSimpleLock *nicLock = nullptr;
	unsigned nicHold = 0;                   /* who needs the MAC awake: register accesses, and a command until its answer */
	void apmgStop();
	void alive7000(const uint8_t *p, uint32_t n);
	void stopRxDma8000();
	bool rxInit8000();
	void stopCard8000();
	void stopCard9000();
	bool rxInitMq();
	void rxLegacy(const uint8_t *p, uint32_t n);
	int scan8000(const WiFiScanRequest &q);
	unsigned scanChannels(const WiFiScanRequest &q, iwl_scan_channel_cfg_umac_v1 *c);
	void scanProbe(iwl_scan_probe_req_v1 &preq);
	int timeQuota(bool running);
	int timeQuota7000(bool running);
	int installMgmtKey7000(uint8_t idx, const uint8_t key[16], const uint8_t ipn[6]);
	bool useAntB() const { return (validTx & 2) && !(f8000 && (validTx & 1)); }  /* 8000: B is Bluetooth's too */

	enum : uint32_t { EV_CHUNK = 1u << 24 };        /* a firmware chunk is in (next to IwlBackend.cpp's EV_*) */
	enum {
		kDataQueueId = IWL_MVM_DQA_MIN_MGMT_QUEUE, /* management and (non-QoS) data, as iwm(4) */
		kQueueSize = TFD_QUEUE_SIZE_MAX,
		kFwBounce = FH_MEM_TB_MAX_LENGTH,
		kMaxInitSec = 24,
		kMaxPhyDb = 64,
		kNvmChunk = 896,                        /* a response fits IwlBackend's cmdResp */
		kRateTickMs = 500,                      /* iwm_calib_timeout */
		kMaxRates = 12,
		kNoRate = 0xff,
		kTidNonQos = 0,                         /* IWL_TID_NON_QOS: data; management is IWL_MAX_TID_COUNT */
	};
	struct FwSec { uint32_t addr; const uint8_t *data; uint32_t len; };
	bool loadImage7000(const FwSec *sec, unsigned n);
	struct PhyDb { uint16_t type, chg, len; uint8_t *data; };
	struct Rate { uint8_t rate, plcp; bool cck; };  /* rate in 500 kb/s */
	static const Rate kRates[kMaxRates];

	/* the firmware file: the INIT image's sections with the CPU separators, paging, the calibration defaults */
	FwSec initSec[kMaxInitSec];
	unsigned nInitSec = 0;
	uint32_t pagingSize = 0;
	uint32_t calibFlow[2] = {}, calibEvent[2] = {};  /* by image: runtime, INIT */
	bool bootInit = true;                           /* the image transInit() loads */

	DmaBlock fwBuf{}, kwPage{}, scdBc{}, cmdRing{}, dataRing{}, idleRing{};
	DmaBlock paging[NUM_OF_FW_PAGING_BLOCKS]{};
	uint32_t nPagingBlocks = 0, pagesInLast = 0;
	uint32_t scdBase = 0;
	bool dataQueueOn = false;
	PhyDb phyDb[kMaxPhyDb];
	unsigned nPhyDb = 0;

	/* what the NVM said */
	uint8_t chan[IWL_NVM_NUM_CHANNELS_EXT];
	unsigned nChan = 0;

	/* the pairwise key for TX_CMD, and the packet number the CCMP header carries */
	uint8_t txKey[16];
	uint64_t txPn = 0;
	uint32_t teUid = 0;                             /* the time event (while sessionOn) */

	/* the rates we share with the access point, slowest first */
	uint8_t rates[kMaxRates];                       /* indexes into kRates */
	unsigned nRates = 0;
	/* rate adaptation, under txLock: each data frame remembers the rate the firmware's table started with when it was
	 * queued, and only frames of the rate in use count (iwm_rx_tx_cmd_single) */
	struct anx_amrr amrr = {};
	uint8_t tableRate = kNoRate;                    /* the first entry of the table the firmware has */
	uint8_t slotRate[kQueueSize];
	uint16_t txRespSeq = 0;
	uint64_t rateTickAt = 0;

	bool parseInit(const uint8_t *d, uint32_t n);
	/* with the NIC held (grabNic) */
	void wrPrphHeld(uint32_t a, uint32_t v)
	{
		wr(HBUS_TARG_PRPH_WADDR, (a & 0x000fffff) | (3 << 24));
		wr(HBUS_TARG_PRPH_WDAT, v);
	}
	bool clearPersistence9000();
	int phyContext(uint32_t action, uint8_t channel);
	void parseRates();
	int sendRateTable(unsigned first);
	int drainStation(bool on);
	void wrPrph64(uint32_t a, uint64_t v) { wrPrph(a, (uint32_t)v); wrPrph(a + 4, (uint32_t)(v >> 32)); }
	bool nicInit();
	bool loadChunk(uint32_t dst, const uint8_t *data, uint32_t len);
	bool loadSections(const FwSec *sec, unsigned n, int cpu, unsigned *first);
	bool loadImage();
	bool postAlive();
	void writeSram(uint32_t addr, const uint32_t *v, uint32_t dwords);
	void enableCmdQueue();
	int enableQueue(uint8_t q, uint8_t sta, uint8_t tid, uint8_t fifo);
	void bcEntry(uint32_t q, uint32_t idx, uint8_t sta, uint32_t len);
	void bcPut(uint32_t q, uint32_t idx, uint16_t v);
	void putTfd(DmaBlock &ring, uint32_t idx, uint64_t pa, uint32_t len);
	int waitAlive(const char *what);
	int readNvm();
	bool findMac(const uint8_t *mo, int nMo);
	int nvmSection(uint16_t sec, uint8_t *out, uint32_t max);
	int initPaging();
	int sendPhyCfg(bool init);
	int sendPhyDb();
	int smartFifo(uint32_t state, uint32_t watermark);
	int setupRuntime();
	uint32_t rateFlags(const Rate &r) const { return antenna() | (r.cck ? RATE_MCS_CCK_MSK_V1 : 0) | r.plcp; }
	const Rate &lowestRate() const
	{
		for (auto &r : kRates)
			if (r.rate == bssTold.lowestBasic)
				return r;
		return kRates[cur.r.channel > 14 ? 3 : 0];      /* 6 or 1 Mb/s */
	}
	uint32_t antenna() const { return useAntB() ? RATE_MCS_ANT_B_MSK_V1 : RATE_MCS_ANT_A_MSK_V1; }
};

IwlGen1Backend::~IwlGen1Backend()
{
	ctlEnd();
	stopCard();                             /* (powerOff() does nothing any more once the driver goes) */
	for (unsigned i = 0; i < nPhyDb; i++)
		IOFree(phyDb[i].data, phyDb[i].len);
	nPhyDb = 0;
	static_assert(6 + NUM_OF_FW_PAGING_BLOCKS <= sizeof left / sizeof *left, "no room for the blocks");
	leave(fwBuf); leave(kwPage); leave(scdBc); leave(cmdRing); leave(dataRing); leave(idleRing);
	for (auto &b : paging) leave(b);
	if (nicLock)
		IOSimpleLockFree(nicLock);
	nicLock = nullptr;                      /* (the base's destructor has its own releaseNic) */
}

bool IwlGen1Backend::allocRings()
{
	return allocRx() && allocDma(cmdRing, kQueueSize * sizeof(iwl_tfd)) &&
	    allocDma(dataRing, kQueueSize * sizeof(iwl_tfd)) && allocDma(idleRing, kQueueSize * sizeof(iwl_tfd)) &&
	    allocDma(kwPage, 4096) && allocDma(scdBc, IWL_GEN1_NUM_QUEUES * TFD_QUEUE_BC_SIZE * 2) &&
	    allocDma(cmdBuf, kCmdQueueSize * kCmdBufSize) && allocDma(dataBuf, (size_t)kDataQueueSize * kTxBufSize) &&
	    allocDma(fwBuf, kFwBounce);
}

/* ---- the firmware file --------------------------------------------------------------------------------------- */

/* fw.c keeps the runtime image only; the INIT image's sections, the paging size and the calibration defaults are
 * taken here in file order. This INIT image carries no CPU1/CPU2 separator (the one before its CPU2 part has the
 * runtime image's type), and iwlwifi loads all of it as CPU1's: so does loadImage(). */
bool IwlGen1Backend::parseInit(const uint8_t *d, uint32_t n)
{
	for (uint32_t o = 88; o + 8 <= n; ) {
		uint32_t type = le32(d + o), len = le32(d + o + 4);
		const uint8_t *v = d + o + 8;
		if (len > n - o - 8)
			return false;
		switch (type) {
		case IWL_UCODE_TLV_SEC_INIT:
			if (len < 4 || nInitSec == kMaxInitSec)
				return false;
			initSec[nInitSec++] = { le32(v), v + 4, len - 4 };
			break;
		case IWL_UCODE_TLV_PAGING:
			if (len == 4)
				pagingSize = le32(v);
			break;
		case IWL_UCODE_TLV_DEF_CALIB:           /* ucode type (0 runtime, 1 INIT), flow, event triggers */
			if (len == 12 && le32(v) < 2) {
				calibFlow[le32(v)] = le32(v + 4);
				calibEvent[le32(v)] = le32(v + 8);
			}
			break;
		}
		o += 8 + ((len + 3) & ~3u);
	}
	return nInitSec > 0;
}

bool IwlGen1Backend::attach()
{
	/* before anything touches the card: code that no real one has run stays off unless it is asked for */
	uint32_t on = 0, sw = 0;
	if (f7000 && (!PE_parse_boot_argn("anxwifi_7000", &on, sizeof on) || !on)) {
		LOG("8086:%04x: %s found. Its driver has never run on a real card: off without boot-arg anxwifi_7000=1",
		    dev->device, iwl_dev_name(dev->device, 0, 0, 0));
		return false;
	}
	if (f8000 && !f7000 && (!PE_parse_boot_argn("anxwifi_8000", &on, sizeof on) || !on)) {
		LOG("8086:%04x: the Intel 8260/8265 driver has never run on a real card: off without boot-arg anxwifi_8000=1",
		    dev->device);
		return false;
	}
	swGroup = f8000 && PE_parse_boot_argn("anxwifi_swgroup", &sw, sizeof sw) && sw;
	if (f7000 && !nicLock && !(nicLock = IOSimpleLockAlloc()))
		return false;
	if (!IwlBackend::attach())
		return false;
	const uint8_t *img;
	size_t imgLen;
	if (!iwlFile(fwName, &img, &imgLen) || !parseInit(img, imgLen)) {
		LOG("%s: no INIT image", fwName);
		return false;
	}
	LOG("%s: INIT image of %u sections, paging %u KiB", fwName, nInitSec, pagingSize / 1024);
	return true;
}

/* ---- transport ----------------------------------------------------------------------------------------------- */

void IwlGen1Backend::writeSram(uint32_t addr, const uint32_t *v, uint32_t dwords)
{
	if (!grabNic())
		return;
	wr(HBUS_TARG_MEM_WADDR, addr);
	for (uint32_t i = 0; i < dwords; i++)
		wr(HBUS_TARG_MEM_WDAT, v ? v[i] : 0);
	releaseNic();
}

/* a BIOS may have left the persistence bit, which keeps the power state across a reset (iwm_clear_persistence_bit):
 * read without asking for access, which a device in that state may not give */
bool IwlGen1Backend::clearPersistence9000()
{
	auto rdRaw = [this](uint32_t a) {
		wr(HBUS_TARG_PRPH_RADDR, (a & 0x000fffff) | (3 << 24));
		return rd(HBUS_TARG_PRPH_RDAT);
	};
	uint32_t hpm = rdRaw(HPM_DEBUG);
	if ((hpm & 0xfffffff0) == 0xa5a5a5a0 || hpm == 0xffffffff || !(hpm & PERSISTENCE_BIT))
		return true;
	if (rdRaw(PREG_PRPH_WPROT_9000) & PREG_WFPM_ACCESS) {
		LOG("the persistence bit is set and write-protected: the card cannot be reset");
		return false;
	}
	wrPrphHeld(HPM_DEBUG, hpm & ~PERSISTENCE_BIT);
	LOG("persistence bit cleared before the reset");
	return true;
}

bool IwlGen1Backend::rxInitMq()
{
	/* RX queue 0 (iwm_nic_rx_mq_init): IwlBackend's rings, which rxHandle() serves, programmed by us */
	if (!allocRings()) {
		LOG("no memory for the rings");
		return false;
	}
	rxFill();
	__sync_synchronize();
	wrPrph(RFH_RXF_DMA_CFG, 0);
	wrPrph(RFH_RXF_RXQ_ACTIVE, 0);
	wrPrph64(RFH_Q0_FRBDCB_BA_LSB, rxFree.pa);
	wrPrph64(RFH_Q0_URBDCB_BA_LSB, rxUsed.pa);
	wrPrph64(RFH_Q0_URBD_STTS_WPTR_LSB, rxStatus.pa);
	wrPrph(RFH_Q0_FRBDCB_WIDX, 0);
	wrPrph(RFH_Q0_FRBDCB_RIDX, 0);
	wrPrph(RFH_Q0_URBDCB_WIDX, 0);
	wrPrph(RFH_RXF_DMA_CFG, RFH_DMA_EN_ENABLE_VAL | RFH_RXF_DMA_RB_SIZE_4K | RFH_RXF_DMA_MIN_RB_4_8 |
	    RFH_RXF_DMA_DROP_TOO_LARGE_MASK | RFH_RXF_DMA_RBDCB_SIZE_256);
	/* a CNVi sits on the chipset's own fabric (64-byte chunks), a card on PCIe (128) */
	wrPrph(RFH_GEN_CFG, RFH_GEN_CFG_RFH_DMA_SNOOP | RFH_GEN_CFG_SERVICE_DMA_SNOOP |
	    (dev->integrated ? 0 : RFH_GEN_CFG_RB_CHUNK_SIZE_128));
	wrPrph(RFH_RXF_RXQ_ACTIVE, IWL_BIT(0) | IWL_BIT(16));
	wr8(CSR_INT_COALESCING, IWL_HOST_INT_TIMEOUT_DEF);
	rxWrite = kRxQueueSize - 8;
	wr(RFH_Q0_FRBDCB_WIDX_TRG, rxWrite & ~7u);
	return true;
}

/* iwm_start_hw, iwm_apm_init, iwm_start_fw up to the download: a clean device with its clocks on, the interrupts,
 * one RX queue and the TX rings set up (iwm_nic_init) */
bool IwlGen1Backend::nicInit()
{
	if (f8000 && !prepareCard8000())
		return false;
	setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY);
	if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, 50000)) {
		setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_PREPARE);
		if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY,
		    150000)) {
			LOG("NIC not ready (HW_IF_CONFIG 0x%08x)", rd(CSR_HW_IF_CONFIG_REG));
			return false;
		}
	}
	setBit(CSR_MBOX_SET_REG, CSR_MBOX_SET_REG_OS_ALIVE);    /* for the management engine: an OS has the card */
	if (!f8000 && !clearPersistence9000())
		return false;
	if (f8000) {
		setIntMask(0);
		wr(CSR_FH_INT_STATUS, 0xffffffff);
	} else {
		wr(CSR_MSIX_FH_INT_MASK_AD, 0xffffffff);
		wr(CSR_MSIX_HW_INT_MASK_AD, 0xffffffff);
	}
	wr(CSR_INT, 0xffffffff);
	swReset();
	if (f7000)
		setBit(CSR_GIO_CHICKEN_BITS, CSR_GIO_CHICKEN_BITS_REG_BIT_DIS_L0S_EXIT_TIMER);
	apmInit();
	if (!wakeMac()) {
		LOG("MAC clock not ready (GP_CNTRL 0x%08x)", rd(CSR_GP_CNTRL));
		return false;
	}
	if (f7000)
		apmgStart();
	fwDead = false;
	if (f8000) {
		busOn();                                /* (the others: in confMsix()) */
		setIntMask(CSR_INT_BIT_RF_KILL);        /* iwm_enable_rfkill_int */
	} else {
		setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_RFKILL_WAKE_L1A_EN); /* the radio switch may wake the link */
		/* the firmware download needs the service channel's cause too */
		confMsix(MSIX_FH_INT_CAUSES_Q0 | MSIX_FH_INT_CAUSES_D2S_CH0_NUM | MSIX_FH_INT_CAUSES_FH_ERR,
		    MSIX_HW_INT_CAUSES_REG_ALIVE | MSIX_HW_INT_CAUSES_REG_RF_KILL | MSIX_HW_INT_CAUSES_REG_CT_KILL |
		    MSIX_HW_INT_CAUSES_REG_SW_ERR | MSIX_HW_INT_CAUSES_REG_HW_ERR);
	}
	if (radioOff()) {
		/* the INIT image cannot calibrate then (iwm_run_init_mvm_ucode) */
		LOG("the radio is switched off (RF-kill): waiting for the switch");
		return false;
	}

	/* the radio and step the firmware file was made for (iwm_nic_config, iwl_mvm_nic_config) */
	uint32_t phy = fw.phy_sku, cfg = rd(CSR_HW_IF_CONFIG_REG);
	cfg &= ~(CSR_HW_IF_CONFIG_REG_MSK_MAC_STEP_DASH | CSR_HW_IF_CONFIG_REG_MSK_PHY_TYPE |
	    CSR_HW_IF_CONFIG_REG_MSK_PHY_STEP | CSR_HW_IF_CONFIG_REG_MSK_PHY_DASH |
	    CSR_HW_IF_CONFIG_REG_BIT_RADIO_SI | CSR_HW_IF_CONFIG_REG_BIT_MAC_SI);
	/* the 8000 family's CSR_HW_REV has the step in its two low bits; the register wants it two bits up, the dash 0 */
	cfg |= (f8000 && !f7000 ? (cStep ? SILICON_C_STEP : hwRev & 3) << 2 : hwRev & CSR_HW_IF_CONFIG_REG_MSK_MAC_STEP_DASH) |
	    FW_PHY_CFG_RADIO_TYPE(phy) << CSR_HW_IF_CONFIG_REG_POS_PHY_TYPE |
	    FW_PHY_CFG_RADIO_STEP(phy) << CSR_HW_IF_CONFIG_REG_POS_PHY_STEP |
	    FW_PHY_CFG_RADIO_DASH(phy) << CSR_HW_IF_CONFIG_REG_POS_PHY_DASH;
	wr(CSR_HW_IF_CONFIG_REG, cfg);
	if (f7000)      /* the radio must not be left without power by an early reset of the platform (iwm_nic_config) */
		setPrph(APMG_PS_CTRL_REG, APMG_PS_CTRL_EARLY_PWR_OFF_RESET_DIS, 0);

	if (f8000 ? !rxInit8000() : !rxInitMq())
		return false;

	/* TX (iwm_nic_tx_init): the scheduler off, the keep-warm page, the TFD rings. Queues never enabled point at
	 * an idle ring. */
	bzero(cmdRing.va, cmdRing.len);
	bzero(dataRing.va, dataRing.len);
	bzero(scdBc.va, scdBc.len);
	cmdWrite = 0;
	dataQueue = -1;
	dataQueueOn = false;
	dataWrite = dataRead = 0;
	anx_tx_meter_init(&txMeter, kQueueSize - 1);
	memset(slotRate, kNoRate, sizeof slotRate);
	if (!grabNic()) {
		LOG("no access to the NIC for the TX set-up");
		return false;
	}
	wrPrphHeld(SCD_TXFACT, 0);
	wr(FH_KW_MEM_ADDR_REG, (uint32_t)(kwPage.pa >> 4));
	for (unsigned q = 0; q < IWL_GEN1_NUM_QUEUES; q++)
		wr(FH_MEM_CBBC_QUEUE(q), (uint32_t)((q == IWL_MVM_DQA_CMD_QUEUE ? cmdRing.pa :
		    q == kDataQueueId ? dataRing.pa : idleRing.pa) >> 8));
	releaseNic();
	setPrph(SCD_GP_CTRL, SCD_GP_CTRL_AUTO_ACTIVE_MODE | SCD_GP_CTRL_ENABLE_31_QUEUES, 0);
	setBit(CSR_MAC_SHADOW_REG_CTRL, 0x800fffff);

	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_SW_BIT_RFKILL);
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED);
	wr(CSR_INT, 0xffffffff);
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_SW_BIT_RFKILL);
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_SW_BIT_RFKILL);
	if (f8000)
		setIntMask(CSR_INT_BIT_FH_TX);          /* iwm_enable_fwload_interrupt */
	return true;
}

/* iwm_firmware_load_chunk: the FH service channel (9) copies from host memory into the device */
bool IwlGen1Backend::loadChunk(uint32_t dst, const uint8_t *data, uint32_t len)
{
	memcpy(fwBuf.va, data, len);
	__sync_synchronize();
	bool ext = dst >= IWL_FW_MEM_EXTENDED_START && dst <= IWL_FW_MEM_EXTENDED_END;
	if (ext)
		setPrph(LMPM_CHICK, LMPM_CHICK_EXTENDED_ADDR_SPACE, 0);
	IOLockLock(evLock);
	events &= ~EV_CHUNK;
	IOLockUnlock(evLock);
	if (grabNic()) {
		wr(FH_TCSR_CHNL_TX_CONFIG_REG(FH_SRVC_CHNL), FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_PAUSE);
		wr(FH_SRVC_CHNL_SRAM_ADDR_REG, dst);
		wr(FH_TFDIB_CTRL0_REG(FH_SRVC_CHNL), (uint32_t)fwBuf.pa);
		wr(FH_TFDIB_CTRL1_REG(FH_SRVC_CHNL), ((uint32_t)(fwBuf.pa >> 32) << FH_MEM_TFDIB_REG1_ADDR_BITSHIFT) | len);
		wr(FH_TCSR_CHNL_TX_BUF_STS_REG(FH_SRVC_CHNL), 1u << FH_TCSR_CHNL_TX_BUF_STS_REG_POS_TB_NUM |
		    1u << FH_TCSR_CHNL_TX_BUF_STS_REG_POS_TB_IDX | FH_TCSR_CHNL_TX_BUF_STS_REG_VAL_TFDB_VALID);
		wr(FH_TCSR_CHNL_TX_CONFIG_REG(FH_SRVC_CHNL), FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_ENABLE |
		    FH_TCSR_TX_CONFIG_REG_VAL_DMA_CREDIT_DISABLE | FH_TCSR_TX_CONFIG_REG_VAL_CIRQ_HOST_ENDTFD);
		releaseNic();
	}
	bool done = waitEvents(EV_CHUNK, 5000) & EV_CHUNK;
	if (ext)
		wrPrph(LMPM_CHICK, rdPrph(LMPM_CHICK) & ~LMPM_CHICK_EXTENDED_ADDR_SPACE);
	if (!done)
		LOG("firmware chunk for 0x%08x (%u bytes) did not load: %u interrupts, causes 0x%08x of 0x%08x, fh 0x%08x, "
		    "control 0x%08x", dst, len, irqCount, rd(CSR_INT), rd(CSR_INT_MASK), rd(CSR_FH_INT_STATUS), rd(CSR_GP_CNTRL));
	return done;
}

/* iwm_load_cpu_sections_8000: after each section the device is told by a bit in FH_UCODE_LOAD_STATUS (CPU1 in the
 * low half, CPU2 in the high), then that the CPU has all of its sections */
bool IwlGen1Backend::loadSections(const FwSec *sec, unsigned n, int cpu, unsigned *first)
{
	const int shift = cpu == 1 ? 0 : 16;
	uint32_t num = 1;
	unsigned i, last = 0;

	if (cpu == 1)
		*first = 0;
	else
		(*first)++;
	for (i = *first; i < n; i++) {
		last = i;
		if (sec[i].addr == IWL_SEP_CPU1_CPU2 || sec[i].addr == IWL_SEP_PAGING)
			break;
		for (uint32_t o = 0; o < sec[i].len; o += kFwBounce)
			if (!loadChunk(sec[i].addr + o, sec[i].data + o, sec[i].len - o < kFwBounce ? sec[i].len - o :
			    (uint32_t)kFwBounce))
				return false;
		if (grabNic()) {
			wr(FH_UCODE_LOAD_STATUS, rd(FH_UCODE_LOAD_STATUS) | num << shift);
			releaseNic();
		}
		num = num << 1 | 1;
	}
	*first = last;
	if (grabNic()) {
		wr(FH_UCODE_LOAD_STATUS, cpu == 1 ? 0xffff : 0xffffffff);
		releaseNic();
	}
	return true;
}

bool IwlGen1Backend::loadImage()
{
	FwSec rt[IWL_FW_MAX_SECTIONS + 2];
	const FwSec *sec = initSec;
	unsigned n = nInitSec, first = 0;

	if (!bootInit) {
		/* the runtime image as the file has it: CPU1, separator, CPU2 (its paged part stays in host memory) */
		n = 0;
		for (unsigned i = 0; i < fw.n_lmac + fw.n_umac; i++) {
			if (i == fw.n_lmac)
				rt[n++] = { IWL_SEP_CPU1_CPU2, nullptr, 0 };
			rt[n++] = { fw.rt[i].addr, fw.rt[i].data, fw.rt[i].len };
		}
		sec = rt;
	}
	if (f7000)
		return loadImage7000(sec, n);
	wrPrph(RELEASE_CPU_RESET, RELEASE_CPU_RESET_BIT);
	if (!loadSections(sec, n, 1, &first) || !loadSections(sec, n, 2, &first))
		return false;
	if (f8000)
		setIntMask(CSR_INI_SET_MASK);           /* iwm_load_firmware_8000: now ALIVE and the rest may come */
	return true;
}

bool IwlGen1Backend::transInit()
{
	alive = false;
	aliveScd = 0;
	if (!nicInit())
		return false;
	return loadImage();
}

void IwlGen1Backend::stopCard9000()
{
	wr(CSR_MSIX_FH_INT_MASK_AD, 0xffffffff);
	wr(CSR_MSIX_HW_INT_MASK_AD, 0xffffffff);
	/* iwm_stop_device, iwm_apm_stop: the scheduler and the TX channels off, the RX DMA off and idle, no more bus
	 * master, and only then the reset */
	if (grabNic()) {
		wrPrphHeld(SCD_TXFACT, 0);
		for (int ch = 0; ch < FH_TCSR_CHNL_NUM; ch++) {
			wr(FH_TCSR_CHNL_TX_CONFIG_REG(ch), 0);
			poll(FH_TSSR_TX_STATUS_REG, FH_TSSR_TX_STATUS_REG_MSK_CHNL_IDLE(ch),
			    FH_TSSR_TX_STATUS_REG_MSK_CHNL_IDLE(ch), 4000);
		}
		stopRxDma();
	}
	releaseNic();
	stopMaster();
	wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~CSR_GP_CNTRL_REG_FLAG_INIT_DONE);
	swReset();
}

void IwlGen1Backend::transStop()
{
	if (!regs)
		return;
	if (f8000)
		stopCard8000();
	else
		stopCard9000();
	anaPCIQuiet(pci);
	quotaOn = false;
	lastPhy.valid = 0;
	alive = false;
	dataQueueOn = false;
	IOSimpleLockLock(txLock);
	dataQueue = -1;
	dataWrite = dataRead = 0;
	txClosed = true;
	tableRate = kNoRate;
	IOSimpleLockUnlock(txLock);
}

/* iwm_post_alive: the scheduler's state in SRAM cleared, the byte-count table, the command queue, the DMA channels */
bool IwlGen1Backend::postAlive()
{
	scdBase = aliveScd ? aliveScd : rdPrph(SCD_SRAM_BASE_ADDR);
	writeSram(scdBase + SCD_CONTEXT_MEM_LOWER_BOUND, nullptr,
	    (SCD_TRANS_TBL_MEM_UPPER_BOUND - SCD_CONTEXT_MEM_LOWER_BOUND) / 4);
	wrPrph(SCD_DRAM_BASE_ADDR, (uint32_t)(scdBc.pa >> 10));
	if (f8000)
		wrPrph(SCD_CHAINEXT_EN, 0);             /* iwm_post_alive */
	enableCmdQueue();
	wrPrph(SCD_TXFACT, 0xff);
	if (!grabNic())
		return false;
	for (int ch = 0; ch < FH_TCSR_CHNL_NUM; ch++)
		wr(FH_TCSR_CHNL_TX_CONFIG_REG(ch), FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_ENABLE |
		    FH_TCSR_TX_CONFIG_REG_VAL_DMA_CREDIT_ENABLE);
	setBit(FH_TX_CHICKEN_BITS_REG, FH_TX_CHICKEN_BITS_SCD_AUTO_RETRY_EN);
	releaseNic();
	if (f7000)                                      /* the link may use L1 again */
		setPrph(APMG_PCIDEV_STT_REG, 0, APMG_PCIDEV_STT_VAL_L1_ACT_DIS);
	return true;
}

/* iwm_enable_ac_txq for the command queue: the driver programs the scheduler for it directly */
void IwlGen1Backend::enableCmdQueue()
{
	const uint32_t q = IWL_MVM_DQA_CMD_QUEUE;

	wr(HBUS_TARG_WRPTR, q << 8);
	wrPrph(SCD_QUEUE_STATUS_BITS(q), 0u << SCD_QUEUE_STTS_REG_POS_ACTIVE | 1u << SCD_QUEUE_STTS_REG_POS_SCD_ACT_EN);
	wrPrph(SCD_AGGR_SEL, rdPrph(SCD_AGGR_SEL) & ~(1u << q));
	wrPrph(SCD_QUEUE_RDPTR(q), 0);
	uint32_t ctx[2] = { 0, SCD_QUEUE_CTX_REG2(IWL_FRAME_LIMIT, IWL_FRAME_LIMIT) };
	writeSram(scdBase + SCD_CONTEXT_QUEUE_OFFSET(q), ctx, 2);
	wrPrph(SCD_QUEUE_STATUS_BITS(q), 1u << SCD_QUEUE_STTS_REG_POS_ACTIVE |
	    (uint32_t)IWL_MVM_TX_FIFO_CMD << SCD_QUEUE_STTS_REG_POS_TXF | 1u << SCD_QUEUE_STTS_REG_POS_WSL |
	    SCD_QUEUE_STTS_REG_MSK);
	wrPrph(SCD_EN_CTRL, rdPrph(SCD_EN_CTRL) | 1u << q);
}

/* iwm_enable_txq: the queue's first index by the write pointer register, the rest by the firmware */
int IwlGen1Backend::enableQueue(uint8_t q, uint8_t sta, uint8_t tid, uint8_t fifo)
{
	wr(HBUS_TARG_WRPTR, (uint32_t)q << 8);
	iwl_scd_txq_cfg_cmd c;
	bzero(&c, sizeof c);
	c.sta_id = sta;
	c.tid = tid;
	c.scd_queue = q;
	c.action = 1;
	c.tx_fifo = fifo;
	c.window = IWL_FRAME_LIMIT;
	return sendCmd(SCD_QUEUE_CFG, 0, &c, sizeof c);
}

/* iwm_update_sched: what the scheduler reads to plan a frame: its length with CRC and delimiter (and the MIC), in
 * 4-byte units on this family, and the station */
void IwlGen1Backend::bcEntry(uint32_t q, uint32_t idx, uint8_t sta, uint32_t len)
{
	bcPut(q, idx, iwl_gen1_bc_entry(len, sta));
}

/* the first 64 entries are there twice: the scheduler reads ahead over the ring's end */
void IwlGen1Backend::bcPut(uint32_t q, uint32_t idx, uint16_t v)
{
	uint16_t *t = (uint16_t *)scdBc.va + q * TFD_QUEUE_BC_SIZE;
	t[idx] = v;
	if (idx < TFD_QUEUE_SIZE_BC_DUP)
		t[TFD_QUEUE_SIZE_MAX + idx] = v;
}

void IwlGen1Backend::putTfd(DmaBlock &ring, uint32_t idx, uint64_t pa, uint32_t len)
{
	iwl_tfd *t = (iwl_tfd *)ring.va + idx;
	bzero(t, sizeof *t);
	uint32_t first = len < IWL_FIRST_TB_SIZE ? len : IWL_FIRST_TB_SIZE;
	t->tbs[0].lo = (uint32_t)pa;
	t->tbs[0].hi_n_len = (uint16_t)(((pa >> 32) & 0xf) | first << 4);
	t->num_tbs = 1;
	if (len > first) {
		t->tbs[1].lo = (uint32_t)(pa + first);
		t->tbs[1].hi_n_len = (uint16_t)((((pa + first) >> 32) & 0xf) | (len - first) << 4);
		t->num_tbs = 2;
	}
}

/* one host command on queue 0; waits for its answer, as IwlBackend::sendCmd does for the gen2 queue */
int IwlGen1Backend::sendCmd(uint16_t id, uint8_t, const void *data, uint32_t len, void *resp, uint32_t *respLen,
    uint32_t ms)
{
	uint8_t group = id >> 8, cmd = id & 0xff;
	if (group == 0 && cmd != REPLY_ERROR)
		group = LONG_GROUP;                     /* the wide header is used for every command (API bit 14) */
	const uint32_t hdr = sizeof(iwl_cmd_header_wide);
	if (hdr + len > kCmdBufSize)
		return kWiFiErrInval;
	if (fwDead || givesUp())
		return kWiFiErrIO;
	IOLockLock(cmdLock);
	uint32_t idx = cmdWrite & (kQueueSize - 1);
	uint32_t slot = idx & (kCmdQueueSize - 1);      /* one command at a time: a slot is free again after 32 */
	uint16_t seq = QUEUE_TO_SEQ(IWL_MVM_DQA_CMD_QUEUE) | INDEX_TO_SEQ(idx);
	uint8_t *buf = cmdBuf.va + (size_t)slot * kCmdBufSize;
	iwl_cmd_header_wide *h = (iwl_cmd_header_wide *)buf;
	h->cmd = cmd; h->group_id = group; h->sequence = seq; h->length = (uint16_t)len; h->reserved = 0; h->version = 0;
	if (len)
		memcpy(buf + hdr, data, len);
	putTfd(cmdRing, idx, cmdBuf.pa + (uint64_t)slot * kCmdBufSize, hdr + len);
	bcEntry(IWL_MVM_DQA_CMD_QUEUE, idx, 0, 0);

	/* iwm_send_cmd, apmg_wake_up_wa: the 7000 family may sleep over a command unless it is held awake until it answered */
	if (f7000 && !grabNic()) {
		IOLockUnlock(cmdLock);
		LOG("command %02x.%02x not sent: the card doesn't wake up", group, cmd);
		fwFailed("no access to the NIC");
		return kWiFiErrIO;
	}
	IOLockLock(evLock);
	events &= ~EV_CMD_DONE;
	cmdWaitSeq = seq;
	cmdWaiting = true;
	cmdRespLen = 0;
	IOLockUnlock(evLock);
	cmdWrite++;
	__sync_synchronize();
	wr(HBUS_TARG_WRPTR, (uint32_t)IWL_MVM_DQA_CMD_QUEUE << 8 | (cmdWrite & (kQueueSize - 1)));

	int ret = kWiFiOK;
	uint32_t got = waitEvents(EV_CMD_DONE, ms);
	if (f7000)
		releaseNic();
	if (!(got & EV_CMD_DONE)) {
		bool cut = givesUp();
		if (!cut)
			LOG("command %02x.%02x (seq 0x%04x) %s", group, cmd, seq, fwDead ? "lost: the firmware is gone" : "timed out");
		ret = fwDead || cut ? kWiFiErrIO : kWiFiErrTimeout;
		if (!fwDead && !cut)
			fwFailed("command timeout");
	} else if (resp && respLen) {
		uint32_t n = cmdRespLen < *respLen ? cmdRespLen : *respLen;
		memcpy(resp, cmdResp, n);
		*respLen = n;
	} else if (cmdRespLen >= 4 && !resp) {
		uint32_t st = le32(cmdResp);
		/* ADD_STA and ADD_STA_KEY answer 1 for success; the others 0, or nothing that says */
		bool sta = cmd == ADD_STA || cmd == ADD_STA_KEY;
		if (sta && group == LONG_GROUP && (st & 0xff) != ADD_STA_SUCCESS) {
			LOG("command %02x.%02x refused: status 0x%x", group, cmd, st);
			ret = kWiFiErrIO;
		} else if (!sta && st != 0 && cmd != SCD_QUEUE_CFG && cmd != TIME_EVENT_CMD) {
			LOG("command %02x.%02x: status 0x%x", group, cmd, st);
			if (id == WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC))
				ret = kWiFiErrIO;
		}
	}
	IOLockLock(evLock);
	cmdWaiting = false;
	IOLockUnlock(evLock);
	IOLockUnlock(cmdLock);
	return ret;
}

/* ---- packets from the firmware that this generation adds --------------------------------------------------- */

void IwlGen1Backend::handlePacket(const uint8_t *pkt, uint32_t len)
{
	if (len >= 4 && (le16(pkt + 2) & SEQ_RX_FRAME)) {
		const uint8_t *p = pkt + 4;
		uint32_t n = len - 4;
		switch (WIDE_ID(pkt[1], pkt[0])) {
		case WIDE_ID(LEGACY_GROUP, REPLY_RX_PHY_CMD):
			if (f8000) {
				anx_rx_legacy_take_phy(&lastPhy, p, n);
				return;
			}
			break;
		case WIDE_ID(LEGACY_GROUP, REPLY_RX_MPDU_CMD):
			if (f8000) {
				rxLegacy(p, n);
				return;
			}
			break;
		case WIDE_ID(LEGACY_GROUP, SCAN_OFFLOAD_COMPLETE):
			if (f7000 && n >= 12)
				post(EV_SCAN_DONE);     /* status 1: all channels, 2: stopped */
			return;
		case WIDE_ID(LEGACY_GROUP, UCODE_ALIVE_NTFY):
			if (f7000) {
				alive7000(p, n);
				return;
			}
			/* version 3: one LMAC (48 bytes from byte 4), then the UMAC's versions and error table */
			IwlBackend::handlePacket(pkt, len);
			umacErrTable = n >= 64 ? le32(p + 60) : 0;
			return;
		case WIDE_ID(LEGACY_GROUP, CALIB_RES_NOTIF_PHY_DB): {
			if (n < sizeof(iwl_phy_db_hdr))
				return;
			uint16_t type = le16(p), size = le16(p + 2), chg = 0;
			if (!size || size > n - 4)
				return;
			if ((type == IWL_PHY_DB_CALIB_CHG_PAPD || type == IWL_PHY_DB_CALIB_CHG_TXP) && size >= 2)
				chg = le16(p + 4);      /* the channel group these results are for */
			unsigned i;
			for (i = 0; i < nPhyDb; i++)
				if (phyDb[i].type == type && phyDb[i].chg == chg)
					break;
			if (i == kMaxPhyDb)
				return;
			uint8_t *d = (uint8_t *)IOMalloc(size);
			if (!d)
				return;
			memcpy(d, p + 4, size);
			if (i < nPhyDb)
				IOFree(phyDb[i].data, phyDb[i].len);
			else
				nPhyDb++;
			phyDb[i] = { type, chg, size, d };
			return;
		}
		case WIDE_ID(LEGACY_GROUP, TIME_EVENT_NOTIFICATION):
			if (n >= sizeof(iwl_time_event_notif)) {
				const iwl_time_event_notif *t = (const iwl_time_event_notif *)p;
				if ((t->action & TE_V2_NOTIF_HOST_EVENT_START) && t->status)
					post(EV_SESSION_START);
				if ((t->action & TE_V2_NOTIF_HOST_EVENT_END) && t->unique_id == teUid)
					sessionOn = false;
			}
			return;
		}
	}
	if (len >= 4 && pkt[0] == TX_CMD && pkt[1] == 0)
		txRespSeq = le16(pkt + 2);              /* names the ring entry, for handleTxResp */
	IwlBackend::handlePacket(pkt, len);
}

void IwlGen1Backend::handleTxResp(const uint8_t *p, uint32_t len)
{
	if (len < TX_RESP_V3_SSN_OFF + 4)
		return;
	uint16_t status = le16(p + TX_RESP_V3_STATUS_OFF);
	uint32_t ssn = le32(p + TX_RESP_V3_SSN_OFF);
	uint16_t st = status & TX_STATUS_MSK;
	bool sent = st == TX_STATUS_SUCCESS || st == TX_STATUS_DIRECT_DONE;
	bool lost = st == TX_STATUS_FAIL_SHORT_LIMIT || st == TX_STATUS_FAIL_LONG_LIMIT;
	uint8_t slot = txRespSeq & (kQueueSize - 1);
	IOSimpleLockLock(txLock);
	txProgressMs = nowMs();
	/* frames of an earlier rate say nothing about this one, nor do flushed ones */
	if (slotRate[slot] != kNoRate && slotRate[slot] == amrr.rate && (sent || lost))
		anx_amrr_tx_done(&amrr, p[TX_RESP_V3_FAILURE_FRAME_OFF] > 0, lost);
	slotRate[slot] = kNoRate;
	/* take the byte-count entries of the frames that are done back (iwm_reset_sched), so that the scheduler never
	 * plans with an old one. An index outside what is queued is not believed. */
	uint32_t to = ssn & (kQueueSize - 1), was = txWaiting();
	if (((to - dataRead) & (kQueueSize - 1)) <= ((dataWrite - dataRead) & (kQueueSize - 1)))
		for (; dataRead != to; dataRead = (dataRead + 1) & (kQueueSize - 1))
			bcPut(kDataQueueId, dataRead, (uint16_t)(1 | kStaId << 12));
	anx_tx_meter_done(&txMeter, was - txWaiting(), txWaiting(), txProgressMs);
	bool wake = txFull;
	txFull = false;
	IOSimpleLockUnlock(txLock);
	if (wake)
		client->wifiTxSpace();
	if (!sent)
		stats.txErrors++;
}

/* ---- TX ------------------------------------------------------------------------------------------------------- */

/* iwm_tx: the TX command carries the station, the rate (or "use the link quality table") and, for an encrypted
 * frame, the key; the CCMP header is ours (the device encrypts and adds the MIC) */
int IwlGen1Backend::sendFrame(const uint8_t *hdr, uint32_t hdrLen, const uint8_t *body, uint32_t bodyLen,
    bool encrypt, bool mgmt, bool tlcRate)
{
	if (dataQueue < 0)
		return kWiFiErrNotUp;
	uint32_t pad = (hdrLen & 3) ? 2 : 0, ccmp = encrypt ? 8 : 0;
	const bool data = (hdr[0] & 0x0c) == 0x08;      /* EAPOL comes as "mgmt" for its rate, but is data */
	uint32_t total = 4 + sizeof(iwl_tx_cmd_v6) + hdrLen + pad + ccmp + bodyLen;
	if (total > kTxBufSize)
		return kWiFiErrInval;
	IOSimpleLockLock(txLock);
	if (txClosed && !mgmt) {                        /* the link is being taken down */
		IOSimpleLockUnlock(txLock);
		return kWiFiErrNotUp;
	}
	if (noRoom(!mgmt && tlcRate)) {
		IOSimpleLockUnlock(txLock);
		return kWiFiErrBusy;
	}
	uint32_t idx = dataWrite & (kQueueSize - 1);
	uint8_t *b = dataBuf.va + (size_t)idx * kTxBufSize;
	uint64_t pa = dataBuf.pa + (uint64_t)idx * kTxBufSize;
	iwl_cmd_header *h = (iwl_cmd_header *)b;
	h->cmd = TX_CMD;
	h->group_id = 0;
	h->sequence = QUEUE_TO_SEQ(kDataQueueId) | INDEX_TO_SEQ(idx);
	iwl_tx_cmd_v6 *tc = (iwl_tx_cmd_v6 *)(b + 4);
	bzero(tc, sizeof *tc);
	tc->len = (uint16_t)(hdrLen + ccmp + bodyLen);
	tc->offload_assist = pad ? (1u << TX_CMD_OFFLD_PAD) : 0;
	tlcRate = tlcRate && tlcSet && !mgmt;
	tc->tx_flags = TX_CMD_FLG_SEQ_CTL /* no QoS: the firmware numbers it */ | TX_CMD_FLG_BT_DIS |
	    ((hdr[4] & 1) ? 0 : TX_CMD_FLG_ACK) | (pad ? TX_CMD_FLG_MH_PAD : 0) | (tlcRate ? TX_CMD_FLG_STA_RATE : 0) |
	    (data && bssTold.erpProtect ? TX_CMD_FLG_PROT_REQUIRE : 0);
	slotRate[idx] = tlcRate ? tableRate : (uint8_t)kNoRate;
	if (!tlcRate)                                   /* the lowest basic rate: every station of the network hears it */
		tc->rate_n_flags = rateFlags(lowestRate());
	tc->sta_id = kStaId;
	tc->tid_tspec = data ? kTidNonQos : IWL_MAX_TID_COUNT;
	tc->life_time = TX_CMD_LIFE_TIME_INFINITE;
	tc->rts_retry_limit = IWL_RTS_DFAULT_RETRY_LIMIT;
	tc->data_retry_limit = data ? IWL_DEFAULT_TX_RETRY : IWL_MGMT_DFAULT_RETRY_LIMIT;
	tc->pm_frame_timeout = data ? 0 : (hdr[0] & 0xf0) == 0 ? 3 : 2;
	/* the device writes its retry counts into the command's scratch word in host memory */
	uint64_t scratch = pa + 4 + __builtin_offsetof(iwl_tx_cmd_v6, scratch);
	tc->dram_lsb_ptr = (uint32_t)scratch;
	tc->dram_msb_ptr = (uint8_t)(scratch >> 32);
	uint8_t *mh = b + 4 + sizeof *tc;
	memcpy(mh, hdr, hdrLen);
	/* TX_CMD_FLG_SEQ_CTL has the firmware number the frame, but the field's low four bits are the fragment number: with
	 * anything but 0 there the access point acknowledges the frame and waits for the other pieces for ever */
	wle16(mh + 22, 0);
	uint8_t *f = mh + hdrLen;
	if (pad) { f[0] = 0; f[1] = 0; f += pad; }
	if (encrypt) {
		uint64_t pn = ++txPn;
		mh[1] |= 0x40;                          /* protected */
		f[0] = pn; f[1] = pn >> 8; f[2] = 0; f[3] = 0x20 /* extended IV, key 0 */;
		f[4] = pn >> 16; f[5] = pn >> 24; f[6] = pn >> 32; f[7] = pn >> 40;
		f += 8;
		tc->sec_ctl = TX_CMD_SEC_CCM;
		memcpy(tc->key, txKey, 16);
	}
	memcpy(f, body, bodyLen);

	putTfd(dataRing, idx, pa, total);
	bcEntry(kDataQueueId, idx, kStaId, tc->len + (encrypt ? 8 /* MIC */ : 0));
	if (!txPending())
		anx_tx_meter_begin(&txMeter, txProgressMs = nowMs());   /* the watchdog counts from here as well */
	dataWrite++;
	__sync_synchronize();
	wr(HBUS_TARG_WRPTR, (uint32_t)kDataQueueId << 8 | (dataWrite & (kQueueSize - 1)));
	IOSimpleLockUnlock(txLock);
	return kWiFiOK;
}

/* ---- firmware operation ---------------------------------------------------------------------------------------- */

int IwlGen1Backend::waitAlive(const char *what)
{
	if (waitEvents(EV_ALIVE | EV_FW_ERROR, 2000) & EV_ALIVE)
		return kWiFiOK;
	if (f7000) {                                    /* no secure boot, no registers of it */
		LOG("no ALIVE from the %s image (GP_CNTRL 0x%08x)", what, rd(CSR_GP_CNTRL));
		return kWiFiErrIO;
	}
	LOG("no ALIVE from the %s image (GP_CNTRL 0x%08x, secure boot CPU1 0x%x CPU2 0x%x)", what, rd(CSR_GP_CNTRL),
	    rdPrph(SB_CPU_1_STATUS), rdPrph(SB_CPU_2_STATUS));
	return kWiFiErrIO;
}

/* one NVM section in pieces, until the firmware gives less than was asked */
int IwlGen1Backend::nvmSection(uint16_t sec, uint8_t *out, uint32_t max)
{
	uint32_t got = 0;
	uint8_t r[sizeof(iwl_nvm_access_resp) + kNvmChunk];
	while (got < max) {
		iwl_nvm_access_cmd c = { NVM_READ_OPCODE, 0, sec, (uint16_t)got, kNvmChunk };
		uint32_t n = sizeof r;
		int e = sendCmd(NVM_ACCESS_CMD, 0, &c, sizeof c, r, &n);
		if (e)
			return e;
		const iwl_nvm_access_resp *a = (const iwl_nvm_access_resp *)r;
		if (n < sizeof *a || a->status != READ_NVM_CHUNK_SUCCEED || a->offset != got)
			break;                          /* no such section, or its end at a multiple of the piece */
		uint32_t len = a->length < n - sizeof *a ? a->length : n - sizeof *a;
		if (got + len > max)
			len = max - got;
		memcpy(out + got, r + sizeof *a, len);
		got += len;
		if (a->length < kNvmChunk || !len)      /* (a length without data behind it would ask for ever) */
			break;
	}
	return (int)got;
}

/* the address: the CSR strap, else the OTP's (iwl_set_hw_address_from_csr); on cards that have neither there, the NVM's MAC
 * override section, else the WFMP registers (iwm_set_hw_address_8000) */
bool IwlGen1Backend::findMac(const uint8_t *mo, int nMo)
{
	uint8_t m[6];
	/* the strap and OTP registers are the 9000 family's; the 8000 family has something else there */
	bool sure = !f8000 && (macFrom(CSR_MAC_ADDR0_STRAP, CSR_MAC_ADDR1_STRAP, m) || macFrom(CSR_MAC_ADDR0_OTP, CSR_MAC_ADDR1_OTP, m));
	if (!sure && nMo >= 2 * MAC_ADDRESS_OVERRIDE_EXT_NVM + 6) {
		memcpy(m, mo + 2 * MAC_ADDRESS_OVERRIDE_EXT_NVM, 6);
		sure = macOk(m);
	}
	if (!sure) {
		uint32_t a0 = rdPrph(WFMP_MAC_ADDR_0), a1 = rdPrph(WFMP_MAC_ADDR_1);
		m[0] = a0 >> 24; m[1] = a0 >> 16; m[2] = a0 >> 8; m[3] = a0; m[4] = a1 >> 8; m[5] = a1;
		sure = macOk(m);
	}
	if (!sure && !macRead)
		return false;
	keepMac(sure ? m : permMac, sure);
	return true;
}

/* iwm_nvm_init + iwm_parse_nvm_data: antennas, channels, whether the firmware wants a country (LAR), the address */
int IwlGen1Backend::readNvm()
{
	if (f7000)
		return readNvm7000();
	uint8_t sku[64], sw[64], mo[16];
	uint32_t regMax = 2 * (NVM_LAR_OFFSET + 1);
	uint8_t *reg = (uint8_t *)IOMalloc(regMax);
	if (!reg)
		return kWiFiErrNoMem;
	bzero(reg, regMax);
	int nSku = nvmSection(NVM_SECTION_TYPE_PHY_SKU, sku, sizeof sku);
	int nSw = nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw);
	int nReg = nvmSection(NVM_SECTION_TYPE_REGULATORY, reg, regMax);
	int nMo = nvmSection(NVM_SECTION_TYPE_MAC_OVERRIDE, mo, sizeof mo);
	uint32_t version = nSw >= 4 ? le32(sw + 2 * NVM_VERSION_EXT_NVM) : 0;
	uint32_t radio = nSku >= 4 ? le32(sku + 2 * RADIO_CFG_FAMILY_EXT_NVM) : 0;
	uint32_t skuCaps = nSku >= 8 ? le32(sku + 4) : 0;
	validTx = EXT_NVM_RF_CFG_TX_ANT_MSK(radio) & FW_PHY_CFG_TX_CHAIN(fw.phy_sku);
	validRx = EXT_NVM_RF_CFG_RX_ANT_MSK(radio) & FW_PHY_CFG_RX_CHAIN(fw.phy_sku);
	if (!validTx) validTx = 1;
	if (!validRx) validRx = 1;
	nChan = 0;
	uint32_t flags[IWL_NVM_NUM_CHANNELS_EXT] = {}, n = 0;
	for (; n < IWL_NVM_NUM_CHANNELS_EXT && 2 * (NVM_CHANNELS_EXTENDED + n + 1) <= (uint32_t)(nReg > 0 ? nReg : 0); n++)
		flags[n] = le16(reg + 2 * (NVM_CHANNELS_EXTENDED + n));
	skuFlags = skuCaps;
	setChannelMap(flags, n);                        /* (the same order; it leaves out the bands the SKU has not) */
	keepChannelMap();
	for (uint8_t ch : nvmChannels)
		if (n && channelOk(ch))
			chan[nChan++] = ch;
	uint32_t larOff = version < 0xe39 ? NVM_LAR_OFFSET_OLD : NVM_LAR_OFFSET;
	lar = nReg >= (int)(2 * (larOff + 1)) && (le16(reg + 2 * larOff) & NVM_LAR_ENABLED);
	IOFree(reg, regMax);
	if (!nChan) {
		LOG("the NVM lists no channels (regulatory section: %d bytes)", nReg);
		return kWiFiErrIO;
	}

	if (!findMac(mo, nMo)) {
		LOG("no MAC address in the NVM");
		return kWiFiErrIO;
	}
	LOG("NVM version 0x%04x, SKU 0x%x, tx/rx antennas 0x%x/0x%x, %u channels, LAR %s, MAC %02x:%02x:%02x:%02x:%02x:%02x",
	    version, skuCaps, validTx, validRx, nChan, lar ? "on" : "off", mac[0], mac[1], mac[2], mac[3], mac[4],
	    mac[5]);
	return kWiFiOK;
}

/* iwm_save_fw_paging + iwm_send_paging_cmd: the runtime image's paged part stays in host memory, the firmware
 * fetches pages from there (and writes some back, so it is filled again at each boot) */
int IwlGen1Backend::initPaging()
{
	if (!pagingSize || fw.n_paging < 2)
		return kWiFiOK;
	uint32_t pages = pagingSize / FW_PAGING_SIZE;
	nPagingBlocks = (pages - 1) / NUM_OF_PAGE_PER_GROUP + 1;
	pagesInLast = pages - NUM_OF_PAGE_PER_GROUP * (nPagingBlocks - 1);
	const iwl_fw_section *css = &fw.rt[fw.n_lmac + fw.n_umac], *img = css + 1;
	if (nPagingBlocks + 1 > NUM_OF_FW_PAGING_BLOCKS || pagingSize > img->len) {
		LOG("firmware paging: %u bytes do not fit", pagingSize);
		return kWiFiErrIO;
	}
	for (uint32_t i = 0; i <= nPagingBlocks; i++)
		if (!paging[i].va && !allocDma(paging[i], i ? PAGING_BLOCK_SIZE : FW_PAGING_SIZE))
			return kWiFiErrNoMem;
	bzero(paging[0].va, FW_PAGING_SIZE);
	memcpy(paging[0].va, css->data, css->len < FW_PAGING_SIZE ? css->len : FW_PAGING_SIZE);
	for (uint32_t i = 0; i < nPagingBlocks; i++) {
		uint32_t n = i + 1 < nPagingBlocks ? (uint32_t)PAGING_BLOCK_SIZE : pagesInLast * FW_PAGING_SIZE;
		memcpy(paging[i + 1].va, img->data + (size_t)i * PAGING_BLOCK_SIZE, n);
	}
	__sync_synchronize();
	iwl_fw_paging_cmd c;
	bzero(&c, sizeof c);
	c.flags = PAGING_CMD_IS_SECURED | PAGING_CMD_IS_ENABLED | pagesInLast << PAGING_CMD_NUM_OF_PAGES_IN_LAST_GRP_POS;
	c.block_size = BLOCK_2_EXP_SIZE;
	c.block_num = nPagingBlocks;
	for (uint32_t i = 0; i <= nPagingBlocks; i++)
		c.device_phy_addr[i] = (uint32_t)(paging[i].pa >> PAGE_2_EXP_SIZE);
	return sendCmd(FW_PAGING_BLOCK_CMD, 0, &c, sizeof c);
}

int IwlGen1Backend::sendPhyCfg(bool init)
{
	iwl_phy_cfg_cmd_v1 c;
	/* the Gemini Lake CNVi (31dc) shares its clock with the chipset (iwl9560_shared_clk_mac_cfg) */
	c.phy_cfg = fw.phy_sku | (dev->device == 0x31dc ? FW_PHY_CFG_SHARED_CLK : 0);
	c.flow_trigger = calibFlow[init];
	c.event_trigger = calibEvent[init];
	return sendCmd(PHY_CONFIGURATION_CMD, 0, &c, sizeof c);
}

int IwlGen1Backend::sendPhyDb()
{
	uint8_t *c = (uint8_t *)IOMalloc(kCmdBufSize);
	if (!c)
		return kWiFiErrNoMem;
	int r = kWiFiOK;
	for (unsigned i = 0; i < nPhyDb && !r; i++) {
		if (phyDb[i].len + sizeof(iwl_phy_db_hdr) > kCmdBufSize - sizeof(iwl_cmd_header_wide)) {
			LOG("PHY calibration result of %u bytes left out", phyDb[i].len);
			continue;
		}
		iwl_phy_db_hdr h = { phyDb[i].type, phyDb[i].len };
		memcpy(c, &h, sizeof h);
		memcpy(c + sizeof h, phyDb[i].data, phyDb[i].len);
		r = sendCmd(PHY_DB_CMD, 0, c, sizeof h + phyDb[i].len);
	}
	IOFree(c, kCmdBufSize);
	return r;
}

/* iwm_sf_config: how long the device holds received frames back to hand them over together */
int IwlGen1Backend::smartFifo(uint32_t state, uint32_t watermark)
{
	static const uint32_t on[SF_NUM_SCENARIO][2] = { { 2016, 320 }, { 2016, 320 }, { 10016, 2016 }, { 2016, 320 },
	    { 2016, 320 } }, def[SF_NUM_SCENARIO][2] = { { 400, 160 }, { 400, 160 }, { 400, 160 }, { 400, 160 }, { 400, 160 } };
	iwl_sf_cfg_cmd c;
	bzero(&c, sizeof c);
	c.state = state;
	c.watermark[0] = SF_W_MARK_SCAN;
	c.watermark[1] = watermark;
	for (int i = 0; i < SF_NUM_SCENARIO; i++)
		for (int j = 0; j < 2; j++) {
			c.long_delay_timeouts[i][j] = SF_LONG_DELAY_AGING_TIMER;
			c.full_on_timeouts[i][j] = state == SF_FULL_ON ? on[i][j] : def[i][j];
		}
	return sendCmd(REPLY_SF_CFG_CMD, 0, &c, sizeof c);
}

/* iwm_init_hw after the runtime image is up */
int IwlGen1Backend::setupRuntime()
{
	int r;
	iwl_tx_ant_cfg_cmd ant = { validTx };
	if ((r = sendCmd(TX_ANT_CONFIGURATION_CMD, 0, &ant, sizeof ant)) || (r = sendPhyDb()) || (r = sendPhyCfg(false)))
		return r;

	iwl_bt_coex_cmd bt = { BT_COEX_WIFI, 1u << 4 /* BT_COEX_HIGH_BAND_RET */ };
	iwl_soc_configuration_cmd soc = { dev->integrated ? 0u : SOC_CONFIG_CMD_FLAGS_DISCRETE, dev->xtal_latency };
	iwl_dqa_enable_cmd dqa = { IWL_MVM_DQA_CMD_QUEUE };
	iwl_device_power_cmd pw = { 0, 0 };
	iwl_temp_report_ths_cmd tt;
	bzero(&tt, sizeof tt);
	iwl_beacon_filter_cmd bf;                       /* version 3 ends before the absolute thresholds */
	bzero(&bf, sizeof bf);

	/* the station scans go out from (iwm_add_aux_sta), on its own queue */
	if ((r = sendCmd(WIDE_ID(DATA_PATH_GROUP, DQA_ENABLE_CMD), 0, &dqa, sizeof dqa)) ||
	    (r = enableQueue(IWL_MVM_DQA_AUX_QUEUE, IWL_MVM_AUX_STA_ID, IWL_MAX_TID_COUNT, IWL_MVM_TX_FIFO_MCAST)))
		return r;
	iwl_mvm_add_sta_cmd aux;
	bzero(&aux, sizeof aux);
	aux.sta_id = IWL_MVM_AUX_STA_ID;
	aux.station_type = IWL_STA_AUX_ACTIVITY;
	aux.mac_id_n_color = MAC_INDEX_AUX;
	aux.tfd_queue_msk = 1u << IWL_MVM_DQA_AUX_QUEUE;
	aux.tid_disable_tx = 0xffff;
	if ((r = addSta(aux)))
		return r;

	struct { const char *what; uint16_t id; const void *d; uint32_t n; } setup[] = {
		{ "BT coex", BT_CONFIG, &bt, sizeof bt },
		{ "SoC config", WIDE_ID(SYSTEM_GROUP, SOC_CONFIGURATION_CMD), &soc, sizeof soc },
		{ "smart FIFO", 0, nullptr, 0 },
		{ "temperature thresholds", WIDE_ID(PHY_OPS_GROUP, TEMP_REPORTING_THRESHOLDS_CMD), &tt, sizeof tt },
		{ "device power", DEVICE_POWER_CMD, &pw, sizeof pw },
		{ "beacon filter", REPLY_BEACON_FILTERING_CMD, &bf,
		  __builtin_offsetof(iwl_beacon_filter_cmd, bf_threshold_absolute_low) },
	};
	int bad = 0;
	for (auto &c : setup) {
		/* iwm_init_hw sends these two only to a firmware that says it takes them */
		if (f8000 && ((c.id == WIDE_ID(SYSTEM_GROUP, SOC_CONFIGURATION_CMD) && !capa(CAPA_SOC_LATENCY_SUPPORT)) ||
		    (c.id == WIDE_ID(PHY_OPS_GROUP, TEMP_REPORTING_THRESHOLDS_CMD) && !capa(IWL_UCODE_TLV_CAPA_CT_KILL_BY_FW))))
			continue;
		int e = c.d ? sendCmd(c.id, 0, c.d, c.n) : smartFifo(SF_INIT_OFF, SF_W_MARK_MIMO2);
		if (e) {
			LOG("%s refused by the firmware (%d): continuing", c.what, e);
			bad++;
		}
	}

	if (lar)
		askCountry();

	if (f7000) {
		uint32_t backoff = 0;                   /* iwm_tt_tx_backoff: not hot */
		if (sendCmd(REPLY_THERMAL_MNG_BACKOFF, 0, &backoff, sizeof backoff))
			bad++;
	}

	/* iwm_config_umac_scan: what scans may use */
	iwl_scan_config_v1 sc;
	bzero(&sc, sizeof sc);
	sc.flags = SCAN_CONFIG_FLAG_ACTIVATE | SCAN_CONFIG_FLAG_ALLOW_CHUB_REQS | SCAN_CONFIG_FLAG_SET_TX_CHAINS |
	    SCAN_CONFIG_FLAG_SET_RX_CHAINS | SCAN_CONFIG_FLAG_SET_AUX_STA_ID | SCAN_CONFIG_FLAG_SET_ALL_TIMES |
	    SCAN_CONFIG_FLAG_SET_LEGACY_RATES | SCAN_CONFIG_FLAG_SET_MAC_ADDR | SCAN_CONFIG_FLAG_SET_CHANNEL_FLAGS |
	    SCAN_CONFIG_FLAG_CLEAR_FRAGMENTED | SCAN_CONFIG_N_CHANNELS(nChan);
	sc.tx_chains = validTx;
	sc.rx_chains = validRx;
	sc.legacy_rates = SCAN_CONFIG_ALL_LEGACY_RATES | SCAN_CONFIG_SUPPORTED_RATE(SCAN_CONFIG_ALL_LEGACY_RATES);
	sc.dwell_active = 10;
	sc.dwell_passive = 110;
	sc.dwell_fragmented = 44;
	sc.dwell_extended = 90;
	memcpy(sc.mac_addr, mac, 6);
	sc.bcast_sta_id = IWL_MVM_AUX_STA_ID;
	memcpy(sc.channel_array, chan, nChan);
	if (!f7000 && sendCmd(WIDE_ID(LONG_GROUP, SCAN_CFG_CMD), 0, &sc, sizeof sc)) {
		LOG("scan configuration refused");
		bad++;
	}

	/* the one data queue, for the station an association will add (as iwm(4) enables its AC queues here) */
	if ((r = enableQueue(kDataQueueId, kStaId, kTidNonQos, IWL_MVM_TX_FIFO_BE)))
		return r;
	dataQueueOn = true;
	LOG("runtime set-up sent (%d refused)", bad);
	return kWiFiOK;
}

/* MCC_UPDATE_CMD; this firmware answers with version 3 (iwl_mcc_update_resp_v3) */
int IwlGen1Backend::updateCountry(uint16_t mcc, uint8_t source)
{
	iwl_mcc_update_cmd mc;
	bzero(&mc, sizeof mc);
	mc.mcc = mcc;
	mc.source_id = source;
	uint8_t rsp[16 + 4 * 64];
	uint32_t n = sizeof rsp;
	int e = sendCmd(MCC_UPDATE_CMD, 0, &mc, sizeof mc, rsp, &n);
	/* the count is the device's: more than arrived, or none, is no answer */
	uint32_t count = !e && n >= 16 ? le32(rsp + 12) : 0, flags[64] = {};
	if (e || !count || count > (n - 16) / 4 || count > 64) {
		LOG("LAR: country \"%c%c\" failed (%d, %u bytes, %u channels): the card's own channels, scans may stay passive", mcc >> 8,
		    mcc & 0xff, e, n, count);
		ownChannelMap();
		return e ? e : kWiFiErrIO;
	}
	LOG("LAR: regulatory domain \"%c%c\" (status %u, source 0x%x), %u channels", rsp[5], rsp[4], le32(rsp), rsp[7], count);
	if (f7000) {                                    /* the answer has the order of the card's NVM */
		for (uint32_t i = 0; i < sizeof nvmChannels; i++) {
			int at = nvm7000Index(nvmChannels[i]);
			if (at >= 0 && (uint32_t)at < count)
				flags[i] = le32(rsp + 16 + 4 * at);
		}
		count = sizeof nvmChannels;
	} else {
		for (uint32_t i = 0; i < count; i++)
			flags[i] = le32(rsp + 16 + 4 * i);
	}
	setChannelMap(flags, count);
	return kWiFiOK;
}

/* iwm_run_init_mvm_ucode, iwm_init_hw: powerOn() has loaded the INIT image; it reads the NVM and calibrates, then
 * the device starts again with the runtime image and gets the results */
int IwlGen1Backend::fwInit()
{
	int r;
	if ((r = waitAlive("INIT")))
		return r;
	if (!postAlive())
		return kWiFiErrIO;
	if ((r = readNvm()))
		return r;
	if (userMacSet) {
		memcpy(mac, userMac, 6);
		LOG("station address %02x:%02x:%02x:%02x:%02x:%02x (set by the client)", mac[0], mac[1], mac[2], mac[3],
		    mac[4], mac[5]);
	}
	smartFifo(SF_INIT_OFF, SF_W_MARK_MIMO2);
	iwl_tx_ant_cfg_cmd ant = { validTx };
	IOLockLock(evLock);
	events &= ~EV_INIT_COMPLETE;
	IOLockUnlock(evLock);
	if ((r = sendCmd(TX_ANT_CONFIGURATION_CMD, 0, &ant, sizeof ant)) || (r = sendPhyCfg(true)))
		return r;
	if (!(waitEvents(EV_INIT_COMPLETE, 2000) & EV_INIT_COMPLETE)) {
		LOG("the INIT image did not finish its calibration");
		return kWiFiErrIO;
	}
	LOG("INIT image done: %u PHY calibration results", nPhyDb);

	transStop();
	IOLockLock(evLock);
	events &= ~(EV_ALIVE | EV_FW_ERROR);
	IOLockUnlock(evLock);
	bootInit = false;
	bool ok = transInit();
	bootInit = true;                                /* the next power-on starts with the INIT image again */
	if (!ok || (r = waitAlive("runtime")))
		return ok ? r : kWiFiErrIO;
	if (!postAlive() || (r = initPaging()))
		return r ? r : kWiFiErrIO;
	return setupRuntime();
}

/* ---- scan ------------------------------------------------------------------------------------------------------ */

/* the channels to scan: those allowed here, or those of them that were asked for */
unsigned IwlGen1Backend::scanChannels(const WiFiScanRequest &q, iwl_scan_channel_cfg_umac_v1 *out)
{
	unsigned n = 0;
	for (unsigned i = 0; i < nChan && n < IWL_SCAN_V8_MAX_CHANNELS; i++) {
		if (!channelOk(chan[i]))
			continue;                       /* not in this country */
		if (q.nChannels) {
			bool want = false;
			for (int k = 0; k < q.nChannels && k < kWiFiMaxScanChannels; k++)
				want |= q.channels[k] == chan[i];
			if (!want)
				continue;
		}
		iwl_scan_channel_cfg_umac_v1 &c = out[n++];
		c.channel_num = chan[i];
		c.iter_count = 1;
		c.flags = q.passive ? 0 : 1;            /* probe with direct_scan[0] (empty: a broadcast probe) */
	}
	return n;
}

void IwlGen1Backend::scanProbe(iwl_scan_probe_req_v1 &preq)
{
	/* the probe request the firmware sends: our address, then the SSID (which it fills in), then per band the
	 * rates and, on 2.4 GHz, the DS parameter element it sets to the channel */
	uint8_t *t = preq.buf;
	wle16(t, 0x0040);
	memset(t + 4, 0xff, 6);
	memcpy(t + 10, mac, 6);
	memset(t + 16, 0xff, 6);
	uint32_t o = 24;
	t[o++] = 0; t[o++] = 0;
	preq.mac_header.len = (uint16_t)o;
	static const uint8_t r24[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 50, 4, 0x30, 0x48, 0x60, 0x6c,
	    3, 1, 0 };
	static const uint8_t r5[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
	preq.band_data[0].offset = (uint16_t)o;
	preq.band_data[0].len = sizeof r24;
	memcpy(t + o, r24, sizeof r24);
	o += sizeof r24;
	preq.band_data[1].offset = (uint16_t)o;
	preq.band_data[1].len = sizeof r5;
	memcpy(t + o, r5, sizeof r5);
}

/* iwm_umac_scan with SCAN_REQ_UMAC version 8 (adaptive dwell v2) */
int IwlGen1Backend::doScan(const WiFiScanRequest &q)
{
	if (current_thread() != ctlThread) {
		if (!scanThreadWarned) {
			scanThreadWarned = true;
			LOG("BUG: scan started off the control thread: refused");
		}
		return kWiFiErrBusy;
	}
	if (f7000)
		return scan7000(q);
	if (f8000)
		return scan8000(q);
	static_assert(sizeof(iwl_scan_req_umac_v8) <= sizeof(iwl_scan_req_umac_v17), "shares scanCmd");
	iwl_scan_req_umac_v8 &s = *(iwl_scan_req_umac_v8 *)&scanCmd;
	uint64_t scanStart = nowMs();
	const bool directed = q.ssidLen && q.ssidLen <= 32;
	bzero(&s, sizeof s);
	scanUid = (scanUid + 1) & 0xff;
	s.uid = scanUid;
	s.ooc_priority = IWL_SCAN_PRIORITY_EXT_6;
	s.general_flags = IWL_UMAC_SCAN_GEN_FLAGS_PASS_ALL | IWL_UMAC_SCAN_GEN_FLAGS_ITER_COMPLETE |
	    IWL_UMAC_SCAN_GEN_FLAGS_ADAPTIVE_DWELL | (q.passive ? IWL_UMAC_SCAN_GEN_FLAGS_PASSIVE : 0) |
	    (directed ? IWL_UMAC_SCAN_GEN_FLAGS_PRE_CONNECT : 0);
	s.general_flags2 = IWL_UMAC_SCAN_GEN_FLAGS2_ALLOW_CHNL_REORDER;
	s.scan_start_mac_id = kMacId;
	s.active_dwell[0] = 10;
	s.passive_dwell[0] = 110;
	s.adwell_default_n_aps = IWL_SCAN_ADWELL_DEFAULT_LB_N_APS;
	s.adwell_default_n_aps_social = IWL_SCAN_ADWELL_DEFAULT_N_APS_SOCIAL;
	s.adwell_max_budget = directed ? IWL_SCAN_ADWELL_MAX_BUDGET_DIRECTED_SCAN : IWL_SCAN_ADWELL_MAX_BUDGET_FULL_SCAN;
	s.scan_priority = IWL_SCAN_PRIORITY_EXT_6;
	if (linkState >= kLinkKeying)                   /* back to our AP's channel between hops (iwm_umac_scan, bgscan) */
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
	int r = sendCmd(WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC), 8, &s, sizeof s);
	if (r) {
		scanning = false;
		return r;
	}
	return finishScan(scanStart);
}

/* ---- join ------------------------------------------------------------------------------------------------------- */

/* iwm_phy_ctxt_cmd: both receive chains for single-stream rates too (iwl_mvm_phy_ctxt_set_rxchain). The context stays
 * from one join to the next, whatever the band: this firmware does not have the capability (BINDING_CDB_SUPPORT) with
 * which a change of band needs a new one. */
int IwlGen1Backend::phyContext(uint32_t action, uint8_t channel)
{
	iwl_phy_context_cmd_v1 phy;
	bzero(&phy, sizeof phy);
	phy.id_and_color = kPhyId;
	phy.action = action;
	phy.ci.channel = channel;
	phy.ci.band = channel <= 14 ? PHY_BAND_24 : PHY_BAND_5;
	phy.ci.width = IWL_PHY_CHANNEL_MODE20;
	phy.ci.ctrl_pos = IWL_PHY_CTRL_POS_ABOVE;
	uint32_t chains = (validRx & 3) == 3 ? 2 : 1;
	phy.rxchain_info = validRx << PHY_RX_CHAIN_VALID_POS | chains << PHY_RX_CHAIN_CNT_POS |
	    chains << PHY_RX_CHAIN_MIMO_CNT_POS;
	phy.txchain_info = validTx;
	int r;
	if (f8000 && !capa(CAPA_ULTRA_HB_CHANNELS)) {   /* iwm_phy_ctxt_cmd: the narrow channel description */
		iwl_phy_context_cmd_8000 p = { phy.id_and_color, action, 0, 0, (uint8_t)phy.ci.band, channel,
		    IWL_PHY_CHANNEL_MODE20, 0 /* control channel below */, phy.txchain_info, phy.rxchain_info, 0, 0 };
		r = sendCmd(PHY_CONTEXT_CMD, 0, &p, sizeof p);
	} else {
		r = sendCmd(PHY_CONTEXT_CMD, 0, &phy, sizeof phy);
	}
	if (!r) {
		phyAdded = true;
		phyChannel = channel;
	}
	return r;
}

/* the access point changed its channel (channelSwitch) */
int IwlGen1Backend::movePhyContext(uint8_t channel)
{
	return phyContext(FW_CTXT_ACTION_MODIFY, channel);
}

int IwlGen1Backend::addContexts(const Bss &b)
{
	int r;
	if ((r = phyContext(phyAdded ? FW_CTXT_ACTION_MODIFY : FW_CTXT_ACTION_ADD, b.r.channel)) ||
	    (r = macContext(macAdded ? FW_CTXT_ACTION_MODIFY : FW_CTXT_ACTION_ADD, false)))
		return r;
	macAdded = true;

	if (!bound) {
		iwl_binding_cmd bc;
		bzero(&bc, sizeof bc);
		bc.id_and_color = kPhyId;
		bc.action = FW_CTXT_ACTION_ADD;
		bc.macs[0] = kMacId;
		bc.macs[1] = bc.macs[2] = FW_CTXT_INVALID;
		bc.phy = kPhyId;
		if ((r = sendCmd(BINDING_CONTEXT_CMD, 0, &bc, IWL_BINDING_CMD_SIZE_V1)))
			return r;
		bound = true;
	}
	return kWiFiOK;
}

int IwlGen1Backend::addStation(bool assoc)
{
	iwl_mvm_add_sta_cmd a;
	bzero(&a, sizeof a);
	a.add_modify = staAdded ? STA_MODE_MODIFY : STA_MODE_ADD;
	a.modify_mask = staAdded ? STA_MODIFY_QUEUES | STA_MODIFY_TID_DISABLE_TX : 0;
	a.mac_id_n_color = kMacId;
	memcpy(a.addr, cur.r.bssid, 6);
	a.sta_id = kStaId;
	a.station_type = IWL_STA_LINK;
	a.station_flags_msk = 3u << 26 | 3u << 28;      /* STA_FLG_FAT_EN_MSK, STA_FLG_MIMO_EN_MSK: 20 MHz, one stream */
	a.assoc_id = assoc ? aid : 0;
	a.tid_disable_tx = 0xffff;                      /* no aggregation */
	a.tfd_queue_msk = 1u << kDataQueueId;
	int r = addSta(a);
	if (!r)
		staAdded = true;
	return r;
}

/* the queue has been on since the runtime image started: a join only takes it into use */
int IwlGen1Backend::addDataQueue()
{
	if (!dataQueueOn)
		return kWiFiErrIO;
	IOSimpleLockLock(txLock);
	dataQueue = kDataQueueId;
	txClosed = false;
	IOSimpleLockUnlock(txLock);
	return kWiFiOK;
}

/* iwm_protect_session: a "time event" keeps the firmware on the channel for authentication and association */
int IwlGen1Backend::protectSession()
{
	iwl_time_event_cmd t;
	bzero(&t, sizeof t);
	t.action = FW_CTXT_ACTION_ADD;
	t.id_and_color = kMacId;
	t.id = TE_BSS_STA_AGGRESSIVE_ASSOC;
	t.max_frags = TE_V2_FRAG_NONE;
	t.max_delay = 500;
	t.interval = 1;
	t.duration = kSessionTu;
	t.repeat = 1;
	t.policy = TE_V2_NOTIF_HOST_EVENT_START | TE_V2_NOTIF_HOST_EVENT_END | TE_V2_START_IMMEDIATELY;
	iwl_time_event_resp r;
	uint32_t n = sizeof r;
	int e = sendCmd(TIME_EVENT_CMD, 0, &t, sizeof t, &r, &n);
	if (e || n < sizeof r) {
		LOG("time event refused (%d, %u bytes)", e, n);
		return e ? e : kWiFiErrIO;
	}
	teUid = r.unique_id;
	return kWiFiOK;
}

/* iwm_unprotect_session */
void IwlGen1Backend::unprotectSession()
{
	if (!sessionOn)
		return;
	iwl_time_event_cmd t;
	bzero(&t, sizeof t);
	t.action = FW_CTXT_ACTION_REMOVE;
	t.id_and_color = kMacId;
	t.id = teUid;
	sendCmd(TIME_EVENT_CMD, 0, &t, sizeof t);
	sessionOn = false;
}

int IwlGen1Backend::installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc)
{
	if (keyThere(pairwise, idx, key, len))
		return kWiFiOK;
	iwl_mvm_add_sta_key_cmd_v1 k;
	bzero(&k, sizeof k);
	k.sta_id = kStaId;
	k.key_offset = pairwise ? 0 : 1 + (idx & 3);
	k.key_flags = STA_KEY_FLG_CCM | STA_KEY_FLG_WEP_KEY_MAP |
	    (((uint16_t)idx << STA_KEY_FLG_KEYID_POS) & STA_KEY_FLG_KEYID_MSK) | (!pairwise ? STA_KEY_MULTICAST : pmf.on ? STA_KEY_MFP : 0);
	memcpy(k.key, key, len > 16 ? 16 : len);
	if (rsc) {
		/* the packet number, most significant byte first (rsc has it the other way around), with a hole at bytes 2
		 * and 3 (iwl_mvm_send_sta_key). Whether the firmware looks at it is not known; this is the order it has
		 * always been given by iwlmvm. Replays are checked here in any case. */
		for (int i = 0; i < 6; i++)
			k.rx_secur_seq_cnt[i < 2 ? i : i + 2] = rsc[5 - i];
	}
	if (pairwise) {
		IOSimpleLockLock(txLock);
		memcpy(txKey, key, 16);
		txPn = 0;
		IOSimpleLockUnlock(txLock);
	}
	IOSimpleLockLock(pnLock);
	if (pairwise)
		anx_ccmp_replay_reset(&rxPtk, 0);
	else
		anx_ccmp_replay_reset(&rxGtk[idx & 3], rsc ? anx_ccmp_pn_le(rsc) : 0);
	if (!pairwise && swGroup)
		softGtk[idx & 3].valid = false;
	IOSimpleLockUnlock(pnLock);
	if (!pairwise && swGroup) {                     /* as iwm(4): the card never gets it, and leaves the frames as they are */
		AES_CTX ctx;
		bool ok = len >= 16 && !AES_Setkey(&ctx, key, 16);
		IOSimpleLockLock(pnLock);
		if (ok) {
			memcpy(&softGtk[idx & 3].ctx, &ctx, sizeof ctx);
			softGtk[idx & 3].valid = true;
		}
		IOSimpleLockUnlock(pnLock);
		LOG("group key %u kept in the driver (%s)", idx, ok ? "ok" : "failed");
		keyTaken(pairwise, idx, key, len, ok);
		return ok ? kWiFiOK : kWiFiErrIO;
	}
	int r = sendCmd(ADD_STA_KEY, 0, &k, sizeof k);
	LOG("%s key %u installed in the firmware (%s)", pairwise ? "pairwise" : "group", idx, r ? "failed" : "ok");
	if (r && f8000 && !pairwise && !fwDead) {       /* the card won't have it: from now on the group frames are ours to read */
		swGroup = true;
		return installKey(pairwise, idx, key, len, rsc);
	}
	keyTaken(pairwise, idx, key, len, !r);
	return r;
}

/* iwl_mvm_send_sta_igtk */
int IwlGen1Backend::installMgmtKey(uint8_t idx, const uint8_t key[16], const uint8_t ipn[6])
{
	if (f7000)
		return installMgmtKey7000(idx, key, ipn);
	if (!(fw.capa[IWL_UCODE_TLV_CAPA_MULTI_QUEUE_RX_SUPPORT / 32] & 1u << IWL_UCODE_TLV_CAPA_MULTI_QUEUE_RX_SUPPORT % 32))
		return kWiFiErrUnsupported;             /* another layout, of older firmware */
	iwl_mvm_mgmt_mcast_key_cmd k;
	bzero(&k, sizeof k);
	k.ctrl_flags = STA_KEY_FLG_CCM;
	memcpy(k.igtk, key, 16);
	k.key_id = idx;
	k.sta_id = kStaId;
	k.receive_seq_cnt = anx_ccmp_pn_le(ipn);
	int r = sendCmd(MGMT_MCAST_KEY, 0, &k, sizeof k);
	anxWipe(&k, sizeof k);
	return r;
}

void IwlGen1Backend::removePairwiseKey()
{
	iwl_mvm_add_sta_key_cmd_v1 k;
	bzero(&k, sizeof k);
	k.sta_id = kStaId;
	k.key_flags = STA_KEY_NOT_VALID | STA_KEY_FLG_NO_ENC | STA_KEY_FLG_WEP_KEY_MAP;
	sendCmd(ADD_STA_KEY, 0, &k, sizeof k);
}

/* 1 to 54 Mb/s, slowest first, with the PLCP codes of the version-1 rate format */
const IwlGen1Backend::Rate IwlGen1Backend::kRates[kMaxRates] = {
	{ 2, 10, true }, { 4, 20, true }, { 11, 55, true }, { 12, 13, false }, { 18, 15, false }, { 22, 110, true },
	{ 24, 5, false }, { 36, 7, false }, { 48, 9, false }, { 72, 11, false }, { 96, 1, false }, { 108, 3, false },
};

/* the rates the access point has too, from its lowest basic one up (iwm_set_rate_table goes no lower either) */
void IwlGen1Backend::parseRates()
{
	nRates = 0;
	for (uint8_t k = 0; k < kMaxRates; k++) {
		if ((kRates[k].cck && cur.r.channel > 14) || kRates[k].rate < bssTold.lowestBasic)
			continue;
		bool has = false;
		for (uint32_t i = 0; i + 2 <= cur.r.iesLen && i + 2 + cur.ies[i + 1] <= cur.r.iesLen; i += 2 + cur.ies[i + 1])
			if (cur.ies[i] == 1 || cur.ies[i] == 50)
				for (uint32_t j = 0; j < cur.ies[i + 1]; j++)
					has |= (cur.ies[i + 2 + j] & 0x7f) == kRates[k].rate;
		if (has)
			rates[nRates++] = k;
	}
}

/* iwm_setrates, iwm_set_rate_table: the firmware takes one entry per attempt, so a frame starts at rates[first] and goes
 * down with every retry, to the slowest rate, which fills the rest. From then on frames count for that rate. */
int IwlGen1Backend::sendRateTable(unsigned first)
{
	iwl_lq_cmd q;
	bzero(&q, sizeof q);
	q.sta_id = kStaId;
	q.flags = bssTold.erpProtect ? LQ_FLAG_USE_RTS_MSK : 0;
	for (unsigned i = 0; i < LINK_QUAL_MAX_RETRY_NUM; i++)
		q.rs_table[i] = rateFlags(kRates[rates[first > i ? first - i : 0]]);
	q.single_stream_ant_msk = useAntB() ? 2 : 1;
	q.dual_stream_ant_msk = 3;
	q.agg_time_limit = LINK_QUAL_AGG_TIME_LIMIT_DEF;
	q.agg_disable_start_th = LINK_QUAL_AGG_DISABLE_START_DEF;
	q.agg_frame_cnt_limit = LINK_QUAL_AGG_FRAME_LIMIT_DEF;
	int r = sendCmd(LQ_CMD, 0, &q, sizeof q);
	if (!r) {
		IOSimpleLockLock(txLock);
		tableRate = (uint8_t)first;
		IOSimpleLockUnlock(txLock);
	}
	return r;
}

/* this firmware has no rate scaling of its own: the driver chooses the rate (AMRR, as iwm(4) for networks without
 * 802.11n) and gives it a table that starts there. The smart FIFO opens up too, as iwm(4) does once it runs. */
void IwlGen1Backend::configureTlc()
{
	if (smartFifo(SF_FULL_ON, SF_W_MARK_LEGACY))
		LOG("smart FIFO refused");
	parseRates();
	if (!nRates) {
		LOG("rates: the AP lists none we know; staying on the basic rate");
		return;
	}
	IOSimpleLockLock(txLock);
	anx_amrr_init(&amrr, nRates);
	IOSimpleLockUnlock(txLock);
	rateTickAt = nowMs();
	tickMs = kRateTickMs;
	tlcSet = sendRateTable(0) == kWiFiOK;
	LOG("rates: %u shared with the AP, %u to %u x 500 kb/s, adapted from the slowest up%s", nRates,
	    kRates[rates[0]].rate, kRates[rates[nRates - 1]].rate, tlcSet ? "" : " (table refused: basic rate only)");
}

/* on the control thread at least every tickMs: the choice of rate (iwm_calib_timeout), after the shared watchdog */
void IwlGen1Backend::periodic()
{
	uint64_t now = nowMs();

	IwlBackend::periodic();
	if (!tlcSet || now < rateTickAt + kRateTickMs)
		return;
	rateTickAt = now;
	IOSimpleLockLock(txLock);
	unsigned was = amrr.rate;
	bool changed = anx_amrr_choose(&amrr);
	unsigned next = amrr.rate;
	IOSimpleLockUnlock(txLock);
	if (!changed)
		return;
	if (sendRateTable(next)) {
		IOSimpleLockLock(txLock);
		amrr.rate = was;                        /* the firmware still has the old table */
		IOSimpleLockUnlock(txLock);
	}
}

void IwlGen1Backend::getLinkInfo(WiFiLinkInfo *i) const
{
	IwlBackend::getLinkInfo(i);
	uint8_t t = tableRate;
	if (i->state != kLinkDown && tlcSet && t < nRates)
		i->txRateKbps = kRates[rates[t]].rate * 500u;
}

/* iwm_drain_sta: the firmware drops what it still has for the station */
int IwlGen1Backend::drainStation(bool on)
{
	iwl_mvm_add_sta_cmd a;
	bzero(&a, sizeof a);
	a.add_modify = STA_MODE_MODIFY;
	a.mac_id_n_color = kMacId;
	a.sta_id = kStaId;
	a.station_flags = on ? STA_FLG_DRAIN_FLOW : 0;
	a.station_flags_msk = STA_FLG_DRAIN_FLOW;
	return addSta(a);
}

/* iwm_flush_sta: a station may only be removed with empty queues. Drain, flush, wait for the queue, stop draining. */
void IwlGen1Backend::flushStation()
{
	if (drainStation(true))
		LOG("draining the station failed");
	iwl_tx_path_flush_cmd_v1 f = { 1u << kDataQueueId, DUMP_TX_FIFO_FLUSH, 0 };
	sendCmd(TXPATH_FLUSH, 0, &f, sizeof f);
	for (int i = 0; i < 100 && !fwDead && txPending(); i++)
		IOSleep(2);
	if (txPending())
		LOG("%u frames still queued after the flush", (dataWrite - dataRead) & (kQueueSize - 1));
	drainStation(false);
}

/* iwm_deauth, after doDisconnect() has flushed the queue: the station, the binding and the MAC context. The queue stays
 * enabled for the next join. */
void IwlGen1Backend::removeContexts()
{
	IOSimpleLockLock(txLock);
	dataQueue = -1;
	tableRate = kNoRate;
	IOSimpleLockUnlock(txLock);
	tickMs = 1000;
	if (staAdded) {
		smartFifo(SF_INIT_OFF, SF_W_MARK_MIMO2);
		iwl_mvm_rm_sta_cmd rm = { kStaId, {0, 0, 0} };
		sendCmd(REMOVE_STA, 0, &rm, sizeof rm);
		staAdded = false;
	}
	if (bound) {
		iwl_binding_cmd bc;
		bzero(&bc, sizeof bc);
		bc.id_and_color = kPhyId;
		bc.action = FW_CTXT_ACTION_REMOVE;
		bc.macs[0] = bc.macs[1] = bc.macs[2] = FW_CTXT_INVALID;
		bc.phy = kPhyId;
		sendCmd(BINDING_CONTEXT_CMD, 0, &bc, IWL_BINDING_CMD_SIZE_V1);
		bound = false;
	}
	if (macAdded) {
		macContext(FW_CTXT_ACTION_REMOVE, false);
		macAdded = false;
	}
}
