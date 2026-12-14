/*
 * The Intel backend of the Anathema Wi-Fi driver: Wi-Fi 6 AX200 ("cc-a0", 22000 family) on macOS, behind the
 * narrow interface in include/wifi_backend.h.
 *
 * Layers:
 *  - PCIe transport (gen2, context-info boot, one RX queue, the command queue and one data queue, MSI-X): the
 *    sequence and register use follow Linux iwlwifi pcie/ctxt-info.c and pcie/gen1_2/{trans,trans-gen2,rx,
 *    tx-gen2}.c (GPL-2.0 OR BSD-3-Clause, used under BSD-3-Clause); the code is written for IOKit.
 *  - firmware operation (what Linux's iwlmvm does with the cc-a0-77 firmware: the unified init, NVM_GET_INFO,
 *    UMAC scan v15, PHY/binding/MAC contexts, ADD_STA v12, SCD_QUEUE_CONFIG v3, SESSION_PROTECTION, SEC_KEY v1,
 *    TX_CMD gen2), with the layouts in iwl_api.h.
 *  - a small station MLME (open-system authentication, association, 802.11 <-> Ethernet II framing) and the WPA2
 *    supplicant in src/wpa (ported from OpenBSD net80211).
 *
 * Copyright (c) 2026 the Anathema project.
 * Parts follow Linux iwlwifi, Copyright (C) 2005-2014, 2018-2025 Intel Corporation, Copyright (C) 2013-2015 Intel
 * Mobile Communications GmbH, Copyright (C) 2016-2017 Intel Deutschland GmbH, offered under GPL-2.0 OR BSD-3-Clause
 * and used here under BSD-3-Clause. SPDX-License-Identifier: BSD-3-Clause; the full BSD-3-Clause terms are in
 * iwl_api.h.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/random.h>
#include <libkern/OSAtomic.h>
#include <string.h>

#include "../../include/wifi_backend.h"
#include "iwl_api.h"
#include "fw.h"
#include "../wpa/wpa.h"
#include "../wpa/ccmp_replay.h"

extern "C" {
extern const unsigned char anx_iwl_fw_blob[];
extern const unsigned int anx_iwl_fw_blob_len;
extern const char anx_iwl_fw_name[];
}

#define LOG(fmt, ...) IOLog("AnathemaWiFi: " fmt "\n", ##__VA_ARGS__)

using namespace anxwifi;

namespace {

enum {
	kRxQueueSize = 256,       /* RBDs (power of two) */
	kRbSize = 4096,
	kCmdQueueSize = 32,       /* TFDs in the command queue */
	kCmdBufSize = 4096,       /* per command slot: header + payload */
	kDataQueueSize = 256,     /* TFDs in the data queue */
	kTxBufSize = 2048,        /* per data slot: command header, TX command, MAC header, payload */
	kMaxScan = 32,            /* scan results kept */
	kStaId = 0,               /* the AP station */
	kMacId = 0, kPhyId = 0,
	kBeaconLossMs = 8000,     /* no beacon from our AP for this long: link lost */
	kBssMaxAgeMs = 6000,
	kExtKeyingMs = 10000,     /* external supplicant: time from association to setKey(pairwise) */      /* scan results older than this are not joined without a fresh scan */
	kMissedBeaconsLost = 20,  /* consecutive missed beacons the firmware reports that mean the same */
};

struct DmaBlock {
	IOBufferMemoryDescriptor *md;
	IODMACommand *cmd;
	uint8_t *va;
	uint64_t pa;
	size_t len;
};

struct Bss {
	bool valid;
	WiFiScanResult r;
	uint8_t ies[512];
	uint64_t seenAt;
};

/* events from the RX path to the control thread */
enum : uint32_t {
	EV_ALIVE = 1u << 0,
	EV_INIT_COMPLETE = 1u << 1,
	EV_CMD_DONE = 1u << 2,
	EV_SCAN_DONE = 1u << 3,
	EV_SESSION_START = 1u << 4,
	EV_AUTH = 1u << 5,
	EV_ASSOC = 1u << 6,
	EV_EAPOL = 1u << 7,
	EV_DEAUTH = 1u << 8,
	EV_REQUEST = 1u << 9,     /* a front-end request is queued */
	EV_FW_ERROR = 1u << 10,
	EV_QUIT = 1u << 31,
};

enum Req { REQ_NONE, REQ_SCAN, REQ_JOIN, REQ_DISCONNECT };

static inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void wle16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

static uint64_t nowMs()
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000;
}

class IwlBackend;

} /* namespace */

/* IOKit event-source actions are called with an OSObject owner; this one carries the backend pointer */
class AnxIwlTarget : public OSObject {
	OSDeclareDefaultStructors(AnxIwlTarget)
public:
	IwlBackend *be;
	bool initTarget(IwlBackend *b) { be = b; return OSObject::init(); }
};
OSDefineMetaClassAndStructors(AnxIwlTarget, OSObject)

namespace {

class IwlBackend : public WiFiBackend {
public:
	IwlBackend(IOService *owner, IOPCIDevice *pci, WiFiBackendClient *client);
	~IwlBackend() override;
	bool attach();

	int powerOn() override;
	void powerOff() override;
	bool isPoweredOn() const override { return up; }
	void getCapabilities(WiFiCapabilities *caps) const override;
	int startScan(const WiFiScanRequest &req) override;
	int abortScan() override;
	int join(const WiFiJoinParams &p) override;
	int setMacAddress(const uint8_t m[6]) override;
	int disconnect(uint16_t reason) override;
	int setKey(const WiFiKey &k) override;
	int tx(const void *frame, size_t len) override;
	void getLinkInfo(WiFiLinkInfo *info) const override;
	void getStats(WiFiStats *stats) const override;

	/* (all public: the IOKit action trampolines below call in) */
	IOService *owner;
	IOPCIDevice *pci;
	WiFiBackendClient *client;
	IOMemoryMap *map = nullptr;
	volatile uint8_t *regs = nullptr;
	IOWorkLoop *wl = nullptr;
	IOInterruptEventSource *irq = nullptr;
	IOTimerEventSource *poller = nullptr;
	AnxIwlTarget *target = nullptr;
	int irqIndex = -1;
	bool up = false;
	bool alive = false;
	uint32_t lmacErrTable = 0, umacErrTable = 0;    /* SRAM addresses of the firmware's error logs (ALIVE) */
	uint32_t hwRev = 0, rfId = 0;
	iwl_fw fw;
	bool fwParsed = false;

	/* DMA */
	DmaBlock ctxt{}, fwSec[IWL_FW_MAX_SECTIONS]{};
	unsigned nFwSec = 0;
	DmaBlock rxFree{}, rxUsed{}, rxStatus{}, rxBufs{};
	DmaBlock cmdTfd{}, cmdBuf{};
	DmaBlock dataTfd{}, dataBc{}, dataBuf{};
	uint32_t rxRead = 0;      /* RBs processed (12-bit running count, like closed_rb_num) */
	uint32_t rxWrite = 0;     /* free RBDs handed to the device */
	uint32_t cmdWrite = 0;
	int dataQueue = -1;
	uint32_t dataWrite = 0, dataRead = 0;
	volatile bool txFull = false;      /* tx() said Busy: tell the client when there is room again */
	uint64_t txFullCount = 0;
	IOSimpleLock *txLock = nullptr;
	uint16_t txSeq = 0;

	/* command completion */
	IOLock *cmdLock = nullptr;        /* one command in flight at a time */
	IOLock *evLock = nullptr;         /* events + condition */
	uint32_t events = 0;
	uint16_t cmdWaitSeq = 0;
	bool cmdWaiting = false;
	uint8_t cmdResp[1024];
	uint32_t cmdRespLen = 0;

	/* control thread and its requests */
	thread_t ctlThread = nullptr;
	volatile bool quitting = false;
	Req req = REQ_NONE;
	WiFiScanRequest scanReq{};
	WiFiJoinParams joinReq{};
	uint8_t joinIEs[256];               /* join()'s copy of extraIEs */
	uint16_t discReason = 0;

	/* scan results */
	Bss bss[kMaxScan];
	bool scanning = false;
	uint32_t scanUid = 0;

	/* link */
	uint8_t mac[6] = {};        /* the station address in use: the NVM's, or the one the client set */
	uint8_t permMac[6] = {};    /* the NVM's */
	uint8_t userMac[6] = {};
	bool userMacSet = false;
	uint32_t validTx = 1, validRx = 1;
	volatile uint32_t linkState = kLinkDown;
	Bss cur{};
	uint16_t aid = 0;
	bool staAdded = false, macAdded = false, phyAdded = false, bound = false;
	bool keysSet = false, externalSupplicant = false;
	volatile bool ctlBusy = false;        /* the control thread is running a request */
	volatile bool tlcSet = false;         /* TLC_MNG_CONFIG accepted: data frames use the firmware's rates */
	struct anx_wpa wpa;
	uint8_t mgmtFrame[512];
	uint32_t mgmtLen = 0;
	uint8_t eapolFrame[512];
	uint32_t eapolLen = 0;
	bool assocDone = false;     /* the AP answered the association: EAPOL from it may come from now on */
	uint8_t earlyEapol[14 + 512];   /* external supplicant: message 1 that came before kLinkKeying */
	uint32_t earlyEapolLen = 0;
	uint16_t deauthReason = 0;
	volatile uint64_t lastBeaconMs = 0;   /* the last beacon from the AP we are with */
	uint64_t keyingSince = 0;             /* when the link entered kLinkKeying */
	/* CCMP replay detection: the counters (per TID) of the pairwise key and of each group key index. The RX path
	 * checks them and a key install resets them, on different threads, so both take pnLock (a spin lock: held for
	 * a few instructions, with nothing called under it) */
	IOSimpleLock *pnLock = nullptr;
	struct anx_ccmp_replay rxPtk = {};
	struct anx_ccmp_replay rxGtk[4] = {};

	WiFiStats stats{};

	/* Scratch buffers that are too big for a kernel stack. They belong to the object (a second card gets its own)
	 * and each is used in one execution context only, which is why none has a lock:
	 *  - rxPad and rxEth by the RX path. rxHandle() is called from interrupt() and pollTick() and nowhere else;
	 *    those are the actions of irq and poller, both event sources of our own work loop wl, and IOKit runs an
	 *    event source's action with the work loop's gate closed. So one RX pass at a time, in thread context
	 *    (never the primary interrupt); rxHandle() checks inGate() and drops the pass if that is ever not so.
	 *  - scanCmd by doScan(), which only the control thread runs (ctlLoop, directly or through doJoin); doScan()
	 *    checks that. */
	uint8_t rxPad[kRbSize];               /* an MPDU with the firmware's 2 pad bytes taken out */
	uint8_t rxEth[2400];                  /* the Ethernet II frame built from a data MPDU */
	iwl_scan_req_umac_v17 scanCmd;        /* ~1.7 KB */
	bool rxGateWarned = false, scanThreadWarned = false;

	/* helpers */
	uint32_t rd(uint32_t r) const { return *(volatile uint32_t *)(regs + r); }
	void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }
	void wr8(uint32_t r, uint8_t v) { *(volatile uint8_t *)(regs + r) = v; }
	void setBit(uint32_t r, uint32_t m) { wr(r, rd(r) | m); }
	bool poll(uint32_t r, uint32_t mask, uint32_t want, uint32_t us);
	bool grabNic();
	void releaseNic();
	void wrPrph(uint32_t a, uint32_t v);
	bool allocDma(DmaBlock &b, size_t len);
	void freeDma(DmaBlock &b);

	bool transInit();
	void transStop();
	bool loadFirmware();
	void rxRestock();
	void rxHandle();
	void handlePacket(const uint8_t *pkt, uint32_t len);
	void handleRxMpdu(const uint8_t *p, uint32_t len);
	void handleData(const uint8_t *f, uint32_t len, uint32_t status);
	void handleMgmt(const uint8_t *f, uint32_t len, int8_t rssi, uint8_t channel);
	void handleTxResp(const uint8_t *p, uint32_t len);
	void interrupt(IOInterruptEventSource *, int);
	void pollTick(IOTimerEventSource *);

	void post(uint32_t ev);
	uint32_t waitEvents(uint32_t mask, uint32_t ms);
	int sendCmd(uint16_t id, uint8_t version, const void *data, uint32_t len, void *resp = nullptr,
	    uint32_t *respLen = nullptr, uint32_t ms = 2000);
	int sendFrame(const uint8_t *hdr, uint32_t hdrLen, const uint8_t *body, uint32_t bodyLen, bool encrypt,
	    bool mgmt,
	    bool tlcRate = false);

	int fwInit();
	int doScan(const WiFiScanRequest &r);
	int doJoin(const WiFiJoinParams &p);
	void doDisconnect(uint16_t reason, bool sendDeauth);
	int addContexts(const Bss &b);
	void removeContexts();
	int addStation(bool assoc);
	int addDataQueue();
	int installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc);
	int sendAuth();
	int sendAssoc(const WiFiJoinParams &p);
	void groupRekey();
	bool readMem(uint32_t addr, uint32_t *out, uint32_t dwords);
	void dumpFwError();
	int sendEapol(const uint8_t *eapol, size_t len);
	void setLink(uint32_t state, int reason);
	const Bss *findBss(const WiFiJoinParams &p);
	void configureTlc();
	void forgetBss(const uint8_t *bssid)
	{
		for (int i = 0; i < kMaxScan; i++)
			if (bss[i].valid && !memcmp(bss[i].r.bssid, bssid, 6))
				bss[i].valid = false;
	}

	static void ctlMain(void *arg, wait_result_t);
	void ctlLoop();
};

/* ---------------------------------------------------------------------------------------------------------- */

IwlBackend::IwlBackend(IOService *o, IOPCIDevice *p, WiFiBackendClient *c) : owner(o), pci(p), client(c)
{
	memset(&fw, 0, sizeof fw);
	memset(bss, 0, sizeof bss);
	memset(&wpa, 0, sizeof wpa);
}

bool IwlBackend::poll(uint32_t r, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t t = 0; t <= us; t += 10) {
		if ((rd(r) & mask) == want)
			return true;
		IODelay(10);
	}
	return false;
}

/* peripheral registers need the MAC awake (iwl_trans_pcie_grab_nic_access) */
bool IwlBackend::grabNic()
{
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
	return poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 15000);
}

void IwlBackend::releaseNic()
{
	wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
}

void IwlBackend::wrPrph(uint32_t a, uint32_t v)
{
	if (grabNic()) {
		wr(HBUS_TARG_PRPH_WADDR, (a & 0x000fffff) | (3 << 24));
		wr(HBUS_TARG_PRPH_WDAT, v);
		releaseNic();
	}
}

bool IwlBackend::allocDma(DmaBlock &b, size_t len)
{
	/* below 4 GiB, contiguous: the TFD and RBD formats take 64-bit addresses, but the context info sections must
	 * not cross a 4 GiB boundary (ctxt-info.c), and below 4 GiB is the simplest way to promise that */
	b.md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, len, 0x00000000FFFFF000ULL);
	if (!b.md || b.md->prepare() != kIOReturnSuccess)
		return false;
	b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
	if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess)
		return false;
	UInt64 off = 0;
	IODMACommand::Segment64 seg;
	UInt32 n = 1;
	if (b.cmd->gen64IOVMSegments(&off, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < len)
		return false;
	b.va = (uint8_t *)b.md->getBytesNoCopy();
	b.pa = seg.fIOVMAddr;
	b.len = len;
	bzero(b.va, len);
	return true;
}

void IwlBackend::freeDma(DmaBlock &b)
{
	if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = nullptr; }
	if (b.md) { b.md->complete(); b.md->release(); b.md = nullptr; }
	b.va = nullptr;
}

/* ---- attach: map, interrupts, threads ------------------------------------------------------------------- */

bool IwlBackend::attach()
{
	cmdLock = IOLockAlloc();
	evLock = IOLockAlloc();
	txLock = IOSimpleLockAlloc();
	pnLock = IOSimpleLockAlloc();
	if (!cmdLock || !evLock || !txLock || !pnLock)
		return false;

	pci->setBusMasterEnable(true);
	pci->setMemoryEnable(true);
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map || map->getLength() < 0x4000) {
		LOG("no usable BAR0");
		return false;
	}
	regs = (volatile uint8_t *)map->getVirtualAddress();
	hwRev = rd(CSR_HW_REV);
	rfId = rd(CSR_HW_RF_ID);

	int r = iwl_fw_parse(anx_iwl_fw_blob, anx_iwl_fw_blob_len, &fw);
	if (r != IWL_FW_OK || fw.n_rt == 0) {
		LOG("firmware %s: parse error %d", anx_iwl_fw_name, r);
		return false;
	}
	fwParsed = true;
	LOG("firmware %s: %s, %u sections (lmac %u, umac %u, paging %u)", anx_iwl_fw_name, fw.name, fw.n_rt,
	    fw.n_lmac, fw.n_umac, fw.n_paging);

	wl = IOWorkLoop::workLoop();
	if (!wl)
		return false;
	/* MSI-X only on this device (the model has no MSI/INTx): take the first message-signalled source */
	for (int i = 0, type = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++) {
		LOG("interrupt source %d: type 0x%x", i, type);
		if ((type & kIOInterruptTypePCIMessaged) && irqIndex < 0)
			irqIndex = i;
	}
	target = OSTypeAlloc(AnxIwlTarget);
	if (!target || !target->initTarget(this))
		return false;
	if (irqIndex >= 0) {
		irq = IOInterruptEventSource::interruptEventSource(target,
		    [](OSObject *o, IOInterruptEventSource *, int) { ((AnxIwlTarget *)o)->be->interrupt(nullptr, 0); },
		    pci, irqIndex);
		if (!irq || wl->addEventSource(irq) != kIOReturnSuccess) {
			LOG("cannot use interrupt source %d: polling only", irqIndex);
			OSSafeReleaseNULL(irq);
		}
	} else {
		LOG("no message-signalled interrupt: polling only");
	}
	/* a backstop for lost interrupts, and the only RX path when there is no interrupt */
	poller = IOTimerEventSource::timerEventSource(target,
	    [](OSObject *o, IOTimerEventSource *t) { ((AnxIwlTarget *)o)->be->pollTick(t); });
	if (!poller || wl->addEventSource(poller) != kIOReturnSuccess)
		return false;

	if (kernel_thread_start(&IwlBackend::ctlMain, this, &ctlThread) != KERN_SUCCESS)
		return false;
	LOG("Intel Wi-Fi 6 AX200 hw_rev 0x%08x rf_id 0x%08x, BAR0 %llu KiB, interrupt %s", hwRev, rfId,
	    (unsigned long long)map->getLength() / 1024, irq ? "MSI-X" : "none (polling)");
	return true;
}

IwlBackend::~IwlBackend()
{
	if (ctlThread) {
		quitting = true;
		post(EV_QUIT);
		for (int i = 0; i < 200 && ctlThread; i++)
			IOSleep(10);
	}
	powerOff();
	if (poller) { poller->cancelTimeout(); wl->removeEventSource(poller); OSSafeReleaseNULL(poller); }
	if (irq) { irq->disable(); wl->removeEventSource(irq); OSSafeReleaseNULL(irq); }
	OSSafeReleaseNULL(wl);
	OSSafeReleaseNULL(target);
	OSSafeReleaseNULL(map);
	if (cmdLock) IOLockFree(cmdLock);
	if (evLock) IOLockFree(evLock);
	if (txLock) IOSimpleLockFree(txLock);
	if (pnLock) IOSimpleLockFree(pnLock);
}

/* ---- PCIe transport ----------------------------------------------------------------------------------- */

/* iwl_pcie_prepare_card_hw + iwl_pcie_gen2_apm_init + MSI-X setup + RX/TX init, then the context info kick */
bool IwlBackend::transInit()
{
	/* the driver owns the NIC once NIC_READY reads back (no AMT/CSME holding it) */
	setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY);
	if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, 50000)) {
		setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_PREPARE);
		if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, 150000)) {
			LOG("NIC not ready (HW_IF_CONFIG 0x%08x)", rd(CSR_HW_IF_CONFIG_REG));
			return false;
		}
	}
	wr(CSR_MSIX_FH_INT_MASK_AD, 0xffffffff);
	wr(CSR_MSIX_HW_INT_MASK_AD, 0xffffffff);
	wr(CSR_INT, 0xffffffff);
	/* software reset, then wake the MAC (iwl_finish_nic_init) */
	wr(CSR_RESET, CSR_RESET_REG_FLAG_SW_RESET);
	IODelay(20);
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_SW_BIT_RFKILL);
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED);
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_INIT_DONE);
	if (!poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 25000)) {
		LOG("MAC clock not ready (GP_CNTRL 0x%08x)", rd(CSR_GP_CNTRL));
		return false;
	}
	if (!(rd(CSR_GP_CNTRL) & CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW))
		LOG("radio is switched off (RF-kill)");

	/* MSI-X: every cause on vector 0 (iwl_pcie_conf_msix_hw with one vector: shared, no auto-clear) */
	wrPrph(UREG_CHICK, UREG_CHICK_MSIX_ENABLE);
	for (int i = 0; i < 16; i++)
		wr8(CSR_MSIX_RX_IVAR(i), MSIX_NON_AUTO_CLEAR_CAUSE);
	for (int i = 0; i < 48; i++)
		wr8(CSR_MSIX_IVAR(i), MSIX_NON_AUTO_CLEAR_CAUSE);
	wr(CSR_MSIX_FH_INT_MASK_AD, ~MSIX_FH_INT_CAUSES_Q0);
	wr(CSR_MSIX_HW_INT_MASK_AD, ~(MSIX_HW_INT_CAUSES_REG_ALIVE | MSIX_HW_INT_CAUSES_REG_RF_KILL |
	    MSIX_HW_INT_CAUSES_REG_SW_ERR | MSIX_HW_INT_CAUSES_REG_HW_ERR));

	/* RX queue 0: free RBDs (64-bit: address | vid), used RBDs (32-bit vid), status, the buffers */
	if (!rxFree.va && (!allocDma(rxFree, kRxQueueSize * 8) || !allocDma(rxUsed, kRxQueueSize * 4) ||
	    !allocDma(rxStatus, 64) || !allocDma(rxBufs, (size_t)kRxQueueSize * kRbSize)))
		return false;
	bzero(rxUsed.va, rxUsed.len);
	bzero(rxStatus.va, rxStatus.len);
	rxRead = rxWrite = 0;
	for (uint32_t i = 0; i < kRxQueueSize; i++)
		((uint64_t *)rxFree.va)[i] = (rxBufs.pa + (uint64_t)i * kRbSize) | (i + 1);   /* vid 1..N */
	/* the command queue: TFDs and one buffer per slot */
	if (!cmdTfd.va && (!allocDma(cmdTfd, kCmdQueueSize * sizeof(iwl_tfh_tfd)) ||
	    !allocDma(cmdBuf, kCmdQueueSize * kCmdBufSize)))
		return false;
	bzero(cmdTfd.va, cmdTfd.len);
	cmdWrite = 0;
	dataQueue = -1;
	/* shadow registers (iwl_pcie_gen2_nic_init) */
	setBit(CSR_MAC_SHADOW_REG_CTRL, 0x800fffff);
	return loadFirmware();
}

/* iwl_pcie_ctxt_info_init + iwl_pcie_init_fw_sec: each firmware section in its own DMA block */
bool IwlBackend::loadFirmware()
{
	if (!ctxt.va && !allocDma(ctxt, sizeof(iwl_context_info)))
		return false;
	iwl_context_info *ci = (iwl_context_info *)ctxt.va;
	bzero(ci, sizeof *ci);
	ci->mac_id = (uint16_t)hwRev;
	ci->version = 0;
	ci->size = sizeof(*ci) / 4;
	ci->control_flags = IWL_CTXT_INFO_TFD_FORMAT_LONG | (8u /* log2(256 RBDs) */ << IWL_CTXT_INFO_RB_CB_SIZE_POS) |
	    (IWL_CTXT_INFO_RB_SIZE_4K << IWL_CTXT_INFO_RB_SIZE_POS);
	ci->free_rbd_addr = rxFree.pa;
	ci->used_rbd_addr = rxUsed.pa;
	ci->status_wr_ptr = rxStatus.pa;
	ci->cmd_queue_addr = cmdTfd.pa;
	ci->cmd_queue_size = 2;   /* TFD_QUEUE_CB_SIZE(32) = log2(32) - 3 */

	if (nFwSec == 0) {
		for (unsigned i = 0; i < fw.n_rt; i++) {
			if (!allocDma(fwSec[i], fw.rt[i].len)) {
				LOG("cannot allocate %u bytes for firmware section %u", fw.rt[i].len, i);
				return false;
			}
			memcpy(fwSec[i].va, fw.rt[i].data, fw.rt[i].len);
			nFwSec++;
		}
	}
	unsigned s = 0;
	for (unsigned i = 0; i < fw.n_lmac; i++) ci->lmac_img[i] = fwSec[s++].pa;
	for (unsigned i = 0; i < fw.n_umac; i++) ci->umac_img[i] = fwSec[s++].pa;
	for (unsigned i = 0; i < fw.n_paging; i++) ci->virtual_img[i] = fwSec[s++].pa;

	alive = false;
	__sync_synchronize();
	/* kick the firmware self-load: the device reads the context info on the write of the high half */
	wr(CSR_CTXT_INFO_BA, (uint32_t)ctxt.pa);
	wr(CSR_CTXT_INFO_BA + 4, (uint32_t)(ctxt.pa >> 32));
	wrPrph(UREG_CPU_INIT_RUN, 1);
	/* hand the device its free RBs (the write index must be a multiple of 8 on the 22000 family) */
	rxWrite = kRxQueueSize - 8;
	wr(RFH_Q0_FRBDCB_WIDX_TRG, rxWrite & ~7u);
	return true;
}

void IwlBackend::transStop()
{
	if (!regs)
		return;
	wr(CSR_MSIX_FH_INT_MASK_AD, 0xffffffff);
	wr(CSR_MSIX_HW_INT_MASK_AD, 0xffffffff);
	wr(CSR_RESET, CSR_RESET_REG_FLAG_SW_RESET);
	IODelay(20);
	alive = false;
	dataQueue = -1;
}

/* RBs the device has filled: from our read count up to closed_rb_num; each RB can hold several packets */
void IwlBackend::rxHandle()
{
	if (!rxStatus.va)
		return;
	/* the scratch buffers below this (rxPad, rxEth) rely on the gate for exclusion: see their declaration */
	if (!wl || !wl->inGate()) {
		if (!rxGateWarned) {
			rxGateWarned = true;
			LOG("BUG: RX pass outside the work-loop gate: not run");
		}
		return;
	}
	__sync_synchronize();
	uint32_t closed = ((iwl_rb_status *)rxStatus.va)->closed_rb_num & 0xfff;
	uint32_t n = 0;
	while (rxRead != closed && n < kRxQueueSize) {
		uint32_t slot = rxRead & (kRxQueueSize - 1);
		uint32_t vid = ((uint32_t *)rxUsed.va)[slot] & 0xfff;
		if (vid == 0 || vid > kRxQueueSize) {
			LOG("rx: bad vid %u in slot %u", vid, slot);
			vid = slot + 1;
		}
		const uint8_t *rb = rxBufs.va + (size_t)(vid - 1) * kRbSize;
		uint32_t off = 0;
		while (off + 8 <= kRbSize) {
			uint32_t lnf = le32(rb + off);
			uint32_t len = lnf & FH_RSCSR_FRAME_SIZE_MSK;
			if (lnf == FH_RSCSR_FRAME_INVALID || len == 0 || off + 4 + len > kRbSize)
				break;
			handlePacket(rb + off + 4, len);
			off += (4 + len + FH_RSCSR_FRAME_ALIGN - 1) & ~(FH_RSCSR_FRAME_ALIGN - 1);
		}
		/* give the same buffer back at the write position */
		((uint64_t *)rxFree.va)[rxWrite & (kRxQueueSize - 1)] = (rxBufs.pa + (uint64_t)(vid - 1) * kRbSize) | vid;
		rxWrite++;
		rxRead = (rxRead + 1) & 0xfff;
		n++;
	}
	if (n) {
		__sync_synchronize();
		wr(RFH_Q0_FRBDCB_WIDX_TRG, rxWrite & ~7u);
	}
}

void IwlBackend::interrupt(IOInterruptEventSource *, int)
{
	uint32_t fh = rd(CSR_MSIX_FH_INT_CAUSES_AD), hw = rd(CSR_MSIX_HW_INT_CAUSES_AD);
	wr(CSR_MSIX_FH_INT_CAUSES_AD, fh);
	wr(CSR_MSIX_HW_INT_CAUSES_AD, hw);
	if (hw & MSIX_HW_INT_CAUSES_REG_ALIVE)
		wr(RFH_Q0_FRBDCB_WIDX_TRG, rxWrite & ~7u);   /* the RFH is configured now: restock (rx.c) */
	if (hw & (MSIX_HW_INT_CAUSES_REG_SW_ERR | MSIX_HW_INT_CAUSES_REG_HW_ERR)) {
		LOG("firmware error (hw causes 0x%08x)", hw);
		post(EV_FW_ERROR);
	}
	rxHandle();
	/* MSI-X auto-masks the vector after it fires: unmask vector 0 */
	wr(CSR_MSIX_AUTOMASK_ST_AD, 1);
}

void IwlBackend::pollTick(IOTimerEventSource *t)
{
	if (!up && !regs)
		return;
	rxHandle();
	t->setTimeoutMS(irq ? 100 : 5);
}

/* ---- commands --------------------------------------------------------------------------------------------- */

void IwlBackend::post(uint32_t ev)
{
	IOLockLock(evLock);
	events |= ev;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
}

uint32_t IwlBackend::waitEvents(uint32_t mask, uint32_t ms)
{
	uint64_t deadline;
	clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
	IOLockLock(evLock);
	while (!(events & mask)) {
		if (IOLockSleepDeadline(evLock, &events, deadline, THREAD_UNINT) == THREAD_TIMED_OUT)
			break;
	}
	uint32_t got = events & mask;
	events &= ~got;
	IOLockUnlock(evLock);
	return got;
}

/* one host command on the command queue; waits for its response (status word or structure) */
int IwlBackend::sendCmd(uint16_t id, uint8_t version, const void *data, uint32_t len, void *resp, uint32_t *respLen,
    uint32_t ms)
{
	uint8_t group = id >> 8, cmd = id & 0xff;
	/* with the wide header every legacy command goes out in LONG_GROUP (iwl_trans_send_cmd, DEF_ID); the header's
	 * version byte stays 0 as Linux sends it: the firmware takes the version from its own TLV */
	if (group == 0 && cmd != REPLY_ERROR)
		group = LONG_GROUP;
	(void)version;
	version = 0;
	uint32_t hdr = group ? sizeof(iwl_cmd_header_wide) : sizeof(iwl_cmd_header);
	if (hdr + len > kCmdBufSize)
		return kWiFiErrInval;
	IOLockLock(cmdLock);
	uint32_t idx = cmdWrite & (kCmdQueueSize - 1);
	uint16_t seq = QUEUE_TO_SEQ(0) | INDEX_TO_SEQ(idx);
	uint8_t *buf = cmdBuf.va + (size_t)idx * kCmdBufSize;
	if (group) {
		iwl_cmd_header_wide *h = (iwl_cmd_header_wide *)buf;
		h->cmd = cmd; h->group_id = group; h->sequence = seq; h->length = (uint16_t)len; h->reserved = 0;
		h->version = version;
	} else {
		iwl_cmd_header *h = (iwl_cmd_header *)buf;
		h->cmd = cmd; h->group_id = 0; h->sequence = seq;
	}
	if (len)
		memcpy(buf + hdr, data, len);
	iwl_tfh_tfd *tfd = (iwl_tfh_tfd *)cmdTfd.va + idx;
	bzero(tfd, sizeof *tfd);
	tfd->num_tbs = 1;
	tfd->tbs[0].tb_len = (uint16_t)(hdr + len);
	tfd->tbs[0].addr = cmdBuf.pa + (uint64_t)idx * kCmdBufSize;

	IOLockLock(evLock);
	events &= ~EV_CMD_DONE;
	cmdWaitSeq = seq;
	cmdWaiting = true;
	cmdRespLen = 0;
	IOLockUnlock(evLock);

	cmdWrite++;
	__sync_synchronize();
	wr(HBUS_TARG_WRPTR, (0u << 16) | (cmdWrite & (kCmdQueueSize - 1)));

	int ret = kWiFiOK;
	if (!(waitEvents(EV_CMD_DONE, ms) & EV_CMD_DONE)) {
		LOG("command %02x.%02x (seq 0x%04x) timed out", group, cmd, seq);
		ret = kWiFiErrTimeout;
	} else if (resp && respLen) {
		uint32_t n = cmdRespLen < *respLen ? cmdRespLen : *respLen;
		memcpy(resp, cmdResp, n);
		*respLen = n;
	} else if (cmdRespLen >= 4 && !resp) {
		/* most commands answer with a status word: 0 is success */
		uint32_t st = le32(cmdResp);
		if (st != 0 && id != WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC))
			LOG("command %02x.%02x: status 0x%x", group, cmd, st);
		if (id == WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC) && st != 0)
			ret = kWiFiErrIO;
	}
	IOLockLock(evLock);
	cmdWaiting = false;
	IOLockUnlock(evLock);
	IOLockUnlock(cmdLock);
	return ret;
}

/* ---- packets from the firmware -------------------------------------------------------------------------- */

void IwlBackend::handlePacket(const uint8_t *pkt, uint32_t len)
{
	if (len < 4)
		return;
	uint8_t cmd = pkt[0], group = pkt[1];
	uint16_t seq = le16(pkt + 2);
	const uint8_t *p = pkt + 4;
	uint32_t plen = len - 4;

	if (!(seq & SEQ_RX_FRAME)) {
		/* a response to a host command (or a TX response for a data frame) */
		if (SEQ_TO_QUEUE(seq) != 0) {
			if (cmd == TX_CMD && group == 0)
				handleTxResp(p, plen);
			return;
		}
		IOLockLock(evLock);
		if (cmdWaiting && seq == cmdWaitSeq) {
			cmdRespLen = plen < sizeof cmdResp ? plen : sizeof cmdResp;
			memcpy(cmdResp, p, cmdRespLen);
			events |= EV_CMD_DONE;
			IOLockWakeup(evLock, &events, false);
		}
		IOLockUnlock(evLock);
		return;
	}
	switch (WIDE_ID(group, cmd)) {
	case WIDE_ID(LEGACY_GROUP, UCODE_ALIVE_NTFY):
		if (plen >= 2 && le16(p) == IWL_ALIVE_STATUS_OK) {
			LOG("firmware ALIVE (status 0x%04x, lmac %u.%u, umac %u.%u)", le16(p), plen >= 12 ? le32(p + 4) : 0,
			    plen >= 12 ? le32(p + 8) : 0,
			    plen >= 108 ? le32(p + 4 + 2 * 48) : 0, plen >= 108 ? le32(p + 8 + 2 * 48) : 0);
			/* iwl_alive_ntf v4+: status, flags, lmac_data[2] (48 bytes each: versions, timestamp, then
			 * dbg_ptrs whose first word is error_event_table_ptr), umac_data (versions, error_info_addr) */
			lmacErrTable = plen >= 24 ? le32(p + 4 + 16) : 0;
			umacErrTable = plen >= 112 ? le32(p + 4 + 96 + 8) : 0;
			alive = true;
			post(EV_ALIVE);
		} else {
			LOG("firmware ALIVE with bad status 0x%04x", plen >= 2 ? le16(p) : 0);
			post(EV_FW_ERROR);
		}
		break;
	case WIDE_ID(LEGACY_GROUP, INIT_COMPLETE_NOTIF):
		post(EV_INIT_COMPLETE);
		break;
	case WIDE_ID(LEGACY_GROUP, REPLY_ERROR):
		LOG("firmware REPLY_ERROR (%u bytes): 0x%08x 0x%08x", plen, plen >= 4 ? le32(p) : 0, plen >= 8 ? le32(p + 4) : 0);
		break;
	case WIDE_ID(LEGACY_GROUP, SCAN_COMPLETE_UMAC):
		if (plen >= sizeof(iwl_umac_scan_complete)) {
			const iwl_umac_scan_complete *c = (const iwl_umac_scan_complete *)p;
			if (c->uid == scanUid)
				post(EV_SCAN_DONE);
		}
		break;
	case WIDE_ID(LEGACY_GROUP, REPLY_RX_MPDU_CMD):
		handleRxMpdu(p, plen);
		break;
	case WIDE_ID(MAC_CONF_GROUP, SESSION_PROTECTION_NOTIF):
		if (plen >= sizeof(iwl_mvm_session_prot_notif)) {
			const iwl_mvm_session_prot_notif *n = (const iwl_mvm_session_prot_notif *)p;
			if (n->start && n->status)
				post(EV_SESSION_START);
		}
		break;
	case WIDE_ID(LEGACY_GROUP, STATISTICS_NOTIFICATION):
		break;
	case WIDE_ID(LEGACY_GROUP, MISSED_BEACONS_NOTIFICATION):
		/* the firmware counts the beacons it missed; iwlmvm treats a long run as a lost connection */
		if (plen >= 12 && linkState == kLinkUp && le32(p + 8) >= kMissedBeaconsLost) {
			LOG("firmware reports %u missed beacons in a row: connection lost", le32(p + 8));
			deauthReason = 4;
			post(EV_DEAUTH);
		}
		break;
	default:
		break;
	}
}

void IwlBackend::handleTxResp(const uint8_t *p, uint32_t len)
{
	if (len < TX_RESP_SSN_OFF + 4)
		return;
	uint16_t status = le16(p + TX_RESP_STATUS_OFF);
	uint32_t ssn = le32(p + TX_RESP_SSN_OFF);
	IOSimpleLockLock(txLock);
	/* everything before the scheduler's SSN is done */
	dataRead = ssn & (kDataQueueSize - 1);
	bool wake = txFull;
	txFull = false;
	IOSimpleLockUnlock(txLock);
	if (wake)
		client->wifiTxSpace();
	if ((status & TX_STATUS_MSK) != TX_STATUS_SUCCESS)
		stats.txErrors++;
}

void IwlBackend::handleRxMpdu(const uint8_t *p, uint32_t len)
{
	if (len < IWL_RX_DESC_SIZE_V1 + 10)
		return;
	uint16_t mpduLen = le16(p + RX_MPDU_LEN_OFF);
	uint32_t status = le32(p + RX_MPDU_STATUS_OFF);
	int8_t rssi = -(int8_t)p[RX_MPDU_ENERGY_A_OFF];
	uint8_t chan = p[RX_MPDU_CHANNEL_OFF];
	const uint8_t *f = p + IWL_RX_DESC_SIZE_V1;
	uint32_t avail = len - IWL_RX_DESC_SIZE_V1;
	/* every frame handled below starts with a 24-byte header (management, data); shorter ones are control frames
	 * or junk, and the data path reads addr2 and the header before its own length checks */
	if (mpduLen > avail || mpduLen < 24)
		return;
	if ((status & (IWL_RX_MPDU_STATUS_CRC_OK | IWL_RX_MPDU_STATUS_OVERRUN_OK)) !=
	    (IWL_RX_MPDU_STATUS_CRC_OK | IWL_RX_MPDU_STATUS_OVERRUN_OK)) {
		stats.rxErrors++;
		return;
	}
	if (p[RX_MPDU_MAC_FLAGS2_OFF] & IWL_RX_MPDU_MFLG2_PAD) {
		/* the firmware put 2 bytes after the MAC header: take them out (header lengths here are 24 or 26) */
		uint32_t hl = ((f[0] & 0x0c) == 0x08 && (f[0] & 0x80)) ? 26 : 24;
		if (mpduLen < hl + 2 || mpduLen > sizeof rxPad)
			return;
		memcpy(rxPad, f, hl);
		memcpy(rxPad + hl, f + hl + 2, mpduLen - hl - 2);
		f = rxPad;
		mpduLen -= 2;
	}
	switch (f[0] & 0x0c) {
	case 0x00:
		handleMgmt(f, mpduLen, rssi, chan);
		break;
	case 0x08:
		if (linkState != kLinkDown && !memcmp(f + 10, cur.r.bssid, 6)) {
			cur.r.rssi = rssi;
			stats.rssi = rssi;
		}
		handleData(f, mpduLen, status);
		break;
	}
}

static uint32_t parseSecurity(const uint8_t *ies, uint32_t n, uint16_t cap)
{
	uint32_t sec = 0;
	for (uint32_t i = 0; i + 2 <= n && i + 2 + ies[i + 1] <= n; i += 2 + ies[i + 1]) {
		const uint8_t *e = ies + i;
		if (e[0] == 48 && e[1] >= 2) {
			/* RSN: look at the AKM suites */
			uint32_t o = 2 + 2 + 4, l = e[1] + 2;
			if (o + 2 > l) { sec |= kWiFiSecWPA2PSK; continue; }
			uint16_t np = le16(e + o); o += 2 + 4 * np;
			if (o + 2 > l) { sec |= kWiFiSecWPA2PSK; continue; }
			uint16_t na = le16(e + o); o += 2;
			for (uint16_t k = 0; k < na && o + 4 <= l; k++, o += 4) {
				if (e[o] == 0x00 && e[o + 1] == 0x0f && e[o + 2] == 0xac) {
					if (e[o + 3] == 2) sec |= kWiFiSecWPA2PSK;
					else if (e[o + 3] == 1) sec |= kWiFiSecWPA2Enterprise;
					else if (e[o + 3] == 8) sec |= kWiFiSecWPA3SAE;
				}
			}
		} else if (e[0] == 221 && e[1] >= 4 && e[2] == 0x00 && e[3] == 0x50 && e[4] == 0xf2 && e[5] == 1) {
			sec |= kWiFiSecWPAPSK;
		}
	}
	if (!sec && (cap & 0x0010))
		sec = kWiFiSecWEP;
	return sec;
}

void IwlBackend::handleMgmt(const uint8_t *f, uint32_t len, int8_t rssi, uint8_t channel)
{
	uint8_t sub = f[0] & 0xf0;
	if (len < 24)
		return;
	if (sub == 0x80 || sub == 0x50) {          /* beacon, probe response */
		if (len < 36)
			return;
		if (linkState != kLinkDown && !memcmp(f + 16, cur.r.bssid, 6)) {
			stats.beacons++;
			lastBeaconMs = nowMs();
			for (int i = 0; i < kMaxScan; i++)
				if (bss[i].valid && !memcmp(bss[i].r.bssid, cur.r.bssid, 6))
					bss[i].seenAt = lastBeaconMs;
			cur.r.rssi = rssi;
			stats.rssi = rssi;
		}
		if (!scanning)
			return;
		const uint8_t *ies = f + 36;
		uint32_t n = len - 36;
		WiFiScanResult r;
		bzero(&r, sizeof r);
		memcpy(r.bssid, f + 16, 6);
		memcpy(&r.tsf, f + 24, 8);
		r.beaconInterval = le16(f + 32);
		r.capability = le16(f + 34);
		r.channel = channel;
		r.band = channel <= 14 ? kWiFiBand2GHz : kWiFiBand5GHz;
		r.rssi = rssi;
		for (uint32_t i = 0; i + 2 <= n && i + 2 + ies[i + 1] <= n; i += 2 + ies[i + 1]) {
			if (ies[i] == 0 && ies[i + 1] <= kWiFiMaxSSID) {
				memcpy(r.ssid, ies + i + 2, ies[i + 1]);
				r.ssidLen = ies[i + 1];
			} else if (ies[i] == 3 && ies[i + 1] == 1) {
				r.channel = ies[i + 2];
			}
		}
		r.security = parseSecurity(ies, n, r.capability);
		/* keep it (replace the same BSSID, else a free or the oldest slot) */
		int slot = -1;
		uint64_t oldest = ~0ull;
		for (int i = 0; i < kMaxScan; i++) {
			if (bss[i].valid && !memcmp(bss[i].r.bssid, r.bssid, 6)) { slot = i; break; }
			if (!bss[i].valid) { if (oldest) { slot = i; oldest = 0; } }
			else if (oldest && bss[i].seenAt < oldest) { slot = i; oldest = bss[i].seenAt; }
		}
		Bss &b = bss[slot];
		b.valid = true;
		b.r = r;
		b.r.iesLen = n < sizeof b.ies ? n : sizeof b.ies;
		memcpy(b.ies, ies, b.r.iesLen);
		b.r.ies = b.ies;
		b.seenAt = nowMs();
		client->wifiScanResult(b.r);
		return;
	}
	/* frames from the AP we are joining */
	if (memcmp(f + 4, mac, 6) || memcmp(f + 16, cur.r.bssid, 6))
		return;
	if (sub == 0xb0 || sub == 0x10 || sub == 0x30) {   /* authentication, (re)association response */
		IOLockLock(evLock);
		mgmtLen = len < sizeof mgmtFrame ? len : sizeof mgmtFrame;
		memcpy(mgmtFrame, f, mgmtLen);
		events |= sub == 0xb0 ? EV_AUTH : EV_ASSOC;
		if (sub != 0xb0 && len >= 28 && le16(f + 26) == 0)
			assocDone = true;                       /* status 0: message 1 of the 4-way handshake follows */
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
	} else if (sub == 0xc0 || sub == 0xa0) {           /* deauthentication, disassociation */
		deauthReason = len >= 26 ? le16(f + 24) : 0;
		LOG("%s from %02x:%02x:%02x:%02x:%02x:%02x, reason %u", sub == 0xc0 ? "deauthenticated" : "disassociated",
		    f[10], f[11], f[12], f[13], f[14], f[15], deauthReason);
		post(EV_DEAUTH);
	}
}

/* a data frame from the AP: 802.11 header (+ CCMP header) + LLC/SNAP -> Ethernet II */
void IwlBackend::handleData(const uint8_t *f, uint32_t len, uint32_t status)
{
	uint8_t *const eth = rxEth;             /* gate-confined, like the rest of the RX path (see rxPad) */
	uint16_t fc = le16(f);
	bool qos = f[0] & 0x80;
	/* QoS data adds the QoS control field, and with the order bit set the HT control field after it */
	uint32_t hl = qos ? ((fc & 0x8000) ? 30 : 26) : 24;
	if (len < hl)
		return;
	/* neither fragments nor A-MSDUs are reassembled or split here (no HT is negotiated, so a conforming AP sends
	 * neither): drop them instead of reading one as a single MSDU, the mix-up the 2021 fragmentation and
	 * aggregation attacks rely on */
	if ((fc & 0x0400) || (le16(f + 22) & 0x000f) || (qos && (f[24] & 0x80))) {
		stats.rxDropped++;
		return;
	}
	/* FromDS only, and only while associated. The AP sends message 1 of the 4-way handshake right after its
	 * association response (the model: 20 ms), while we may still be telling the firmware about the
	 * association (MAC context, station, TLC), so EAPOL is taken from then on. */
	bool early = linkState < kLinkKeying;
	if ((fc & 0x0300) != 0x0200 || linkState == kLinkDown || (early && !assocDone))
		return;
	if (memcmp(f + 10, cur.r.bssid, 6))
		return;
	if (f[0] & 0x40)
		return;                                         /* null data: no payload */
	if (fc & 0x4000) {
		/* protected: the firmware decrypted it and left the CCMP header (MIC stripped) */
		if (!(status & IWL_RX_MPDU_STATUS_DECRYPTED) || !(status & IWL_RX_MPDU_STATUS_MIC_OK) || len < hl + 8) {
			stats.rxErrors++;
			return;
		}
		const uint8_t *ch = f + hl;
		/* per key (a rekeyed group key starts again from its RSC) and, within a key, per TID: PNs of different
		 * TIDs are not ordered among themselves, so one counter for all of them drops genuine frames */
		struct anx_ccmp_replay *rc = (f[4] & 1) ? &rxGtk[ch[3] >> 6] : &rxPtk;
		IOSimpleLockLock(pnLock);
		int fresh = anx_ccmp_replay_check(rc, anx_ccmp_replay_counter(f, len), anx_ccmp_hdr_pn(ch));
		IOSimpleLockUnlock(pnLock);
		if (!fresh) {
			stats.rxDropped++;                      /* replayed */
			return;
		}
		hl += 8;
	} else if (keysSet) {
		/* the port is protected: only EAPOL may come in clear */
		if (len < hl + 8 || f[hl + 6] != 0x88 || f[hl + 7] != 0x8e) {
			stats.rxDropped++;
			return;
		}
	}
	if (len < hl + 8 || f[hl] != 0xaa || f[hl + 1] != 0xaa || f[hl + 2] != 0x03)
		return;
	uint32_t payload = len - hl - 8;
	if (14 + payload > sizeof rxEth)
		return;
	memcpy(eth, f + 4, 6);                                  /* DA = addr1 */
	memcpy(eth + 6, f + 16, 6);                             /* SA = addr3 */
	memcpy(eth + 12, f + hl + 6, 2);
	memcpy(eth + 14, f + hl + 8, payload);
	if (eth[12] == 0x88 && eth[13] == 0x8e && externalSupplicant && early) {
		/* the front end's supplicant starts on kLinkKeying: hand this over right after that (join()) */
		IOLockLock(evLock);
		earlyEapolLen = 14 + payload <= sizeof earlyEapol ? 14 + payload : 0;
		if (earlyEapolLen)
			memcpy(earlyEapol, eth, earlyEapolLen);
		IOLockUnlock(evLock);
		return;
	}
	if (early && !(eth[12] == 0x88 && eth[13] == 0x8e))
		return;
	if (eth[12] == 0x88 && eth[13] == 0x8e && !externalSupplicant) {
		IOLockLock(evLock);
		eapolLen = payload < sizeof eapolFrame ? payload : sizeof eapolFrame;
		memcpy(eapolFrame, eth + 14, eapolLen);
		events |= EV_EAPOL;
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
		return;
	}
	if (linkState != kLinkUp && !(eth[12] == 0x88 && eth[13] == 0x8e))
		return;
	stats.rxPackets++;
	stats.rxBytes += 14 + payload;
	client->wifiRxPacket(eth, 14 + payload);
}

/* ---- TX on the data queue ------------------------------------------------------------------------------- */

int IwlBackend::sendFrame(const uint8_t *hdr, uint32_t hdrLen, const uint8_t *body, uint32_t bodyLen, bool encrypt,
    bool mgmt, bool tlcRate)
{
	if (dataQueue < 0)
		return kWiFiErrNotUp;
	uint32_t pad = (hdrLen & 3) ? 2 : 0;
	uint32_t total = 4 + sizeof(iwl_tx_cmd_gen2) + hdrLen + pad + bodyLen;
	if (total > kTxBufSize)
		return kWiFiErrInval;
	IOSimpleLockLock(txLock);
	if (((dataWrite + 1) & (kDataQueueSize - 1)) == dataRead) {
		IOSimpleLockUnlock(txLock);
		return kWiFiErrBusy;
	}
	uint32_t idx = dataWrite & (kDataQueueSize - 1);
	uint8_t *b = dataBuf.va + (size_t)idx * kTxBufSize;
	iwl_cmd_header *h = (iwl_cmd_header *)b;
	h->cmd = TX_CMD;
	h->group_id = 0;
	h->sequence = QUEUE_TO_SEQ(dataQueue) | INDEX_TO_SEQ(idx);
	iwl_tx_cmd_gen2 *tc = (iwl_tx_cmd_gen2 *)(b + 4);
	bzero(tc, sizeof *tc);
	tc->len = (uint16_t)(hdrLen + bodyLen);
	tc->offload_assist = (uint16_t)(((hdrLen / 2) << TX_CMD_OFFLD_MH_SIZE) | (pad ? (1u << TX_CMD_OFFLD_PAD) : 0));
	/* data frames once TLC is configured: the firmware's rate scaling picks the rate (no CMD_RATE, rate 0, as
	 * iwlmvm sends them); management and EAPOL frames: the basic rate from the TX command, 1 Mb/s CCK on 2.4 GHz,
	 * 6 Mb/s OFDM on 5 GHz */
	tlcRate = tlcRate && tlcSet && !mgmt;
	tc->flags = (tlcRate ? 0 : IWL_TX_FLAGS_CMD_RATE) | (encrypt ? 0 : IWL_TX_FLAGS_ENCRYPT_DIS) |
	    (mgmt ? IWL_TX_FLAGS_HIGH_PRI : 0);
	tc->rate_n_flags = tlcRate ? 0 : RATE_MCS_ANT_A_MSK |
	    (cur.r.channel > 14 ? RATE_MCS_MOD_TYPE_LEGACY_OFDM : RATE_MCS_MOD_TYPE_CCK);
	uint8_t *mh = b + 4 + sizeof *tc;
	memcpy(mh, hdr, hdrLen);
	/* non-QoS frames: we number them (the firmware numbers QoS data only) */
	wle16(mh + 22, (uint16_t)((txSeq++ & 0xfff) << 4));
	if (pad) { mh[hdrLen] = 0; mh[hdrLen + 1] = 0; }
	memcpy(mh + hdrLen + pad, body, bodyLen);

	iwl_tfh_tfd *tfd = (iwl_tfh_tfd *)dataTfd.va + idx;
	bzero(tfd, sizeof *tfd);
	tfd->num_tbs = 1;
	tfd->tbs[0].tb_len = (uint16_t)total;
	tfd->tbs[0].addr = dataBuf.pa + (uint64_t)idx * kTxBufSize;
	/* byte count table entry (22000: length in dwords, fetch chunks in the top bits) */
	((uint16_t *)dataBc.va)[idx] = (uint16_t)(((total + 3) / 4) | (((total + 63) / 64 - 1) << 12));
	dataWrite++;
	__sync_synchronize();
	wr(HBUS_TARG_WRPTR, ((uint32_t)dataQueue << 16) | (dataWrite & (kDataQueueSize - 1)));
	IOSimpleLockUnlock(txLock);
	return kWiFiOK;
}

int IwlBackend::tx(const void *frame, size_t len)
{
	const uint8_t *eth = (const uint8_t *)frame;
	if (len < 14)
		return kWiFiErrInval;
	bool eapol = eth[12] == 0x88 && eth[13] == 0x8e;
	if (linkState != kLinkUp && !(eapol && linkState == kLinkKeying))
		return kWiFiErrNotUp;
	uint8_t hdr[24];
	uint8_t body[2400];
	if (len - 14 + 8 > sizeof body)
		return kWiFiErrInval;
	wle16(hdr, 0x0108);                     /* data, ToDS */
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);        /* RA = the AP */
	memcpy(hdr + 10, mac, 6);               /* TA = us (the frame's source must be us) */
	memcpy(hdr + 16, eth, 6);               /* DA */
	static const uint8_t snap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
	memcpy(body, snap, 6);
	memcpy(body + 6, eth + 12, 2);
	memcpy(body + 8, eth + 14, len - 14);
	/* keysSet goes true only once the pairwise key is installed, after message 4 left: from then on EAPOL too is
	 * encrypted (the group key handshake) */
	int r = sendFrame(hdr, 24, body, (uint32_t)(len - 14 + 8), keysSet, false, !eapol);
	if (r == kWiFiErrBusy) {
		IOSimpleLockLock(txLock);
		/* a TX response may have come in since sendFrame looked: then there is room already */
		bool full = ((dataWrite + 1) & (kDataQueueSize - 1)) == dataRead;
		if (full) {
			txFull = true;
			txFullCount++;
		}
		IOSimpleLockUnlock(txLock);
		if (!full)
			client->wifiTxSpace();
		return r;
	}
	if (r == kWiFiOK) {
		stats.txPackets++;
		stats.txBytes += len;
	}
	return r;
}

int IwlBackend::sendEapol(const uint8_t *eapol, size_t len)
{
	uint8_t eth[14 + 512];
	if (len > 512)
		return kWiFiErrInval;
	memcpy(eth, cur.r.bssid, 6);
	memcpy(eth + 6, mac, 6);
	eth[12] = 0x88; eth[13] = 0x8e;
	memcpy(eth + 14, eapol, len);
	uint8_t hdr[24], body[8 + 512];
	wle16(hdr, 0x0108);
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);
	memcpy(hdr + 10, mac, 6);
	memcpy(hdr + 16, cur.r.bssid, 6);
	static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };
	memcpy(body, snap, 8);
	memcpy(body + 8, eapol, len);
	/* EAPOL of the 4-way handshake goes out unencrypted (the PTK is installed after message 4); later ones (the
	 * group key handshake) are protected with the PTK, as 802.11 wants once a pairwise key is in place */
	return sendFrame(hdr, 24, body, (uint32_t)(8 + len), keysSet, true);
}

/* ---- firmware operation ---------------------------------------------------------------------------------- */

/* iwl_run_unified_mvm_ucode + the parts of iwl_mvm_up this device needs */
int IwlBackend::fwInit()
{
	if (!(waitEvents(EV_ALIVE | EV_FW_ERROR, 2000) & EV_ALIVE)) {
		LOG("no ALIVE from the firmware (GP_CNTRL 0x%08x, HW causes 0x%08x)", rd(CSR_GP_CNTRL),
		    rd(CSR_MSIX_HW_INT_CAUSES_AD));
		return kWiFiErrIO;
	}
	iwl_init_extended_cfg_cmd ext = { IWL_BIT(IWL_INIT_NVM) };
	int r = sendCmd(WIDE_ID(SYSTEM_GROUP, INIT_EXTENDED_CFG_CMD), 0, &ext, sizeof ext);
	if (r) return r;
	uint32_t zero = 0;
	r = sendCmd(WIDE_ID(REGULATORY_AND_NVM_GROUP, NVM_ACCESS_COMPLETE), 0, &zero, sizeof zero);
	if (r) return r;
	if (!(waitEvents(EV_INIT_COMPLETE, 2000) & EV_INIT_COMPLETE)) {
		LOG("no INIT_COMPLETE");
		return kWiFiErrIO;
	}
	iwl_nvm_get_info gi = { 0 };
	iwl_nvm_get_info_rsp_v4 nvm;
	uint32_t n = sizeof nvm;
	bzero(&nvm, sizeof nvm);
	r = sendCmd(WIDE_ID(REGULATORY_AND_NVM_GROUP, NVM_GET_INFO), 0, &gi, sizeof gi, &nvm, &n);
	if (r) return r;
	if (n < 24) {
		LOG("NVM_GET_INFO: short answer (%u bytes)", n);
		return kWiFiErrIO;
	}
	validTx = nvm.valid_tx_ant ? nvm.valid_tx_ant : 1;
	validRx = nvm.valid_rx_ant ? nvm.valid_rx_ant : 1;
	/* the address: CSR strap, else OTP (iwl_set_hw_address_from_csr); bytes 3..0 in the first word */
	uint32_t a0 = rd(CSR_MAC_ADDR0_STRAP), a1 = rd(CSR_MAC_ADDR1_STRAP);
	if ((!a0 && !a1) || (a0 == 0xffffffff)) {
		a0 = rd(CSR_MAC_ADDR0_OTP);
		a1 = rd(CSR_MAC_ADDR1_OTP);
	}
	mac[0] = a0 >> 24; mac[1] = a0 >> 16; mac[2] = a0 >> 8; mac[3] = a0; mac[4] = a1 >> 8; mac[5] = a1;
	memcpy(permMac, mac, 6);
	LOG("NVM version 0x%04x, SKU 0x%x, tx/rx antennas 0x%x/0x%x, %u channels, LAR %s, MAC %02x:%02x:%02x:%02x:%02x:%02x",
	    nvm.nvm_version, nvm.mac_sku_flags, validTx, validRx, nvm.n_channels, nvm.lar_enabled ? "on" : "off",
	    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

	if (userMacSet) {
		memcpy(mac, userMac, 6);
		LOG("station address %02x:%02x:%02x:%02x:%02x:%02x (set by the client)", mac[0], mac[1], mac[2], mac[3],
		    mac[4], mac[5]);
	}

	iwl_tx_ant_cfg_cmd ant = { validTx };
	sendCmd(TX_ANT_CONFIGURATION_CMD, 0, &ant, sizeof ant);
	iwl_phy_cfg_cmd_v3 phy;
	bzero(&phy, sizeof phy);
	phy.phy_cfg = fw.phy_sku;
	sendCmd(PHY_CONFIGURATION_CMD, 0, &phy, sizeof phy);

	/* The rest of the runtime set-up that iwlmvm's iwl_mvm_up() and OpenBSD's iwx_init_hw() send after the
	 * firmware is up. The model accepts these without needing them; real firmware expects them. BT coex goes
	 * Wi-Fi only (no BT shared antenna). SoC config is the discrete case (AX200 is a discrete part, no crystal
	 * latency). Device power is CAM (no power save; flags 0). Reduced scan config gives the chains only (v5:
	 * no broadcast station). Beacon filtering is off (all zero), because beacon loss is timed from received
	 * beacons. A refusal is logged, not fatal. */
	iwl_bt_coex_cmd bt = { BT_COEX_WIFI, 0 };
	iwl_soc_configuration_cmd soc = { SOC_CONFIG_CMD_FLAGS_DISCRETE, 0 };
	iwl_device_power_cmd pw = { 0, 0 };
	iwl_scan_config_v5 sc;
	bzero(&sc, sizeof sc);
	sc.tx_chains = validTx;
	sc.rx_chains = validRx;
	iwl_beacon_filter_cmd bf;
	bzero(&bf, sizeof bf);
	struct { const char *what; uint16_t id; const void *d; uint32_t n; } setup[] = {
		{ "BT coex", BT_CONFIG, &bt, sizeof bt },
		{ "SoC config", WIDE_ID(SYSTEM_GROUP, SOC_CONFIGURATION_CMD), &soc, sizeof soc },
		{ "device power", DEVICE_POWER_CMD, &pw, sizeof pw },
		{ "scan config", WIDE_ID(LONG_GROUP, SCAN_CFG_CMD), &sc, sizeof sc },
		{ "beacon filter", REPLY_BEACON_FILTERING_CMD, &bf, sizeof bf },
	};
	int bad = 0;
	for (auto &c : setup) {
		int rc = sendCmd(c.id, 0, c.d, c.n);
		if (rc) {
			LOG("%s refused by the firmware (%d): continuing", c.what, rc);
			bad++;
		}
	}
	LOG("runtime set-up sent (%d refused)", bad);

	/* LAR (location-aware regulatory, set in most cards' NVM): the firmware keeps TX off and only scans
	 * passively until it has a country; like iwlmvm's iwl_mvm_init_mcc and iwx's iwx_send_update_mcc_cmd, ask
	 * for "ZZ" (world) with source GET_CURRENT, which lets the firmware keep what it knows (BIOS, beacons) */
	if (nvm.lar_enabled) {
		iwl_mcc_update_cmd mc;
		bzero(&mc, sizeof mc);
		mc.mcc = (uint16_t)('Z' << 8 | 'Z');
		mc.source_id = (fw.api[IWL_UCODE_TLV_API_WIFI_MCC_UPDATE / 32] &
		    (1u << (IWL_UCODE_TLV_API_WIFI_MCC_UPDATE % 32))) ? MCC_SOURCE_GET_CURRENT : MCC_SOURCE_OLD_FW;
		uint8_t rsp[sizeof(iwl_mcc_update_resp_v4) + 4 * 64];
		uint32_t n = sizeof rsp;
		int rc = sendCmd(MCC_UPDATE_CMD, 0, &mc, sizeof mc, rsp, &n);
		if (rc || n < sizeof(iwl_mcc_update_resp_v4)) {
			LOG("LAR: MCC update failed (%d, %u bytes): scans may stay passive", rc, n);
		} else {
			const iwl_mcc_update_resp_v4 *mr = (const iwl_mcc_update_resp_v4 *)rsp;
			LOG("LAR: regulatory domain \"%c%c\" (status %u, source 0x%x), %u channels", mr->mcc >> 8,
			    mr->mcc & 0xff, mr->status, mr->source_id, mr->n_channels);
		}
	}
	return kWiFiOK;
}

int IwlBackend::powerOn()
{
	if (up)
		return kWiFiOK;
	if (!fwParsed)
		return kWiFiErrIO;
	if (irq)
		irq->enable();
	poller->setTimeoutMS(5);
	IOLockLock(evLock);
	events = 0;
	IOLockUnlock(evLock);
	if (!transInit()) {
		transStop();
		return kWiFiErrIO;
	}
	int r = fwInit();
	if (r) {
		transStop();
		return r;
	}
	up = true;
	return kWiFiOK;
}

void IwlBackend::powerOff()
{
	if (!up)
		return;
	/* no new work for the control thread; let a scan or join in progress finish against a live device */
	up = false;
	__sync_synchronize();
	for (int i = 0; i < 600 && ctlBusy; i++)
		IOSleep(10);
	if (ctlBusy)
		LOG("power off: the control thread is still busy");
	if (linkState != kLinkDown) {
		if (dataQueue >= 0)
			doDisconnect(3 /* leaving */, true);
		setLink(kLinkDown, 3);
	}
	transStop();
	tlcSet = false;
	scanning = false;
	if (irq)
		irq->disable();
	staAdded = macAdded = phyAdded = bound = keysSet = false;
}

void IwlBackend::getCapabilities(WiFiCapabilities *c) const
{
	bzero(c, sizeof *c);
	memcpy(c->mac, mac, 6);
	c->bands = (1 << kWiFiBand2GHz) | (1 << kWiFiBand5GHz);
	c->securities = kWiFiSecOpen | kWiFiSecWPA2PSK;
	c->flags = kCapHardwareCrypto | kCapInternalSupplicant | kCapExternalSupplicant;
	c->maxScanSSIDs = 1;
	strlcpy(c->chip, "Intel Wi-Fi 6 AX200", sizeof c->chip);
	snprintf(c->firmware, sizeof c->firmware, "%s", fw.name);
}

/* ---- scan ------------------------------------------------------------------------------------------------- */

int IwlBackend::doScan(const WiFiScanRequest &q)
{
	/* scanCmd has no lock: one scan at a time, built on the control thread only */
	if (current_thread() != ctlThread) {
		if (!scanThreadWarned) {
			scanThreadWarned = true;
			LOG("BUG: scan started off the control thread: refused");
		}
		return kWiFiErrBusy;
	}
	iwl_scan_req_umac_v17 &s = scanCmd;
	uint64_t scanStart = nowMs();
	bzero(&s, sizeof s);
	scanUid = (scanUid + 1) & 0xff;
	s.uid = scanUid;
	s.ooc_priority = 2;                  /* IWL_SCAN_PRIORITY_EXT_6 */
	s.general_params.flags = IWL_UMAC_SCAN_GEN_FLAGS_V2_PASS_ALL | IWL_UMAC_SCAN_GEN_FLAGS_V2_NTFY_ITER_COMPLETE |
	    (q.passive ? IWL_UMAC_SCAN_GEN_FLAGS_V2_FORCE_PASSIVE : 0);
	s.general_params.active_dwell[0] = s.general_params.active_dwell[1] = 10;
	s.general_params.passive_dwell[0] = s.general_params.passive_dwell[1] = 110;
	s.general_params.num_of_fragments[0] = s.general_params.num_of_fragments[1] = 1;
	s.general_params.scan_start_mac_or_link_id = kMacId;
	int n = 0;
	auto addChan = [&](uint8_t ch) {
		if (n >= SCAN_MAX_NUM_CHANS_V3) return;
		iwl_scan_channel_cfg_umac &c = s.channel_params.channel_config[n++];
		c.channel_num = ch;
		c.band = ch <= 14 ? PHY_BAND_24 : PHY_BAND_5;
		/* bit 0: send the probe of direct_scan[0] here (the SSID bitmap iwlmvm puts in every channel's flags,
		 * iwl_mvm_umac_scan_cfg_channels_v7). Without it no directed probe goes out, so a hidden network is
		 * never found (the model checks this) */
		c.flags = ((uint32_t)c.band << IWL_CHAN_CFG_FLAGS_BAND_POS) | (q.passive ? 0 : 1u);
		c.iter_count = 1;
		c.iter_interval = 0;
	};
	if (q.nChannels) {
		for (int i = 0; i < q.nChannels && i < kWiFiMaxScanChannels; i++)
			addChan(q.channels[i]);
	} else {
		for (uint8_t ch = 1; ch <= 13; ch++)
			addChan(ch);
		static const uint8_t ch5[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132,
		    136, 140, 144, 149, 153, 157, 161, 165 };
		for (uint8_t ch : ch5)
			addChan(ch);
	}
	s.channel_params.count = (uint8_t)n;
	s.periodic_params.schedule[0].iter_count = 1;
	if (q.ssidLen && q.ssidLen <= 32) {
		s.probe_params.direct_scan[0].id = 0;
		s.probe_params.direct_scan[0].len = q.ssidLen;
		memcpy(s.probe_params.direct_scan[0].ssid, q.ssid, q.ssidLen);
	}
	/* the probe request template: header with our address, then the SSID and rates elements */
	{
		uint8_t *t = s.probe_params.preq.buf;
		uint32_t o = 0;
		wle16(t, 0x0040);                 /* probe request */
		memset(t + 4, 0xff, 6);
		memcpy(t + 10, mac, 6);
		memset(t + 16, 0xff, 6);
		o = 24;
		s.probe_params.preq.mac_header.offset = 0;
		s.probe_params.preq.mac_header.len = (uint16_t)o;
		t[o++] = 0; t[o++] = 0;           /* wildcard SSID (the firmware inserts the direct ones) */
		static const uint8_t rates24[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
		s.probe_params.preq.band_data[0].offset = (uint16_t)o;
		memcpy(t + o, rates24, sizeof rates24);
		o += sizeof rates24;
		s.probe_params.preq.band_data[0].len = sizeof rates24;
		static const uint8_t rates5[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
		s.probe_params.preq.band_data[1].offset = (uint16_t)o;
		memcpy(t + o, rates5, sizeof rates5);
		o += sizeof rates5;
		s.probe_params.preq.band_data[1].len = sizeof rates5;
	}
	scanning = true;
	IOLockLock(evLock);
	events &= ~EV_SCAN_DONE;
	IOLockUnlock(evLock);
	int r = sendCmd(WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC), 15, &s, sizeof s);
	if (r) {
		scanning = false;
		return r;
	}
	uint32_t got = waitEvents(EV_SCAN_DONE | EV_QUIT, 10000);
	scanning = false;
	if (!(got & EV_SCAN_DONE)) {
		iwl_umac_scan_abort ab = { scanUid, 0 };
		sendCmd(WIDE_ID(LONG_GROUP, SCAN_ABORT_UMAC), 0, &ab, sizeof ab);
		return kWiFiErrTimeout;
	}
	int found = 0;
	for (int i = 0; i < kMaxScan; i++)
		if (bss[i].valid && bss[i].seenAt >= scanStart) found++;
	LOG("scan %u done: %d networks seen", scanUid, found);
	for (int i = 0; i < kMaxScan; i++)
		if (bss[i].valid && bss[i].seenAt >= scanStart)
			LOG("  %02x:%02x:%02x:%02x:%02x:%02x ch %u %d dBm sec 0x%x \"%.*s\"", bss[i].r.bssid[0],
			    bss[i].r.bssid[1], bss[i].r.bssid[2], bss[i].r.bssid[3], bss[i].r.bssid[4], bss[i].r.bssid[5],
			    bss[i].r.channel, bss[i].r.rssi, bss[i].r.security, bss[i].r.ssidLen, (const char *)bss[i].r.ssid);
	return kWiFiOK;
}

/* ---- join ------------------------------------------------------------------------------------------------- */

int IwlBackend::addContexts(const Bss &b)
{
	int r;
	iwl_phy_context_cmd phy;
	bzero(&phy, sizeof phy);
	phy.id_and_color = kPhyId;
	phy.action = phyAdded ? FW_CTXT_ACTION_MODIFY : FW_CTXT_ACTION_ADD;
	phy.ci.channel = b.r.channel;
	phy.ci.band = b.r.channel <= 14 ? PHY_BAND_24 : PHY_BAND_5;
	phy.ci.width = IWL_PHY_CHANNEL_MODE20;
	phy.ci.ctrl_pos = IWL_PHY_CTRL_POS_ABOVE;
	phy.lmac_id = b.r.channel <= 14 ? 0 : 1;   /* LMAC 0 serves 2.4 GHz on CDB devices; one LMAC here anyway */
	phy.lmac_id = 0;
	if ((r = sendCmd(PHY_CONTEXT_CMD, 4, &phy, sizeof phy))) return r;
	phyAdded = true;

	iwl_mac_ctx_cmd m;
	bzero(&m, sizeof m);
	m.id_and_color = kMacId;
	m.action = macAdded ? FW_CTXT_ACTION_MODIFY : FW_CTXT_ACTION_ADD;
	m.mac_type = FW_MAC_TYPE_BSS_STA;
	memcpy(m.node_addr, mac, 6);
	memcpy(m.bssid_addr, b.r.bssid, 6);
	m.cck_rates = 0xf;                 /* 1, 2, 5.5, 11 */
	m.ofdm_rates = 0xff;               /* 6 .. 54 */
	m.short_slot = (b.r.capability & 0x0400) ? MAC_FLG_SHORT_SLOT : 0;
	m.filter_flags = MAC_FILTER_IN_BEACON | MAC_FILTER_ACCEPT_GRP;
	for (int i = 0; i < 4; i++) {
		m.ac[i].cw_min = 15; m.ac[i].cw_max = 1023; m.ac[i].aifsn = 2; m.ac[i].fifos_mask = 1u << i;
	}
	m.sta.bi = b.r.beaconInterval;
	m.sta.dtim_interval = b.r.beaconInterval;
	m.sta.listen_interval = 10;
	if ((r = sendCmd(MAC_CONTEXT_CMD, 0, &m, sizeof m))) return r;
	macAdded = true;

	if (!bound) {
		iwl_binding_cmd bc;
		bzero(&bc, sizeof bc);
		bc.id_and_color = kPhyId;
		bc.action = FW_CTXT_ACTION_ADD;
		bc.macs[0] = kMacId;
		bc.macs[1] = bc.macs[2] = FW_CTXT_INVALID;
		bc.phy = kPhyId;
		bc.lmac_id = 0;
		if ((r = sendCmd(BINDING_CONTEXT_CMD, 0, &bc, sizeof bc))) return r;
		bound = true;
	}
	return kWiFiOK;
}

int IwlBackend::addStation(bool assoc)
{
	iwl_mvm_add_sta_cmd a;
	bzero(&a, sizeof a);
	a.add_modify = staAdded ? STA_MODE_MODIFY : STA_MODE_ADD;
	a.mac_id_n_color = kMacId;
	memcpy(a.addr, cur.r.bssid, 6);
	a.sta_id = kStaId;
	a.station_type = IWL_STA_LINK;
	a.station_flags_msk = 0;
	a.assoc_id = assoc ? aid : 0;
	a.tid_disable_tx = 0xffff & ~(1u << IWL_MGMT_TID);
	int r = sendCmd(ADD_STA, 12, &a, sizeof a);
	if (!r)
		staAdded = true;
	return r;
}

int IwlBackend::addDataQueue()
{
	if (dataQueue >= 0)
		return kWiFiOK;
	if (!dataTfd.va && (!allocDma(dataTfd, kDataQueueSize * sizeof(iwl_tfh_tfd)) || !allocDma(dataBc, 4096) ||
	    !allocDma(dataBuf, (size_t)kDataQueueSize * kTxBufSize)))
		return kWiFiErrNoMem;
	bzero(dataTfd.va, dataTfd.len);
	iwl_scd_queue_cfg_cmd q;
	bzero(&q, sizeof q);
	q.operation = IWL_SCD_QUEUE_ADD;
	q.u.add.sta_mask = 1u << kStaId;
	q.u.add.tid = IWL_MGMT_TID;          /* non-QoS data and management (the AP has no QoS) */
	q.u.add.cb_size = 5;                 /* TFD_QUEUE_CB_SIZE(256) = log2(256) - 3 */
	q.u.add.bc_dram_addr = dataBc.pa;
	q.u.add.tfdq_dram_addr = dataTfd.pa;
	iwl_tx_queue_cfg_rsp rsp;
	uint32_t n = sizeof rsp;
	bzero(&rsp, sizeof rsp);
	int r = sendCmd(WIDE_ID(DATA_PATH_GROUP, SCD_QUEUE_CONFIG_CMD), 3, &q, sizeof q, &rsp, &n);
	if (r) return r;
	if (n < sizeof rsp || rsp.flags || rsp.queue_number == 0 || rsp.queue_number >= 512) {
		LOG("SCD_QUEUE_CONFIG: no queue (%u bytes, queue %u flags 0x%x)", n, rsp.queue_number, rsp.flags);
		return kWiFiErrIO;
	}
	IOSimpleLockLock(txLock);
	dataQueue = rsp.queue_number;
	dataWrite = dataRead = rsp.write_pointer & (kDataQueueSize - 1);
	IOSimpleLockUnlock(txLock);
	LOG("data queue %d for station %d (TID %d)", dataQueue, kStaId, IWL_MGMT_TID);
	return kWiFiOK;
}

int IwlBackend::installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc)
{
	iwl_sec_key_cmd k;
	bzero(&k, sizeof k);
	k.action = FW_CTXT_ACTION_ADD;
	k.u.add.sta_mask = 1u << kStaId;
	k.u.add.key_id = idx;
	k.u.add.key_flags = IWL_SEC_KEY_FLAG_CIPHER_CCMP | (pairwise ? 0 : IWL_SEC_KEY_FLAG_MCAST_KEY);
	memcpy(k.u.add.key, key, len > 32 ? 32 : len);
	if (rsc)
		memcpy(&k.u.add.rx_seq, rsc, 6);
	/* a new key starts its packet numbers again, on every TID: a pairwise key (first, or a rekey) from 0, a
	 * group key from the RSC the AP gave with it */
	IOSimpleLockLock(pnLock);
	if (pairwise)
		anx_ccmp_replay_reset(&rxPtk, 0);
	else
		anx_ccmp_replay_reset(&rxGtk[idx & 3], rsc ? anx_ccmp_pn_le(rsc) : 0);
	IOSimpleLockUnlock(pnLock);
	int r = sendCmd(WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD), 1, &k, sizeof k);
	LOG("%s key %u installed in the firmware (%s)", pairwise ? "pairwise" : "group", idx, r ? "failed" : "ok");
	return r;
}

int IwlBackend::sendAuth()
{
	uint8_t hdr[24], body[6];
	wle16(hdr, 0x00b0);
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);
	memcpy(hdr + 10, mac, 6);
	memcpy(hdr + 16, cur.r.bssid, 6);
	wle16(body, 0);                          /* open system */
	wle16(body + 2, 1);                      /* transaction 1 */
	wle16(body + 4, 0);
	return sendFrame(hdr, 24, body, 6, false, true);
}

int IwlBackend::sendAssoc(const WiFiJoinParams &p)
{
	uint8_t hdr[24], body[256];
	uint32_t o = 0;
	wle16(hdr, 0x0000);                      /* association request */
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);
	memcpy(hdr + 10, mac, 6);
	memcpy(hdr + 16, cur.r.bssid, 6);
	uint16_t cap = 0x0001 | (cur.r.capability & 0x0420) | ((p.security != kWiFiSecOpen) ? 0x0010 : 0);
	wle16(body, cap);
	wle16(body + 2, 10);                     /* listen interval */
	o = 4;
	body[o++] = 0; body[o++] = cur.r.ssidLen;
	memcpy(body + o, cur.r.ssid, cur.r.ssidLen); o += cur.r.ssidLen;
	if (cur.r.channel <= 14) {
		static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 50, 4, 0x30, 0x48, 0x60, 0x6c };
		memcpy(body + o, rates, sizeof rates); o += sizeof rates;
	} else {
		static const uint8_t rates[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
		memcpy(body + o, rates, sizeof rates); o += sizeof rates;
	}
	if (p.security == kWiFiSecWPA2PSK && !(p.flags & kJoinExternalSupplicant)) {
		memcpy(body + o, wpa.ie, wpa.ie_len); o += wpa.ie_len;
	}
	if (p.extraIEs && p.extraIEsLen && o + p.extraIEsLen <= sizeof body) {
		memcpy(body + o, p.extraIEs, p.extraIEsLen); o += p.extraIEsLen;
	}
	return sendFrame(hdr, 24, body, o, false, true);
}

const Bss *IwlBackend::findBss(const WiFiJoinParams &p)
{
	static const uint8_t zero[6] = {};
	const Bss *best = nullptr;
	for (int i = 0; i < kMaxScan; i++) {
		const Bss &b = bss[i];
		if (!b.valid || b.r.ssidLen != p.ssidLen || memcmp(b.r.ssid, p.ssid, p.ssidLen))
			continue;
		/* an old entry may be an AP that has gone: join() rescans instead of authenticating into the void */
		if (nowMs() - b.seenAt > kBssMaxAgeMs)
			continue;
		if (memcmp(p.bssid, zero, 6) && memcmp(p.bssid, b.r.bssid, 6))
			continue;
		if (!best || b.r.rssi > best->r.rssi)
			best = &b;
	}
	return best;
}

/* rate scaling in the firmware (TLC_MNG_CONFIG v4, as iwlmvm's rs-fw.c fills it for a non-HT station): the AP's
 * legacy rates from its Supported Rates and Extended Supported Rates elements, 20 MHz, both chains */
void IwlBackend::configureTlc()
{
	static const struct { uint8_t rate; uint8_t idx; } map[] = {
		{ 2, IWL_RATE_1M_INDEX }, { 4, IWL_RATE_2M_INDEX }, { 11, IWL_RATE_5M_INDEX }, { 22, IWL_RATE_11M_INDEX },
		{ 12, IWL_RATE_6M_INDEX }, { 18, IWL_RATE_9M_INDEX }, { 24, IWL_RATE_12M_INDEX }, { 36, IWL_RATE_18M_INDEX },
		{ 48, IWL_RATE_24M_INDEX }, { 72, IWL_RATE_36M_INDEX }, { 96, IWL_RATE_48M_INDEX }, { 108, IWL_RATE_54M_INDEX },
	};
	uint16_t supp = 0;
	const uint8_t *ies = cur.ies;
	uint32_t n = cur.r.iesLen;
	for (uint32_t i = 0; i + 2 <= n && i + 2 + ies[i + 1] <= n; i += 2 + ies[i + 1]) {
		if (ies[i] != 1 && ies[i] != 50)
			continue;
		for (uint32_t j = 0; j < ies[i + 1]; j++)
			for (const auto &m : map)
				if ((ies[i + 2 + j] & 0x7f) == m.rate)
					supp |= 1u << m.idx;
	}
	if (cur.r.channel > 14)
		supp &= ~0xfu;                  /* no CCK on 5 GHz */
	if (!supp) {
		LOG("TLC: the AP lists no rates we know; staying on the basic rate");
		return;
	}
	iwl_tlc_config_cmd_v4 c;
	bzero(&c, sizeof c);
	c.sta_id = kStaId;
	c.max_ch_width = IWL_TLC_MNG_CH_WIDTH_20MHZ;
	c.mode = IWL_TLC_MNG_MODE_NON_HT;
	c.chains = ((validTx & 1) ? IWL_TLC_MNG_CHAIN_A_MSK : 0) | ((validTx & 2) ? IWL_TLC_MNG_CHAIN_B_MSK : 0);
	if (!c.chains)
		c.chains = IWL_TLC_MNG_CHAIN_A_MSK;
	c.non_ht_rates = supp;
	int r = sendCmd(WIDE_ID(DATA_PATH_GROUP, TLC_MNG_CONFIG_CMD), 4, &c, sizeof c);
	tlcSet = (r == kWiFiOK);
	LOG("TLC: legacy rates 0x%03x, chains 0x%x: %s", supp, c.chains, tlcSet ? "the firmware picks data rates" :
	    "refused, staying on the basic rate");
}

void IwlBackend::setLink(uint32_t state, int reason)
{
	if (linkState == state)
		return;
	linkState = state;
	if (state == kLinkUp)
		lastBeaconMs = nowMs();
	if (state == kLinkKeying)
		keyingSince = nowMs();
	client->wifiLinkChanged(state, reason);
}

int IwlBackend::doJoin(const WiFiJoinParams &p)
{
	if (linkState != kLinkDown)
		doDisconnect(3 /* leaving */, true);
	const Bss *b = findBss(p);
	if (!b) {
		WiFiScanRequest q;
		bzero(&q, sizeof q);
		memcpy(q.ssid, p.ssid, p.ssidLen);
		q.ssidLen = p.ssidLen;
		if (p.channel) { q.nChannels = 1; q.channels[0] = p.channel; }
		doScan(q);
		client->wifiScanDone(0);
		b = findBss(p);
	}
	if (!b) {
		LOG("join: \"%.*s\" not found", p.ssidLen, (const char *)p.ssid);
		return kWiFiErrNotFound;
	}
	if (p.security != kWiFiSecOpen && p.security != kWiFiSecWPA2PSK)
		return kWiFiErrUnsupported;
	cur = *b;
	cur.r.ies = nullptr;
	externalSupplicant = (p.flags & kJoinExternalSupplicant) != 0;
	keysSet = false;
	IOSimpleLockLock(pnLock);
	anx_ccmp_replay_reset(&rxPtk, 0);
	for (auto &g : rxGtk)
		anx_ccmp_replay_reset(&g, 0);
	IOSimpleLockUnlock(pnLock);
	if (p.security == kWiFiSecWPA2PSK && !externalSupplicant) {
		memcpy(wpa.spa, mac, 6);
		if (p.hasPMK) {
			memcpy(wpa.pmk, p.pmk, 32);
		} else if (anx_wpa_pmk_from_passphrase(wpa.pmk, p.passphrase, p.ssid, p.ssidLen)) {
			LOG("join: the passphrase must be 8 to 63 characters");
			return kWiFiErrInval;
		}
		read_random(wpa.snonce, sizeof wpa.snonce);
		anx_wpa_default_ie(&wpa);
		anx_wpa_reset(&wpa, cur.r.bssid);
	}
	LOG("joining \"%.*s\" %02x:%02x:%02x:%02x:%02x:%02x on channel %u (%s)", cur.r.ssidLen, (const char *)cur.r.ssid,
	    cur.r.bssid[0], cur.r.bssid[1], cur.r.bssid[2], cur.r.bssid[3], cur.r.bssid[4], cur.r.bssid[5], cur.r.channel,
	    p.security == kWiFiSecOpen ? "open" : "WPA2-PSK");
	setLink(kLinkAssociating, 0);

	int r;
	if ((r = addContexts(cur)) || (r = addStation(false)) || (r = addDataQueue())) {
		LOG("join: firmware setup failed (%d)", r);
		doDisconnect(1, false);
		return r;
	}
	/* stay on the channel for the exchange (iwl_mvm_protect_assoc / session protection) */
	iwl_mvm_session_prot_cmd sp;
	bzero(&sp, sizeof sp);
	sp.id_and_color = kMacId;
	sp.action = FW_CTXT_ACTION_ADD;
	sp.conf_id = SESSION_PROTECT_CONF_ASSOC;
	sp.duration_tu = 900;
	IOLockLock(evLock);
	events &= ~(EV_SESSION_START | EV_AUTH | EV_ASSOC | EV_EAPOL | EV_DEAUTH);
	assocDone = false;
	earlyEapolLen = 0;
	IOLockUnlock(evLock);
	if ((r = sendCmd(WIDE_ID(MAC_CONF_GROUP, SESSION_PROTECTION_CMD), 1, &sp, sizeof sp)) ||
	    !(waitEvents(EV_SESSION_START, 1000) & EV_SESSION_START))
		LOG("join: no session protection start (%d), going on", r);

	/* authentication: open system */
	bool ok = false;
	for (int attempt = 0; attempt < 3 && !ok; attempt++) {
		sendAuth();
		if (waitEvents(EV_AUTH, 300) & EV_AUTH) {
			IOLockLock(evLock);
			uint16_t alg = mgmtLen >= 30 ? le16(mgmtFrame + 24) : 0xffff;
			uint16_t trans = mgmtLen >= 30 ? le16(mgmtFrame + 26) : 0;
			uint16_t st = mgmtLen >= 30 ? le16(mgmtFrame + 28) : 0xffff;
			IOLockUnlock(evLock);
			if (alg == 0 && trans == 2 && st == 0)
				ok = true;
			else {
				LOG("authentication refused (algorithm %u, status %u)", alg, st);
				doDisconnect(1, false);
				return kWiFiErrAuth;
			}
		}
	}
	if (!ok) {
		LOG("authentication timed out");
		forgetBss(cur.r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	LOG("authenticated");
	ok = false;
	for (int attempt = 0; attempt < 3 && !ok; attempt++) {
		sendAssoc(p);
		if (waitEvents(EV_ASSOC, 300) & EV_ASSOC) {
			IOLockLock(evLock);
			uint16_t st = mgmtLen >= 30 ? le16(mgmtFrame + 26) : 0xffff;
			aid = mgmtLen >= 30 ? (le16(mgmtFrame + 28) & 0x3fff) : 0;
			IOLockUnlock(evLock);
			if (st != 0) {
				LOG("association refused (status %u)", st);
				doDisconnect(1, false);
				return kWiFiErrAuth;
			}
			ok = true;
		}
	}
	if (!ok) {
		LOG("association timed out");
		forgetBss(cur.r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	LOG("associated, AID %u", aid);
	assocDone = true;
	/* the firmware learns the association: MAC context with is_assoc, station with its AID */
	{
		iwl_mac_ctx_cmd m;
		bzero(&m, sizeof m);
		m.id_and_color = kMacId;
		m.action = FW_CTXT_ACTION_MODIFY;
		m.mac_type = FW_MAC_TYPE_BSS_STA;
		memcpy(m.node_addr, mac, 6);
		memcpy(m.bssid_addr, cur.r.bssid, 6);
		m.cck_rates = 0xf;
		m.ofdm_rates = 0xff;
		m.filter_flags = MAC_FILTER_IN_BEACON | MAC_FILTER_ACCEPT_GRP;
		for (int i = 0; i < 4; i++) {
			m.ac[i].cw_min = 15; m.ac[i].cw_max = 1023; m.ac[i].aifsn = 2; m.ac[i].fifos_mask = 1u << i;
		}
		m.sta.is_assoc = 1;
		m.sta.bi = cur.r.beaconInterval;
		m.sta.dtim_interval = cur.r.beaconInterval;
		m.sta.listen_interval = 10;
		m.sta.assoc_id = aid;
		sendCmd(MAC_CONTEXT_CMD, 0, &m, sizeof m);
		addStation(true);
	}
	configureTlc();
	{
		/* let every multicast frame of this BSS through (ARP, IPv6 neighbour discovery, mDNS): the stack above
		 * filters. iwlmvm and iwx send this once associated; without it the firmware's own filter decides */
		iwl_mcast_filter_cmd mf;
		bzero(&mf, sizeof mf);
		mf.filter_own = 1;
		mf.pass_all = 1;
		memcpy(mf.bssid, cur.r.bssid, 6);
		if (sendCmd(MCAST_FILTER_CMD, 0, &mf, sizeof mf) != kWiFiOK)
			LOG("multicast filter refused");
	}
	if (p.security == kWiFiSecOpen) {
		setLink(kLinkUp, 0);
		LOG("link up (open network)");
		return kWiFiOK;
	}
	setLink(kLinkKeying, 0);
	if (externalSupplicant) {
		/* the front end runs the handshake and calls setKey(); message 1 may be here already */
		uint8_t early[sizeof earlyEapol];
		IOLockLock(evLock);
		uint32_t n = earlyEapolLen;
		if (n)
			memcpy(early, earlyEapol, n);
		earlyEapolLen = 0;
		IOLockUnlock(evLock);
		if (n) {
			LOG("EAPOL that came before keying handed to the supplicant (%u bytes)", n - 14);
			stats.rxPackets++;
			stats.rxBytes += n;
			client->wifiRxPacket(early, n);
		}
		return kWiFiOK;
	}

	/* the 4-way handshake */
	uint64_t deadline = nowMs() + 5000;
	while (nowMs() < deadline && !wpa.done) {
		uint32_t got = waitEvents(EV_EAPOL | EV_DEAUTH | EV_QUIT, 500);
		if (got & (EV_DEAUTH | EV_QUIT)) {
			doDisconnect(deauthReason, false);
			return kWiFiErrAuth;
		}
		if (!(got & EV_EAPOL))
			continue;
		uint8_t in[512], out[256];
		size_t inLen, outLen = 0;
		IOLockLock(evLock);
		inLen = eapolLen;
		memcpy(in, eapolFrame, inLen);
		IOLockUnlock(evLock);
		int ev = anx_wpa_input(&wpa, in, inLen, out, &outLen);
		LOG("EAPOL-Key from the AP (%zu bytes): events 0x%x", inLen, ev);
		if (ev & ANX_WPA_EV_BAD_MIC) {
			LOG("4-way handshake: MIC check failed (wrong password?)");
			doDisconnect(15 /* 4-way handshake timeout */, true);
			return kWiFiErrAuth;
		}
		if (ev & ANX_WPA_EV_SEND)
			sendEapol(out, outLen);
		if (ev & ANX_WPA_EV_INSTALL_PTK) {
			IOSleep(5);   /* let message 4 leave unencrypted before the key is in place */
			installKey(true, 0, anx_wpa_tk(&wpa), 16, nullptr);
		}
		if (ev & ANX_WPA_EV_INSTALL_GTK)
			installKey(false, (uint8_t)wpa.gtk_idx, wpa.gtk, (uint32_t)wpa.gtk_len, wpa.gtk_rsc);
	}
	if (!wpa.done) {
		LOG("4-way handshake timed out");
		doDisconnect(15, true);
		return kWiFiErrTimeout;
	}
	keysSet = true;
	setLink(kLinkUp, 0);
	LOG("link up (WPA2-PSK, CCMP keys in the firmware)");
	return kWiFiOK;
}

int IwlBackend::setKey(const WiFiKey &k)
{
	if (!up || linkState < kLinkKeying)
		return kWiFiErrNotUp;
	int r = installKey(k.pairwise, k.index, k.key, k.keyLen, k.pairwise ? nullptr : k.rsc);
	if (!r && k.pairwise) {
		keysSet = true;
		setLink(kLinkUp, 0);
	}
	return r;
}

void IwlBackend::doDisconnect(uint16_t reason, bool sendDeauth)
{
	assocDone = false;
	if (sendDeauth && dataQueue >= 0 && linkState != kLinkDown) {
		uint8_t hdr[24], body[2];
		wle16(hdr, 0x00c0);
		wle16(hdr + 2, 0);
		memcpy(hdr + 4, cur.r.bssid, 6);
		memcpy(hdr + 10, mac, 6);
		memcpy(hdr + 16, cur.r.bssid, 6);
		wle16(body, reason);
		sendFrame(hdr, 24, body, 2, false, true);
		IOSleep(10);
	}
	removeContexts();
	keysSet = false;
	tlcSet = false;
	setLink(kLinkDown, reason);
}

void IwlBackend::removeContexts()
{
	if (dataQueue >= 0) {
		iwl_scd_queue_cfg_cmd q;
		bzero(&q, sizeof q);
		q.operation = IWL_SCD_QUEUE_REMOVE;
		q.u.remove.sta_mask = 1u << kStaId;
		q.u.remove.tid = IWL_MGMT_TID;
		iwl_tx_queue_cfg_rsp rsp;
		uint32_t n = sizeof rsp;
		sendCmd(WIDE_ID(DATA_PATH_GROUP, SCD_QUEUE_CONFIG_CMD), 3, &q, sizeof q, &rsp, &n);
		IOSimpleLockLock(txLock);
		dataQueue = -1;
		IOSimpleLockUnlock(txLock);
	}
	if (staAdded) {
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
		sendCmd(BINDING_CONTEXT_CMD, 0, &bc, sizeof bc);
		bound = false;
	}
	if (macAdded) {
		iwl_mac_ctx_cmd m;
		bzero(&m, sizeof m);
		m.id_and_color = kMacId;
		m.action = FW_CTXT_ACTION_REMOVE;
		sendCmd(MAC_CONTEXT_CMD, 0, &m, sizeof m);
		macAdded = false;
	}
}

/* ---- the control thread: runs scans and joins so the front end never waits on the firmware ---------------- */

/* EAPOL while the link is up: the AP's group key handshake (a GTK rekey); message 2 goes back under the PTK */
void IwlBackend::groupRekey()
{
	uint8_t in[512], out[256];
	size_t inLen, outLen = 0;
	IOLockLock(evLock);
	inLen = eapolLen;
	memcpy(in, eapolFrame, inLen);
	IOLockUnlock(evLock);
	/* key information (after the 4-byte 802.1X header and the descriptor type): pairwise without a MIC is message
	 * 1 of a new 4-way handshake, a pairwise rekey. It needs a fresh SNonce (IEEE 802.11 12.7.6.2) */
	uint16_t info = inLen >= 7 ? (uint16_t)(in[5] << 8 | in[6]) : 0;
	if ((info & 0x0008) && !(info & 0x0100)) {
		read_random(wpa.snonce, sizeof wpa.snonce);
		LOG("pairwise rekey: message 1 from the AP");
	}
	int ev = anx_wpa_input(&wpa, in, inLen, out, &outLen);
	LOG("EAPOL-Key from the AP while up (%zu bytes): events 0x%x", inLen, ev);
	if (ev & ANX_WPA_EV_SEND)
		sendEapol(out, outLen);
	if (ev & ANX_WPA_EV_INSTALL_PTK) {
		/* message 4 goes out under the old key, and so do data frames already queued: let the data queue drain
		 * before the key changes, or the AP drops them (it has switched keys), then remove the old key and add the
		 * new one. Without extended key IDs both keys use id 0, so they cannot overlap. */
		for (int i = 0; i < 100 && (dataWrite & (kDataQueueSize - 1)) != dataRead; i++)
			IOSleep(2);
		iwl_sec_key_cmd k;
		bzero(&k, sizeof k);
		k.action = FW_CTXT_ACTION_REMOVE;
		k.u.remove.sta_mask = 1u << kStaId;
		k.u.remove.key_id = 0;
		k.u.remove.key_flags = IWL_SEC_KEY_FLAG_CIPHER_CCMP;
		sendCmd(WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD), 1, &k, sizeof k);
		int r = installKey(true, 0, anx_wpa_tk(&wpa), 16, nullptr);
		LOG("pairwise rekey: new pairwise key (%s)", r ? "not installed" : "installed");
	}
	if (ev & ANX_WPA_EV_INSTALL_GTK) {
		int r = installKey(false, (uint8_t)wpa.gtk_idx, wpa.gtk, (uint32_t)wpa.gtk_len, wpa.gtk_rsc);
		LOG("group key %d from the AP (%s)", wpa.gtk_idx, r ? "not installed" : "installed");
	}
}

/* the firmware's own account of an assert, before the device is reset (fw/dump.c iwl_fwrt_dump_lmac_error_log
 * and _umac_: the same fields, read through the HBUS memory window as iwl_trans_pcie_read_mem does) */
bool IwlBackend::readMem(uint32_t addr, uint32_t *out, uint32_t dwords)
{
	if (!addr || !grabNic())
		return false;
	wr(HBUS_TARG_MEM_RADDR, addr);
	for (uint32_t i = 0; i < dwords; i++)
		out[i] = rd(HBUS_TARG_MEM_RDAT);
	releaseNic();
	return true;
}

void IwlBackend::dumpFwError()
{
	uint32_t l[32] = {}, u[15] = {};
	if (readMem(lmacErrTable, l, 32) && l[0])
		LOG("firmware error log (LMAC @0x%08x): id 0x%08x pc 0x%08x blink2 0x%08x ilink 0x%08x/0x%08x data "
		    "0x%08x 0x%08x 0x%08x last cmd 0x%08x", lmacErrTable, l[1], l[20], l[4], l[5], l[6], l[7], l[8], l[9],
		    l[29]);
	else
		LOG("firmware error log (LMAC @0x%08x): empty or unreadable", lmacErrTable);
	if (readMem(umacErrTable, u, 15) && u[0])
		LOG("firmware error log (UMAC @0x%08x): id 0x%08x blink 0x%08x/0x%08x ilink 0x%08x/0x%08x data 0x%08x "
		    "0x%08x 0x%08x cmd 0x%08x", umacErrTable, u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[13]);
}

void IwlBackend::ctlMain(void *arg, wait_result_t)
{
	((IwlBackend *)arg)->ctlLoop();
	((IwlBackend *)arg)->ctlThread = nullptr;
	thread_terminate(current_thread());
}

void IwlBackend::ctlLoop()
{
	while (!quitting) {
		uint32_t got = waitEvents(EV_REQUEST | EV_DEAUTH | EV_FW_ERROR | EV_QUIT | EV_EAPOL, 1000);
		if (quitting || (got & EV_QUIT))
			break;
		if (got & EV_FW_ERROR) {
			if (up) {
				/* the firmware is gone: no deauthentication or context removal (nothing would answer), just
				 * stop; the front end decides whether to powerOn() again */
				LOG("firmware error: the device is stopped");
				dumpFwError();
				up = false;
				if (linkState != kLinkDown)
					setLink(kLinkDown, kWiFiErrIO);
				transStop();
				if (irq)
					irq->disable();
				staAdded = macAdded = phyAdded = bound = keysSet = false;
				tlcSet = false;
				scanning = false;
				client->wifiFatalError(kWiFiErrIO);
			}
			continue;
		}
		/* busy before looking at up, powerOff clears up before waiting for !busy: one of the two sees the other */
		ctlBusy = true;
		__sync_synchronize();
		if (!up) {
			ctlBusy = false;
			continue;
		}
		if ((got & EV_DEAUTH) && linkState != kLinkDown) {
			doDisconnect(deauthReason, false);
		}
		if ((got & EV_EAPOL) && linkState == kLinkUp && keysSet && !externalSupplicant)
			groupRekey();
		/* an external supplicant that never installs the pairwise key (wrong passphrase, gone): give up, as the
		 * internal one does after its 5 s */
		if (linkState == kLinkKeying && externalSupplicant && nowMs() - keyingSince > kExtKeyingMs) {
			LOG("external supplicant: no pairwise key after %u ms", (unsigned)kExtKeyingMs);
			doDisconnect(15 /* 4-way handshake timeout */, true);
			client->wifiLinkChanged(kLinkDown, kWiFiErrTimeout);
		}
		/* no beacon from our AP for a while (the AP is gone or out of range): drop the link so the front end
		 * rejoins (or the IO80211 side roams) instead of sending into the void */
		if (linkState == kLinkUp && lastBeaconMs && nowMs() - lastBeaconMs > kBeaconLossMs) {
			LOG("no beacon from %02x:%02x:%02x:%02x:%02x:%02x for %llu ms: link lost", cur.r.bssid[0], cur.r.bssid[1],
			    cur.r.bssid[2], cur.r.bssid[3], cur.r.bssid[4], cur.r.bssid[5], nowMs() - lastBeaconMs);
			doDisconnect(4 /* inactivity */, false);
		}
		if (!(got & EV_REQUEST)) {
			ctlBusy = false;
			continue;
		}
		IOLockLock(evLock);
		Req r = req;
		req = REQ_NONE;
		WiFiScanRequest sq = scanReq;
		WiFiJoinParams jp = joinReq;
		uint8_t jpIEs[sizeof joinIEs];
		if (jp.extraIEs) {
			memcpy(jpIEs, joinIEs, jp.extraIEsLen);
			jp.extraIEs = jpIEs;
		}
		uint16_t reason = discReason;
		IOLockUnlock(evLock);
		switch (r) {
		case REQ_SCAN:
			client->wifiScanDone(doScan(sq));
			break;
		case REQ_JOIN: {
			int e = doJoin(jp);
			if (e && linkState != kLinkDown)
				setLink(kLinkDown, e);
			else if (e)
				client->wifiLinkChanged(kLinkDown, e);
			break;
		}
		case REQ_DISCONNECT:
			doDisconnect(reason, true);
			break;
		default:
			break;
		}
		ctlBusy = false;
	}
}

int IwlBackend::startScan(const WiFiScanRequest &q)
{
	if (!up) return kWiFiErrNotUp;
	IOLockLock(evLock);
	if (req != REQ_NONE || scanning) { IOLockUnlock(evLock); return kWiFiErrBusy; }
	scanReq = q;
	req = REQ_SCAN;
	events |= EV_REQUEST;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
	return kWiFiOK;
}

int IwlBackend::abortScan()
{
	if (!up || !scanning) return kWiFiOK;
	iwl_umac_scan_abort ab = { scanUid, 0 };
	return sendCmd(WIDE_ID(LONG_GROUP, SCAN_ABORT_UMAC), 0, &ab, sizeof ab);
}

/* The station address: it goes into the MAC context (added per join, removed on disconnect, so none exists
 * while not associated), the frame headers, and the 4-way handshake (SPA), all of which read mac[]. Only while
 * idle: no link, no join or scan pending or running. All zero goes back to the NVM address. */
int IwlBackend::setMacAddress(const uint8_t m[6])
{
	static const uint8_t zero[6] = {};
	bool revert = !memcmp(m, zero, 6);
	if (!revert && (m[0] & 1))
		return kWiFiErrInval;                   /* a group address */
	IOLockLock(evLock);
	if (req != REQ_NONE || ctlBusy || scanning || linkState != kLinkDown || macAdded) {
		IOLockUnlock(evLock);
		return kWiFiErrBusy;
	}
	userMacSet = !revert;
	if (!revert)
		memcpy(userMac, m, 6);
	if (up)
		memcpy(mac, revert ? permMac : userMac, 6);
	IOLockUnlock(evLock);
	LOG("station address set to %02x:%02x:%02x:%02x:%02x:%02x%s", m[0], m[1], m[2], m[3], m[4], m[5],
	    revert ? " (back to the NVM address)" : "");
	return kWiFiOK;
}

int IwlBackend::join(const WiFiJoinParams &p)
{
	if (!up) return kWiFiErrNotUp;
	if (p.ssidLen == 0 || p.ssidLen > kWiFiMaxSSID) return kWiFiErrInval;
	IOLockLock(evLock);
	if (req != REQ_NONE) { IOLockUnlock(evLock); return kWiFiErrBusy; }
	joinReq = p;
	if (p.extraIEs && p.extraIEsLen) {
		uint16_t n = p.extraIEsLen < sizeof joinIEs ? p.extraIEsLen : (uint16_t)sizeof joinIEs;
		memcpy(joinIEs, p.extraIEs, n);
		joinReq.extraIEs = joinIEs;
		joinReq.extraIEsLen = n;
	} else {
		joinReq.extraIEs = nullptr;
		joinReq.extraIEsLen = 0;
	}
	req = REQ_JOIN;
	events |= EV_REQUEST;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
	return kWiFiOK;
}

int IwlBackend::disconnect(uint16_t reason)
{
	if (!up) return kWiFiErrNotUp;
	IOLockLock(evLock);
	discReason = reason;
	req = REQ_DISCONNECT;
	events |= EV_REQUEST;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
	return kWiFiOK;
}

void IwlBackend::getLinkInfo(WiFiLinkInfo *i) const
{
	bzero(i, sizeof *i);
	i->state = linkState;
	if (linkState == kLinkDown)
		return;
	memcpy(i->bssid, cur.r.bssid, 6);
	memcpy(i->ssid, cur.r.ssid, cur.r.ssidLen);
	i->ssidLen = cur.r.ssidLen;
	i->channel = cur.r.channel;
	i->band = cur.r.band;
	i->rssi = cur.r.rssi;
	i->aid = aid;
	i->txRateKbps = i->rxRateKbps = cur.r.channel <= 14 ? 1000 : 6000;
}

void IwlBackend::getStats(WiFiStats *s) const
{
	*s = stats;
}

} /* namespace */

anxwifi::WiFiBackend *anxwifi_intel_create(IOService *owner, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x8086)
		return nullptr;
	uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
	if (dev != 0x2723) {
		IOLog("AnathemaWiFi: 8086:%04x is not supported by the Intel backend yet (AX200 only)\n", dev);
		return nullptr;
	}
	IwlBackend *b = new IwlBackend(owner, pci, client);
	if (!b)
		return nullptr;
	if (!b->attach()) {
		delete b;
		return nullptr;
	}
	return b;
}
