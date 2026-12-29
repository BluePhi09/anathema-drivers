/*
 * The Intel backend of the Anathema Wi-Fi driver: the 22000 family on macOS (Wi-Fi 6 AX200, "cc-a0", discrete;
 * and the CNVi parts on Qu/QuZ with the HR radio: AX201, AX101, AX203, "Qu-b0/Qu-c0/QuZ-a0-hr-b0"), behind the
 * narrow interface in include/wifi_backend.h. Which device ids, which firmware file, and what differs between
 * discrete and integrated: iwl_devices.c. The AX210 generation (AX210, AX211, and So/Ma platforms) runs through the
 * same code with another boot and other ring formats: where it branches on `gen3`, see gen3/IwlGen3.inc, and on `mld`
 * (firmware with newer station commands), gen3/IwlMld.inc.
 *
 * Layers:
 *  - PCIe transport (gen2, context-info boot, one RX queue, the command queue and one data queue, MSI-X): the
 *    sequence and register use follow Linux iwlwifi pcie/ctxt-info.c and pcie/gen1_2/{trans,trans-gen2,rx,
 *    tx-gen2}.c (GPL-2.0 OR BSD-3-Clause, used under BSD-3-Clause); the code is written for IOKit.
 *  - firmware operation (what Linux's iwlmvm does with the -77 firmware, the same API on cc-a0 and Qu/QuZ: the unified init, NVM_GET_INFO,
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
#include <pexpert/pexpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
/* RootDomain.h uses these three, and 27's public headers define them nowhere */
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
typedef uint64_t IOPMDriverAssertionID;
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/random.h>
#include <libkern/OSAtomic.h>
#include <string.h>

#include "../../include/wifi_backend.h"
#include "iwl_api.h"
#include "fw.h"
#include "iwl_devices.h"
#include "bss_params.h"
#include "rx_frame.h"
#include "../wpa/pmf.h"
#include "gen3/iwl_gen3.h"
#include "gen3/iwl_mld.h"
#include "amrr.h"
#include "../../../shared/fw_file.h"
#include "../../../shared/pci_quiet.h"
#include "../../../shared/irq_storm_wifi.h"
#include "../../../shared/thread_end.h"
#include "../mlme/tx_meter.h"
#include "../mlme/card_back.h"
#include "../mlme/join_tries.h"
#include "../mlme/start_gate.h"
#include "../wpa/wpa.h"
#include "../wpa/sae.h"
#include "../wpa/sae_fails.h"
#include "../wpa/ccmp_replay.h"
#include "../wpa/replay_row.h"
extern "C" {
#include "../crypto/obsd_compat.h"      /* first: it gives the names that the kernel has too another one */
#include "../crypto/aes.h"
}
#include "../wpa/ccmp_soft.h"

#define LOG(fmt, ...) IOLog("AnathemaWiFi: " fmt "\n", ##__VA_ARGS__)

#ifdef ANX_KIT_REGS
/* host tests: a fake card stands behind every register access */
extern uint32_t kitRegRead(uint32_t r);
extern void kitRegWrite(uint32_t r, uint32_t v);
extern void kitRegWrite8(uint32_t r, uint8_t v);
#endif

using namespace anxwifi;

namespace {

enum {
	kRxQueueSize = 256,       /* RBDs (power of two) */
	kRbSize = 4096,
	kCmdQueueSize = 32,       /* TFDs in the command queue */
	kCmdBufSize = 4096,       /* per command slot: header + payload */
	kDataQueueSize = 256,     /* TFDs in the data queue */
	kEmptyIrqs = 64,          /* so many interrupts in a row that brought nothing, then they are slowed down
	                             (a firmware image comes in about 20 pieces, each with one) */
	kWritePtrMod = 256,       /* where the device's TX write pointers wrap (22000 family) */
	kTxBufSize = 2048,        /* per data slot: command header, TX command, MAC header, payload */
	kMaxScan = 128,           /* scan results kept; a flat among neighbours has more than 50 access points */
	kStaId = 0,               /* the AP station */
	kMacId = 0, kPhyId = 0,
	kBeaconLossMs = 8000,     /* no beacon from our AP for this long: link lost */
	kSessionTu = 900,         /* the firmware stays on the channel for a join; renewed while the AP is asked again (join_tries.h) */
	kBssMaxAgeMs = 6000,
	kExtKeyingMs = 10000,     /* external supplicant: time from association to setKey(pairwise) */      /* scan results older than this are not joined without a fresh scan */
	kTxQuietMs = 100,         /* waiting for an empty queue: no report for so long, then an empty frame goes behind the last */
	kTxStuckMs = 10000,       /* frames in the ring and no TX response for this long: the firmware hangs */
	kSwitchLookMs = 3000,     /* the radio switch is off: look at it this often, besides its interrupt */
	kCoolDownMs = 60000,      /* after the firmware reported a critical temperature: try again then */
	kMaxIes = 2304,           /* a beacon's elements: as long as a management frame can be */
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
	uint8_t ies[kMaxIes];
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
	EV_BSS_CHANGED = 1u << 12, /* the AP's beacon says something the firmware was not told */
	EV_RF_KILL = 1u << 13,    /* the radio switch moved */
	EV_CT_KILL = 1u << 14,    /* critical temperature */
	EV_COUNTRY = 1u << 15,    /* setCountry(), or the firmware found out where it is */
	EV_PNVM_DONE = 1u << 11,  /* gen3 */
	EV_WOKE = 1u << 16,       /* the machine slept, and the card was in use before */
	EV_NUMBERS = 1u << 17,    /* the packet numbers are lost (replay_row.h) */
	EV_SA_REPLY = 1u << 18,   /* the access point asks whether we are there, in a protected frame */
	EV_SA_ASK = 1u << 19,     /* a deauthentication that anybody can have written: ask the access point */
	EV_QUIT = 1u << 31,
};

enum Req { REQ_NONE, REQ_SCAN, REQ_JOIN, REQ_DISCONNECT };

/* the transmit FIFO of an access category, as the firmware's EDCA tables name it. ac[] goes BK, BE, VI, VO and the FIFOs
 * of these devices are 1 to 4 for them (enum iwl_gen2_tx_fifo): FIFO 0 is the command queue's */
static inline uint8_t acFifoMask(int ac) { return (uint8_t)(2u << ac); }
/* (enum iwl_bz_tx_fifo) on Bz the four are 0 to 3 */
static inline uint8_t bzAcFifoMask(int ac) { return (uint8_t)(1u << ac); }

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
	IwlBackend(IOService *owner, IOPCIDevice *pci, WiFiBackendClient *client, const iwl_pci_dev *dev);
	~IwlBackend() override;
	virtual bool attach();

	int powerOn() override;
	int start();
	void stopCard();
	void powerOff() override;
	bool isPoweredOn() const override { return up; }
	void getCapabilities(WiFiCapabilities *caps) const override;
	int startScan(const WiFiScanRequest &req) override;
	int abortScan() override;
	int join(const WiFiJoinParams &p) override;
	int setMacAddress(const uint8_t m[6]) override;
	int setCountry(const char cc[2]) override;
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
	const iwl_pci_dev *dev;               /* the device table row: generation, discrete or integrated */
	uint16_t subdev = 0;
	const char *chipName = "Intel Wi-Fi";
	char fwName[48] = {};
	iwl_fw fw;
	bool fwParsed = false;

	/* DMA */
	DmaBlock ctxt{}, fwSec[IWL_FW_MAX_SECTIONS]{};
	unsigned nFwSec = 0;
	DmaBlock rxFree{}, rxUsed{}, rxStatus{}, rxBufs{};
	DmaBlock cmdTfd{}, cmdBuf{};
	DmaBlock dataTfd{}, dataBc{}, dataBuf{};
	uint32_t rxRead = 0;      /* ring position of the next filled RB */
	uint32_t rxWrite = 0;     /* free RBDs handed to the device */
	uint16_t rxGiven[kRxQueueSize] = {};    /* which buffer it was handed at each ring position */
	uint32_t rxOdd = 0;       /* how often it gave back one that cannot be right */
	uint32_t cmdWrite = 0;
	int dataQueue = -1;
	uint32_t dataWrite = 0, dataRead = 0;
	anx_tx_meter txMeter = { 2 * ANX_TX_LEAST, kDataQueueSize - 1 - ANX_TX_SPARE, 0, 0 };  /* how many data frames the card may have now */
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
	static constexpr uint32_t kCmdRespSize = 1024;
	uint8_t cmdResp[kCmdRespSize];
	uint32_t cmdRespLen = 0;

	/* control thread and its requests */
	thread_t ctlThread = nullptr;
	volatile bool quitting = false, ctlRunning = false;
	bool givesUp() const { return anaThreadGivesUp(ctlThread, quitting); }
	volatile bool asleep = false;         /* the machine sleeps or goes down: the card stays off */
	bool slept = false;                   /* ... and the front end wants it back afterwards */
	StartGate gate;                       /* powerOn() or powerOff() runs */
	CardBack back;						/* its configuration, for a slot that lost its power */
	IONotifier *sleepWake = nullptr;
	static IOReturn onSleepWake(void *self, void *, UInt32 what, IOService *, void *arg, vm_size_t);
	Req req = REQ_NONE;
	WiFiScanRequest scanReq{};
	WiFiJoinParams joinReq{};
	/* the password or key of a join is taken over by the worker, or never needed: evLock held */
	void dropSecret() { anxWipe(joinReq.passphrase, sizeof joinReq.passphrase); anxWipe(joinReq.pmk, sizeof joinReq.pmk); joinReq.hasPMK = 0; }
	uint8_t joinIEs[256];               /* join()'s copy of extraIEs */
	uint16_t discReason = 0;

	/* scan results */
	Bss bss[kMaxScan];
	bool scanning = false;
	uint32_t scanUid = 0;

	/* link */
	uint8_t mac[6] = {};        /* the station address in use: the NVM's, or the one the client set */
	uint8_t permMac[6] = {};    /* the NVM's */
	bool macRead = false;       /* permMac is sure: it stays, whatever the card says at a later start */
	uint8_t userMac[6] = {};
	bool userMacSet = false;
	uint32_t validTx = 1, validRx = 1;
	volatile uint32_t linkState = kLinkDown;
	Bss cur{};
	uint16_t aid = 0;
	bool staAdded = false, macAdded = false, phyAdded = false, bound = false;
	uint8_t phyChannel = 0;
	bool macAssoc = false;                /* the MAC context says associated */
	bool sessionOn = false;               /* session protection asked for and not ended yet */
	uint64_t sessionSince = 0;            /* when the firmware last began to stay on the channel */

	/* what the AP asks for: told to the firmware, and what its last beacon said (evLock) */
	anx_bss_params bssTold{}, bssNow{};
	bool timingTold = false;              /* the MAC context has the DTIM clock */
	bool bcnSeen = false;
	uint32_t bcnGp2 = 0;                  /* the last beacon of our AP: the device's clock, the AP's clock */
	uint64_t bcnTsf = 0;
	uint32_t rxGp2 = 0;                   /* of the frame being handled (RX path) */
	/* a channel switch the AP announced (evLock): when it is done, where to */
	uint64_t csaAt = 0;
	uint8_t csaChannel = 0;
	volatile bool txQuiet = false;        /* ... and nobody may transmit until then */

	/* the channels this card may use here: the NVM's, then what the firmware answers for a country */
	uint32_t chFlags[51] = {};
	bool chKnown = false;
	uint32_t nvmFlags[51] = {};             /* the same from the card's own memory: what counts while no country is known */
	bool nvmKnown = false;
	uint32_t skuFlags = 0;
	bool lar = false;
	char country[2] = { '0', '0' };       /* setCountry(): "00", nobody said */
	uint16_t mccFound = 0;                /* what the firmware found out, to be confirmed; its source */
	uint8_t mccSource = 0;

	/* trouble */
	volatile bool inReset = false;        /* the registers take no writes for 5 ms */
	volatile bool fwDead = false;         /* no answer will come any more: waits end at once */
	volatile uint64_t txProgressMs = 0;
	volatile bool txClosed = true;        /* (txLock) no data frames: not joined yet, or leaving */
	void closeTx(bool closed)
	{
		IOSimpleLockLock(txLock);
		txClosed = closed;
		IOSimpleLockUnlock(txLock);
	}
	int blocked = 0;                      /* kRadio*: why the radio is off against our will */
	uint64_t coolAt = 0, switchAt = 0;
	/* are there interrupts at all? (a device without them still works, slowly, through the poll) */
	uint32_t irqCount = 0, pollFound = 0;
	uint32_t irqEmpty = 0;                /* interrupts in a row that brought nothing received */
	uint32_t irqSeen = 0, pollSoon = 0;   /* pollTick(): irqCount at its last visit, short waits still to come */
	volatile bool irqOn = false;
	volatile bool irqHeld = false;        /* switched off by interrupt() for a moment, pollTick() switches it on again */
	uint8_t msixAt = 0;                   /* where the PCI configuration has the MSI-X control word */
	/* the mask over all vectors: the card then keeps its messages to itself, one waits until the mask is gone */
	void irqMask(bool closed)
	{
		uint16_t c = msixAt ? pci->configRead16(msixAt + 2) : 0xffff;
		if (c == 0xffff || !(c & 0x8000) || !!(c & 0x4000) == closed)
			return;                 /* no card there, MSI-X off, or nothing to change */
		pci->configWrite16(msixAt + 2, closed ? c | 0x4000 : c & ~0x4000);
	}
	void irqSwitch(bool on)
	{
		if (!irq || on == irqOn)
			return;
		irqOn = on;
		__sync_synchronize();
		stormOver();
		irqHeld = false;
		if (on)
			irqMask(false);         /* also one that a sleep brought back, or a hold just before the switch */
		if (on) irq->enable(); else irq->disable();
	}
	void irqRelease()
	{
		if (!irqHeld || !irqOn)
			return;
		irqHeld = false;
		irq->enable();
		irqMask(false);
		__sync_synchronize();
		if (!irqOn) {                   /* the control thread switched it off meanwhile */
			irq->disable();
			irqHeld = true;
		}
	}

	/* 802.11 duplicate detection: the last sequence number from the AP per TID, then non-QoS data, management */
	uint16_t lastSeq[ANX_RX_SEQ_COUNTS];
	bool openNet = false;                 /* joined without encryption */
	bool saeLink = false;                 /* ... or with WPA3 */
	volatile bool eapolProtected = false; /* the last EAPOL frame came protected: the answer goes the same way */
	/* the keys in the firmware: the same one again is not installed a second time (pairwise, then group 0-3) */
	struct { uint8_t key[32]; bool valid; } keyIn[5] = {};
	bool keysSet = false, externalSupplicant = false;
	volatile bool ctlBusy = false;        /* the control thread is running a request */
	volatile bool tlcSet = false;         /* TLC_MNG_CONFIG accepted: data frames use the firmware's rates */
	struct anx_wpa wpa;
	/* protected management frames (802.11w, wpa/pmf.h). The RX path judges the frames, the control thread starts and
	 * ends it and sends what it has to say: all of it under evLock. Boot argument anxwifi_pmf: 0 = none, and no WPA3
	 * either; without it for WPA3 and for WPA2 networks that require them, so that every other WPA2 join is what it
	 * always was; 1 = for WPA2 wherever the network offers them */
	bool saeCan = false;        /* WPA3-Personal, not with anxwifi_sae=0 */
	bool pmfWide = false;       /* anxwifi_pmf=1 */
	/* a network with WPA2 beside WPA3 (SaeFails): what the running attempt has come to, and what macOS has not heard yet */
	enum SaeStep { kSaeNone, kSaeTried, kSaeDone } saeStep = kSaeNone;
	bool pskToo = false, saeHold = false, saeHeld = false, saeTold = false;
	int saeReason = 0;
	SaeFails saeFails;
	bool authAnswered = false;  /* the last join got past the authentication */
	int joinOnce(const WiFiJoinParams &p, bool psk);
	struct anx_sae sae;         /* a join's, wiped when its authentication is over. Control thread */
	struct { uint16_t len; uint8_t body[ANX_SAE_FRAME_MAX]; } saeIn[4];     /* the access point's: commit and confirm may come at once. evLock */
	uint8_t saeGot = 0;
	bool saeWanted = false;
	bool pmfCan = false;
	struct anx_pmf pmf = {};
	uint8_t saReply[4] = {}, saAsk[4] = {};
	bool saReplyDue = false, saAskDue = false;
	uint64_t pmfLogAt = 0;                /* RX path: forged frames come without end */
	void pmfStart(bool on);
	bool pmfOn() const { return pmf.on && pmf.keyed; }      /* for the control thread, which alone changes them */
	void pmfWork();
	int sendAction(const uint8_t *body, uint32_t len);
	void installIgtk();
	virtual int installMgmtKey(uint8_t idx, const uint8_t key[16], const uint8_t ipn[6]);
	uint8_t mgmtFrame[512];
	uint32_t mgmtLen = 0;
	uint8_t eapolFrame[512];
	uint32_t eapolLen = 0;
	bool assocDone = false;     /* the AP answered the association: EAPOL from it may come from now on */
	uint8_t earlyEapol[14 + 512];   /* external supplicant: message 1 that came before kLinkKeying */
	uint32_t earlyEapolLen = 0;
	uint8_t answerWanted = 0;   /* the management frame a join waits for (its subtype): no other is taken, anybody can write one. evLock */
	uint16_t deauthReason = 0;
	volatile uint64_t lastBeaconMs = 0;   /* the last beacon from the AP we are with */
	uint64_t keyingSince = 0;             /* when the link entered kLinkKeying */
	/* CCMP replay detection: the counters (per TID) of the pairwise key and of each group key index. The RX path
	 * checks them and a key install resets them, on different threads, so both take pnLock (a spin lock: held for
	 * a few instructions, with nothing called under it) */
	IOSimpleLock *pnLock = nullptr;
	struct anx_ccmp_replay rxPtk = {};
	struct anx_replay_row row = {};       /* pnLock */
	struct anx_ccmp_replay rxGtk[4] = {};
	/* Group frames read by ourselves (iwm(4) never gives a group key to the card): only the 8000 family with
	 * anxwifi_swgroup=1. The keys are under pnLock, rxSoft belongs to the RX path like rxEth */
	bool swGroup = false;
	struct { AES_CTX ctx; bool valid; } softGtk[4] = {};
	uint8_t rxSoft[2400];
	/* who decrypted the group frames since the join: the card, nobody (left encrypted), ourselves, and what we couldn't read */
	struct { uint32_t card, left, soft, unread; } groupRx = {};
	uint64_t groupToldAt = 0;       /* when the sum of them was logged for this link, 30 s after it came up */
	uint64_t linkUpMs = 0;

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
#if defined(ANX_IWL_FAKE_REGS)                  /* host tests with a chip that answers every access */
	uint32_t rd(uint32_t r) const { return fakeRd(r); }
	void wr(uint32_t r, uint32_t v) { fakeWr(r, v); }
	void wr8(uint32_t r, uint8_t v) { fakeWr8(r, v); }
#elif defined(ANX_KIT_REGS)
	uint32_t rd(uint32_t r) const { return kitRegRead(r); }
	void wr(uint32_t r, uint32_t v) { kitRegWrite(r, v); }
	void wr8(uint32_t r, uint8_t v) { kitRegWrite8(r, v); }
#else
	uint32_t rd(uint32_t r) const { return *(volatile uint32_t *)(regs + r); }
	void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }
	void wr8(uint32_t r, uint8_t v) { *(volatile uint8_t *)(regs + r) = v; }
#endif
	void setBit(uint32_t r, uint32_t m) { wr(r, rd(r) | m); }
	bool poll(uint32_t r, uint32_t mask, uint32_t want, uint32_t us);
	virtual int sendScanAbort(bool last);
	virtual bool grabNic();
	virtual void releaseNic();
	virtual bool readRfId();
	/* where the 8000 family differs from everything newer (gen1/IwlGen8000.inc); these are the newer ones' answers */
	virtual bool pre9000() const { return false; }  /* an 8 KiB BAR and no MSI-X */
	/* true: the causes were in CSR_INT, and are handled. COUNT: the messages that came, 0: a look without one */
	virtual bool legacyInterrupt(int count) { return false; }
	/* a card that interrupts without end and has no mask over its messages (the MSI-X cards: irqHeld) */
	uint32_t stormLooks = 0;
	virtual bool stormTick() { return false; }      /* true: it is kept quiet, look again in a millisecond */
	virtual void stormOver() {}                     /* irqOn has changed: the card may send messages again */
	virtual void maskRfKill() { wr(CSR_MSIX_HW_INT_MASK_AD, 0xffffffff); }
	virtual void listenRfKill() { confMsix(0, MSIX_HW_INT_CAUSES_REG_RF_KILL); }
	virtual void finishMacCtx(iwl_mac_ctx_cmd &) {}
	void setLtr();
	void wrPrph(uint32_t a, uint32_t v);
	uint32_t rdPrph(uint32_t a);
	void setPrph(uint32_t a, uint32_t set, uint32_t clear);
	bool wakeMac();
	void swReset();
	void clearPersistence();
	bool forcePowerGating();
	void apmInit();
	void stopRxDma();
	void stopMaster();
	bool allocDma(DmaBlock &b, size_t len); /* true at once when b is there already */
	bool allocRx();
	virtual bool allocRings();
	bool noFiles = false;                 /* this start ends for want of the firmware files: another one follows */
	void freeDma(DmaBlock &b);
	/* blocks of a derived class, whose destructor runs while the card may still be on the bus: ~IwlBackend() frees them */
	void leave(DmaBlock &b) { if (b.va) { left[nLeft++] = b; b = {}; } }
	DmaBlock left[40]{};
	unsigned nLeft = 0;
	bool ran = false;               /* the card was told where our memory is */
	bool loose = false;             /* and may go on writing there after we left */
	uint32_t kept = 0;              /* KB left to it */

	virtual bool transInit();
	virtual void transStop();
	bool loadFirmware();
	/* where the device may fill to: inside the ring, in steps of 8 (iwl_pcie_rxq_inc_wr_ptr, iwm, iwx) */
	uint32_t rxWidx() const { return rxWrite & (kRxQueueSize - 1) & ~7u; }
	virtual void rxKick()
	{
		if (bz)
			wr(HBUS_TARG_WRPTR, rxWidx() | HBUS_TARG_WRPTR_RX_Q0);
		else
			wr(RFH_Q0_FRBDCB_WIDX_TRG, rxWidx());
	}
	uint32_t fwErrCauses() const
	{
		return MSIX_HW_INT_CAUSES_REG_HW_ERR | (bz ? MSIX_HW_INT_CAUSES_REG_SW_ERR_BZ |
		    MSIX_HW_INT_CAUSES_REG_TOP_FATAL_ERR : MSIX_HW_INT_CAUSES_REG_SW_ERR);
	}
	bool bzPowerLost() const;
	void rxRestock();
	void rxHandle();
	virtual void handlePacket(const uint8_t *pkt, uint32_t len);
	void handleRxMpdu(const uint8_t *p, uint32_t len);
	void deliverMpdu(const uint8_t *f, uint32_t len, uint32_t status, int8_t rssi, uint8_t channel);
	uint32_t groupFrame(const uint8_t *f, uint32_t len, uint32_t hl, uint32_t status);
	void handleData(const uint8_t *f, uint32_t len, uint32_t status);
	void handleMgmt(const uint8_t *f, uint32_t len, int8_t rssi, uint8_t channel, uint32_t status = 0);
	bool mgmtBelieved(const uint8_t *&f, uint32_t &len, uint32_t status);
	virtual void handleTxResp(const uint8_t *p, uint32_t len);
	void interrupt(IOInterruptEventSource *, int);
	virtual void fhCauses(uint32_t) {}      /* DMA causes a generation has of its own, as interrupt() read them */
	void busOn();
	virtual bool causesWait() const;
	void pollTick(IOTimerEventSource *);

	void post(uint32_t ev);
	void ctlEnd();
	uint32_t waitEvents(uint32_t mask, uint32_t ms);
	uint32_t waitScan(uint32_t mask, uint32_t ms);
	virtual int sendCmd(uint16_t id, uint8_t version, const void *data, uint32_t len, void *resp = nullptr,
	    uint32_t *respLen = nullptr, uint32_t ms = 2000);
	virtual int sendFrame(const uint8_t *hdr, uint32_t hdrLen, const uint8_t *body, uint32_t bodyLen, bool encrypt,
	    bool mgmt,
	    bool tlcRate = false);
	/* hooks for a generation whose firmware does these differently (gen1/IwlGen1.inc) */
	virtual int protectSession();
	void stayOnChannel();
	virtual void removePairwiseKey();
	int finishScan(uint64_t scanStart);

	virtual int fwInit();
	virtual int doScan(const WiFiScanRequest &r);
	bool joinCancelled();
	int doJoin(const WiFiJoinParams &p);
	void doDisconnect(uint16_t reason, bool sendDeauth);
	virtual int addContexts(const Bss &b);
	int addPhyContext(uint8_t channel);
	void removePhyContext();
	virtual void removeContexts();
	void removeDataQueue();
	virtual int addStation(bool assoc);
	virtual int macContext(uint32_t action, bool assoc);
	virtual uint8_t txFifoMask(int ac) const { return bz ? bzAcFifoMask(ac) : acFifoMask(ac); }
	virtual void setAssociated();
	/* called by the control thread while the device is up, after every event and at least every tickMs */
	virtual void periodic();
	uint32_t tickMs = 1000;
	virtual int movePhyContext(uint8_t channel);
	uint8_t phyCtxtVer() const { return iwl_phy_context_version(iwl_fw_cmd_version(&fw, LONG_GROUP, PHY_CONTEXT_CMD, 4)); }
	int sendRlc();
	virtual void flushStation();
	virtual void unprotectSession();
	void followBeacon();
	void channelSwitch();
	uint32_t basicRate() const;
	void ownBeacon(const uint8_t *f, uint32_t len, uint8_t channel);
	void announceSwitch(const anx_bss_params &p);
	void setChannelMap(const uint32_t *flags, uint32_t n);
	void keepChannelMap();
	void ownChannelMap();
	bool channelOk(uint8_t ch) const;
	virtual int updateCountry(uint16_t mcc, uint8_t source);
	void readMac();
	static bool macOk(const uint8_t *m)     /* neither a group's, nor empty, nor the one that stands for "none" */
	{
		static const uint8_t reserved[6] = { 0x02, 0xcc, 0xaa, 0xff, 0xee, 0x00 }, zero[6] = {};
		return !(m[0] & 1) && memcmp(m, zero, 6) && memcmp(m, reserved, 6);
	}
	bool macFrom(uint32_t r0, uint32_t r1, uint8_t *m);
	void keepMac(const uint8_t *m, bool sure);
	void confMsix(uint32_t fhOn, uint32_t hwOn);
	void watchErrors();
	uint32_t hwErrOn = 0;                 /* the hardware causes that count as a firmware error now */
	/* only a card that answers can say so: without its addresses (power lost while asleep) every register may read 0, and
	 * "switched off" ends the new starts, the only place that writes the addresses back (card_back.h) */
	bool radioOff() const { return !(rd(CSR_GP_CNTRL) & CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW) && rd(CSR_HW_REV); }
	void fwFailed(const char *what);
	void dropDevice(int reason);
	void blockRadio(int why);
	void radioSwitch();
	uint32_t txWaiting() const { return (dataWrite - dataRead) & (kDataQueueSize - 1); }
	bool txPending() const { return txWaiting() != 0; }
	/* the ring is full, or, for DATA, holds as much as is good (tx_meter.h). With txLock held */
	bool noRoom(bool data) const { return txWaiting() == kDataQueueSize - 1 || (data && txWaiting() >= txMeter.limit); }
	virtual int addDataQueue();
	bool keyThere(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len) const;
	void keyTaken(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, bool ok);
	void askCountry();
	virtual int installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc);
	int sendAuth();
	int saeAuth();
	void protectAgain();
	int sendAssoc(const WiFiJoinParams &p);
	bool txDrained(uint32_t ms);
	int sendNull();
	bool txEmpty();
	/* a full queue takes longer than a second at the lowest rates, and it is worth the wait while it gets shorter. An access
	 * point gives up on message 4 after about three seconds, so what is still there then is thrown away */
	bool holdTx() { return txStop(kGateHeld, [] { IOSleep(1); }) && (txDrained(2000) || txEmpty()); }
	int changePairwise(const uint8_t *key, uint32_t len);
	void groupRekey();
	bool readMem(uint32_t addr, uint32_t *out, uint32_t dwords);
	void dumpFwError();
	int sendEapol(const uint8_t *eapol, size_t len, bool protect);
	void setLink(uint32_t state, int reason);
	const Bss *findBss(const WiFiJoinParams &p);
	virtual void configureTlc();
	void forgetBss(const uint8_t *bssid)
	{
		for (int i = 0; i < kMaxScan; i++)
			if (bss[i].valid && !memcmp(bss[i].r.bssid, bssid, 6))
				bss[i].valid = false;
	}

	static void ctlMain(void *arg, wait_result_t);
	void ctlLoop();

	/* gen3 { the AX210 generation: its state and its methods, which are in gen3/IwlGen3.inc. The inline helpers
	 * pick the ring and register formats; with gen3 false they are the 22000 family's, as before. */
	bool gen3;
	bool bz = false;                        /* gen3 with the Bz transport; known once CSR_HW_REV is read */
	void bzStep();
	uint32_t cmdQueueSize;                /* TFDs: 32, gen3 at least 128 (ax210.c min_txq_size) */
	DmaBlock prphScratch{}, prphInfo{}, iml{}, pnvmBuf{}, pnvmDesc{}, pnvmSeg[IWL_PNVM_MAX_SEGS]{};
	char pnvmName[48] = {};
	uint32_t pnvmTotal = 0;
	bool pnvmFragmented = false;
	uint32_t skuId[3] = {};               /* from ALIVE: which PNVM section is this card's */
	volatile bool imlDone = false, resetDone = false;
	/* TX write pointers: the 22000 family's wrap at 256, this generation's at 65536, for every ring size */
	uint32_t wrPtr(uint32_t count) const { return count & (gen3 ? 0xffff : kWritePtrMod - 1); }
	void wrUmacPrph(uint32_t a, uint32_t v) { wrPrph(a + (gen3 ? IWL_GEN3_UMAC_PRPH_OFFSET : 0), v); }
	virtual void rxPut(uint32_t slot, uint32_t vid);
	void rxFill();
	virtual uint32_t rxVid(uint32_t slot) const;
	bool rxFilled(uint32_t vid) const { return le32(rxBufs.va + (size_t)(vid - 1) * kRbSize) != FH_RSCSR_FRAME_INVALID; }
	uint32_t rxTake(uint32_t slot);
	bool gen3RxSkip(uint32_t slot, uint32_t off);
	bool rxJoined = false;                /* the last buffer's packet goes on in the next one */
	uint32_t crfRfId();
	void gen3PutTxCmd(uint8_t *at, const iwl_tx_cmd_gen2 &g2);
	bool allocFwSections();
	bool gen3LoadFirmware();
	int gen3LoadPnvm();
	void gen3StopHandshake();
	/* firmware with the MLD API only (the Ma parts): gen3/IwlMld.inc */
	bool mld;
	int mldMacConfig(uint32_t action, bool assoc);
	int mldLinkConfig(uint32_t action, uint32_t changes, bool active);
	int mldStaConfig(bool assoc);
	int mldAddContexts();
	int mldMacContext(uint32_t action, bool assoc);
	void mldRemoveContexts();
	/* } gen3 */
};

/* ---------------------------------------------------------------------------------------------------------- */

IwlBackend::IwlBackend(IOService *o, IOPCIDevice *p, WiFiBackendClient *c, const iwl_pci_dev *d) : owner(o), pci(p),
    client(c), dev(d)
{
	gen3 = dev->gen == IWL_GEN3;
	mld = (dev->flags & IWL_DEV_MLD) != 0;
	cmdQueueSize = gen3 ? 128 : kCmdQueueSize;
	memset(&fw, 0, sizeof fw);
	memset(bss, 0, sizeof bss);
	memset(&wpa, 0, sizeof wpa);
	memset(&sae, 0, sizeof sae);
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
	if (bz) {
		setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BZ_MAC_ACCESS_REQ);
		IODelay(2);
		return poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_STATUS, CSR_GP_CNTRL_REG_FLAG_MAC_STATUS, 15000);
	}
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
	return poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 15000);
}

void IwlBackend::releaseNic()
{
	wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~(bz ? CSR_GP_CNTRL_REG_FLAG_BZ_MAC_ACCESS_REQ :
	    CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ));
}

void IwlBackend::wrPrph(uint32_t a, uint32_t v)
{
	if (grabNic()) {
		wr(HBUS_TARG_PRPH_WADDR, (a & (gen3 ? 0x00ffffff : 0x000fffff)) | (3 << 24));
		wr(HBUS_TARG_PRPH_WDAT, v);
		releaseNic();
	}
}

uint32_t IwlBackend::rdPrph(uint32_t a)
{
	uint32_t v = 0xffffffff;
	if (grabNic()) {
		wr(HBUS_TARG_PRPH_RADDR, (a & (gen3 ? 0x00ffffff : 0x000fffff)) | (3 << 24));
		v = rd(HBUS_TARG_PRPH_RDAT);
		releaseNic();
	}
	return v;
}

void IwlBackend::setPrph(uint32_t a, uint32_t set, uint32_t clear)
{
	wrPrph(a, (rdPrph(a) & ~clear) | set);
}

/* ---- bring-up and stop of the chip, the order of iwl_trans_pcie_start_hw / _stop_device ------------------- */

/* INIT_DONE, then the MAC clock (iwl_trans_activate_nic) */
bool IwlBackend::wakeMac()
{
	if (dev->bisr_workaround)
		IOSleep(2);                     /* AX200: let the TOP FSM leave the reset */
	if (bz) {
		setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BZ_MAC_ACCESS_REQ | CSR_GP_CNTRL_REG_FLAG_MAC_INIT);
		/* a card that is gone reads all ones, the ready bit among them */
		return poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_STATUS, CSR_GP_CNTRL_REG_FLAG_MAC_STATUS, 25000) &&
		    rd(CSR_GP_CNTRL) != 0xffffffff;
	}
	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_INIT_DONE);
	return poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY, 25000);
}

/* the device takes 5 ms to come out of a software reset (iwl_trans_pcie_sw_reset, iwx_sw_reset): what is written to
 * it before that can be lost */
void IwlBackend::swReset()
{
	/* the interrupt and the poll stay off the registers meanwhile: wait for a pass that is running, then keep them out */
	inReset = true;
	if (wl && target)
		wl->runAction([](OSObject *, void *, void *, void *, void *) -> IOReturn { return kIOReturnSuccess; }, target);
	if (bz) {
		setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BZ_SW_RESET);
		IOSleep(20);
	} else {
		setBit(CSR_RESET, CSR_RESET_REG_FLAG_SW_RESET);
		IOSleep(6);
	}
	irqEmpty = 0;                           /* the vector is set up anew */
	inReset = false;
}

/* 22000 family: a bit that earlier firmware or a warm reboot can leave set, with which a reset does not clean the
 * device (iwl_trans_pcie_clear_persistence_bit). Read and written without asking for MAC access, which a device in
 * this state may not give. */
void IwlBackend::clearPersistence()
{
	auto rdRaw = [&](uint32_t a) {
		wr(HBUS_TARG_PRPH_RADDR, (a & 0x000fffff) | (3 << 24));
		return rd(HBUS_TARG_PRPH_RDAT);
	};
	uint32_t hpm = rdRaw(HPM_DEBUG);
	if ((hpm & 0xfffffff0) == 0xa5a5a5a0 || hpm == 0xffffffff || !(hpm & PERSISTENCE_BIT))
		return;                         /* no access, or nothing to do */
	if (rdRaw(PREG_PRPH_WPROT_22000) & PREG_WFPM_ACCESS) {
		LOG("the persistence bit is set and write-protected: the reset may not clean the device");
		return;
	}
	wr(HBUS_TARG_PRPH_WADDR, (HPM_DEBUG & 0x000fffff) | (3 << 24));
	wr(HBUS_TARG_PRPH_WDAT, hpm & ~PERSISTENCE_BIT);
	LOG("persistence bit cleared before the reset");
}

/* integrated 22000 parts: one power-gating cycle, and a second reset after it (iwl_pcie_gen2_force_power_gating);
 * without it a CNVi does not always leave its low-power state */
bool IwlBackend::forcePowerGating()
{
	if (!wakeMac())
		return false;
	setPrph(HPM_HIPM_GEN_CFG, HPM_HIPM_GEN_CFG_CR_FORCE_ACTIVE, 0);
	IODelay(20);
	setPrph(HPM_HIPM_GEN_CFG, HPM_HIPM_GEN_CFG_CR_PG_EN | HPM_HIPM_GEN_CFG_CR_SLP_EN, 0);
	IODelay(20);
	setPrph(HPM_HIPM_GEN_CFG, 0, HPM_HIPM_GEN_CFG_CR_FORCE_ACTIVE);
	swReset();
	return true;
}

/* iwl_pcie_gen2_apm_init before the MAC wakes: L0s off (unstable on these devices; "must always" be set), no wait for
 * the chipset's L0s, the FH wait threshold at its maximum (hardware errors under stress otherwise), and the management
 * bus may wake the link */
void IwlBackend::apmInit()
{
	setBit(CSR_GIO_CHICKEN_BITS, CSR_GIO_CHICKEN_BITS_REG_BIT_L1A_NO_L0S_RX);
	setBit(CSR_DBG_HPET_MEM_REG, CSR_DBG_HPET_MEM_REG_VAL);
	setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_HAP_WAKE);
	setBit(CSR_GIO_REG, CSR_GIO_REG_VAL_L0S_DISABLED);
}

/* iwl_pcie_rx_stop: the device stops writing receive buffers before it is reset */
void IwlBackend::stopRxDma()
{
	const uint32_t cfg = gen3 ? RFH_RXF_DMA_CFG_AX210 + IWL_GEN3_UMAC_PRPH_OFFSET : RFH_RXF_DMA_CFG;
	const uint32_t status = gen3 ? RFH_GEN_STATUS_AX210 + IWL_GEN3_UMAC_PRPH_OFFSET : RFH_GEN_STATUS;
	wrPrph(cfg, 0);
	for (int i = 0; i < 100; i++) {
		if (rdPrph(status) & RXF_DMA_IDLE)
			return;
		IODelay(10);
	}
	LOG("the receive DMA did not come to rest");
}

/* iwl_pcie_apm_stop_master */
void IwlBackend::stopMaster()
{
	if (bz) {
		/* (Linux waits 100 us and iwx 5 ms for the answer, both then 10 to 20 ms more) */
		setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BUS_MASTER_DISABLE_REQ);
		if (!poll(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BUS_MASTER_DISABLE_STATUS,
		    CSR_GP_CNTRL_REG_FLAG_BUS_MASTER_DISABLE_STATUS, 5000))
			LOG("the bus master did not stop");
		IOSleep(20);
		return;
	}
	setBit(CSR_RESET, CSR_RESET_REG_FLAG_STOP_MASTER);
	if (!poll(CSR_RESET, CSR_RESET_REG_FLAG_MASTER_DISABLED, CSR_RESET_REG_FLAG_MASTER_DISABLED, 100))
		LOG("the bus master did not stop");
}

/* CSR_HW_RF_ID is read once the NIC owns the device and its MAC is awake, as iwl_pci_gen1_2_probe does after
 * iwl_pcie_prepare_card_hw and iwl_trans_activate_nic: the radio (HR1/HR2 behind a CNVi) picks the firmware.
 * transInit() resets the device again before the firmware load. */
bool IwlBackend::readRfId()
{
	setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY);
	if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, 50000)) {
		setBit(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_PREPARE);
		if (!poll(CSR_HW_IF_CONFIG_REG, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY, CSR_HW_IF_CONFIG_REG_BIT_NIC_READY,
		    150000))
			LOG("NIC not ready at probe (HW_IF_CONFIG 0x%08x): RF id read anyway", rd(CSR_HW_IF_CONFIG_REG));
	}
	if (!wakeMac()) {
		LOG("MAC clock not ready at probe (GP_CNTRL 0x%08x)", rd(CSR_GP_CNTRL));
		if (bz)
			return false;           /* its step is behind the MAC, and without that no firmware */
	}
	if (bz)
		bzStep();
	rfId = rd(CSR_HW_RF_ID);
	if (!IWL_HW_RFID_TYPE(rfId))
		rfId = crfRfId();               /* a blank OTP: the radio module says what it is */
	if (!IWL_HW_RFID_TYPE(rfId)) {
		LOG("CSR_HW_RF_ID reads 0x%08x (no RF type): cannot pick a firmware", rfId);
		return false;
	}
	return true;
}

/* The boot-time LTR, written between the context-info kick and CPU_INIT_RUN (iwl_pcie_set_ltr): about 250 us,
 * snoop and no-snoop, to work around a ROM that sets it wrong; the firmware sets its own later. A discrete card
 * takes it in CSR_LTR_LONG_VAL_AD, an integrated (CNVi) MAC through its HPM peripheral registers. */
void IwlBackend::setLtr()
{
	const uint32_t ltr = CSR_LTR_LONG_VAL_AD_NO_SNOOP_REQ | (CSR_LTR_LONG_VAL_AD_SCALE_USEC << 26) | (250u << 16) |
	    CSR_LTR_LONG_VAL_AD_SNOOP_REQ | (CSR_LTR_LONG_VAL_AD_SCALE_USEC << 10) | 250u;
	if (dev->integrated) {
		wrPrph(HPM_MAC_LTR_CSR, HPM_MAC_LRT_ENABLE_ALL);
		wrPrph(HPM_UMAC_LTR, ltr);
	} else {
		wr(CSR_LTR_LONG_VAL_AD, ltr);
	}
}

/* The firmware can come from files that are read a minute or more into macOS. The start before that fails and leaves its
 * large pieces here for the one after it, which may not get any below 4 GiB any more. */
static IOBufferMemoryDescriptor *volatile keptMem[8];
enum { kKeepFrom = 65536 };

static bool keepMem(IOBufferMemoryDescriptor *m)
{
	for (auto &k : keptMem)
		if (OSCompareAndSwapPtr(nullptr, m, (void *volatile *)&k))
			return true;
	return false;
}

static IOBufferMemoryDescriptor *takeKept(size_t len)
{
	for (auto &k : keptMem) {
		IOBufferMemoryDescriptor *m = k;
		if (!m || !OSCompareAndSwapPtr(m, nullptr, (void *volatile *)&k))
			continue;
		if (m->getLength() == len)
			return m;
		if (!keepMem(m)) { m->complete(); m->release(); }
	}
	return nullptr;
}

bool IwlBackend::allocDma(DmaBlock &b, size_t len)
{
	if (b.va)
		return b.len >= len;
	/* below 4 GiB, contiguous: the TFD and RBD formats take 64-bit addresses, but the context info sections must
	 * not cross a 4 GiB boundary (ctxt-info.c), and below 4 GiB is the simplest way to promise that */
	b.md = takeKept(len);
	if (!b.md) {
		b.md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, len, 0x00000000FFFFF000ULL);
		if (b.md && b.md->prepare() != kIOReturnSuccess)
			OSSafeReleaseNULL(b.md);
	}
	if (!b.md)
		return false;
	UInt64 off = 0;
	IODMACommand::Segment64 seg;
	UInt32 n = 1;
	b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
	if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess ||
	    b.cmd->gen64IOVMSegments(&off, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < len) {
		freeDma(b);                     /* the next try starts from nothing */
		return false;
	}
	b.va = (uint8_t *)b.md->getBytesNoCopy();
	b.pa = seg.fIOVMAddr;
	b.len = len;
	bzero(b.va, len);
	return true;
}

void IwlBackend::freeDma(DmaBlock &b)
{
	if (loose) {
		kept += b.va ? (uint32_t)(b.len >> 10) : 0;
		b = {};
		return;
	}
	if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = nullptr; }
	if (b.md && noFiles && b.va && b.len >= kKeepFrom && keepMem(b.md))
		b.md = nullptr;
	if (b.md) { b.md->complete(); b.md->release(); b.md = nullptr; }
	b.va = nullptr;
}

/* The rings and their buffers, up to 1 MB in one piece: taken at attach, soon after the machine's start, and kept. Later
 * the memory below 4 GiB may have no such piece left, and the first join would fail for want of one. Every block is asked
 * for by itself, so a start after a partial failure takes what is still missing. */
bool IwlBackend::allocRx()
{
	return allocDma(rxFree, kRxQueueSize * (gen3 ? sizeof(iwl_rx_transfer_desc) : 8)) &&
	    allocDma(rxUsed, kRxQueueSize * (gen3 ? sizeof(iwl_rx_completion_desc) : 4)) &&
	    allocDma(rxStatus, 64) && allocDma(rxBufs, (size_t)kRxQueueSize * kRbSize);
}

bool IwlBackend::allocRings()
{
	return allocRx() && allocDma(cmdTfd, cmdQueueSize * sizeof(iwl_tfh_tfd)) &&
	    allocDma(cmdBuf, (size_t)cmdQueueSize * kCmdBufSize) &&
	    allocDma(dataTfd, kDataQueueSize * sizeof(iwl_tfh_tfd)) && allocDma(dataBc, bz ? 4096 * 2 : 4096) &&
	    allocDma(dataBuf, (size_t)kDataQueueSize * kTxBufSize);
}

/* ---- attach: map, interrupts, threads ------------------------------------------------------------------- */

/* a firmware file: embedded in this build, or read from the disk (shared/fw_file.h) */
static bool iwlFile(const char *name, const uint8_t **data, size_t *len)
{
	for (unsigned i = 0; i < anx_iwl_fw_count; i++)
		if (!strcmp(anx_iwl_fw_images[i].name, name)) {
			*data = anx_iwl_fw_images[i].data;
			*len = anx_iwl_fw_images[i].len;
			return true;
		}
	return anx_fw_get(name, data, len);
}

bool IwlBackend::attach()
{
	cmdLock = IOLockAlloc();
	evLock = IOLockAlloc();
	txLock = IOSimpleLockAlloc();
	pnLock = IOSimpleLockAlloc();
	uint32_t arg = 0;
	bool said = PE_parse_boot_argn("anxwifi_pmf", &arg, sizeof arg);
	pmfCan = !said || arg;
	pmfWide = said && arg;
	arg = 0;
	saeCan = pmfCan && (!PE_parse_boot_argn("anxwifi_sae", &arg, sizeof arg) || arg);
	if (!cmdLock || !evLock || !txLock || !pnLock)
		return false;

	anaPCIQuiet(pci);
	pci->setMemoryEnable(true);
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map || map->getLength() < (pre9000() ? 0x2000u : 0x4000u)) {
		LOG("no usable BAR0");
		return false;
	}
	regs = (volatile uint8_t *)map->getVirtualAddress();
	hwRev = rd(CSR_HW_REV);
	bz = gen3 && iwl_mac_is_bz(IWL_HW_REV_TYPE(hwRev));
	subdev = pci->configRead16(kIOPCIConfigSubSystemID);
	if (!readRfId())
		return false;
	chipName = iwl_dev_name(pci->configRead16(kIOPCIConfigDeviceID), subdev, hwRev, rfId);

	if (!allocRings())
		LOG("no memory for the rings yet: the next power-on asks again");

	/* the firmware file follows from the MAC type and step and the radio, as iwlwifi names it */
	if (!iwl_fw_file_name(dev, hwRev, rfId, fwName, sizeof fwName)) {
		LOG("%s: no firmware for MAC type 0x%x step %u with RF type 0x%x", chipName, IWL_HW_REV_TYPE(hwRev),
		    IWL_HW_REV_STEP(hwRev), IWL_HW_RFID_TYPE(rfId));
		return false;
	}
	if (!gen3 || !iwl_pnvm_file_name(dev, hwRev, rfId, pnvmName, sizeof pnvmName))
		pnvmName[0] = 0;
	const uint8_t *img;
	size_t imgLen;
	/* a build with firmware in it may have been given one file only: there the platform NVM is asked for, not required */
	if (!iwlFile(fwName, &img, &imgLen) || (!anx_iwl_fw_count && pnvmName[0] && !iwlFile(pnvmName, &img, &imgLen))) {
		/* both at once, so that the card starts once, with everything it wants */
		const char *need[] = { fwName, pnvmName };
		anx_fw_need(need, pnvmName[0] ? 2 : 1);
		LOG("%s needs %s%s%s, not in this build (%u firmware files embedded) and not read from the disk yet", chipName,
		    fwName, pnvmName[0] ? " and " : "", pnvmName, anx_iwl_fw_count);
		noFiles = true;
		return false;
	}
	iwlFile(fwName, &img, &imgLen);
	int r = iwl_fw_parse(img, imgLen, &fw);
	if (r != IWL_FW_OK || fw.n_rt == 0) {
		LOG("firmware %s: parse error %d", fwName, r);
		return false;
	}
	fwParsed = true;
	LOG("firmware %s: %s, %u sections (lmac %u, umac %u, paging %u)%s%s", fwName, fw.name, fw.n_rt,
	    fw.n_lmac, fw.n_umac, fw.n_paging, pnvmName[0] ? ", platform NVM " : "", pnvmName);

	wl = IOWorkLoop::workLoop();
	if (!wl)
		return false;
	/* transInit() sets the device up for MSI-X. These cards offer plain MSI too, and macOS takes that unless told
	 * otherwise: then no interrupt would ever come. So ask for MSI-X, and poll if we do not get it */
	const bool msi = pre9000();                     /* but the 8000 family, which has MSI only */
	if (pci->configureInterrupts(msi ? kIOInterruptTypePCIMessaged : kIOInterruptTypePCIMessagedX, 1, 1) !=
	    kIOReturnSuccess)
		LOG("%s refused", msi ? "MSI" : "MSI-X");
	for (int i = 0, type = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++) {
		LOG("interrupt source %d: type 0x%x", i, type);
		if ((type & (kIOInterruptTypePCIMessagedX | (msi ? kIOInterruptTypePCIMessaged : 0))) && irqIndex < 0)
			irqIndex = i;
	}
	target = OSTypeAlloc(AnxIwlTarget);
	if (!target || !target->initTarget(this))
		return false;
	/* registering a message interrupt switches bus mastering on: the card must have forgotten earlier rings by then */
	stopMaster();
	swReset();
	if (irqIndex >= 0 && !pci->findPCICapability(kIOPCIMSIXCapability, &msixAt))
		msixAt = 0;
	if (irqIndex >= 0) {
		irq = IOInterruptEventSource::interruptEventSource(target,
		    [](OSObject *o, IOInterruptEventSource *, int n) { ((AnxIwlTarget *)o)->be->interrupt(nullptr, n); },
		    pci, irqIndex);
		if (!irq || wl->addEventSource(irq) != kIOReturnSuccess) {
			LOG("cannot use interrupt source %d: polling only", irqIndex);
			OSSafeReleaseNULL(irq);
		}
	} else {
		LOG("no MSI-X interrupt: polling only");
	}
	anaPCIQuiet(pci);
	/* a backstop for lost interrupts, and the only RX path when there is no interrupt */
	poller = IOTimerEventSource::timerEventSource(target,
	    [](OSObject *o, IOTimerEventSource *t) { ((AnxIwlTarget *)o)->be->pollTick(t); });
	if (!poller || wl->addEventSource(poller) != kIOReturnSuccess)
		return false;

	ctlRunning = true;
	if (kernel_thread_start(&IwlBackend::ctlMain, this, &ctlThread) != KERN_SUCCESS) {
		ctlRunning = false;
		ctlThread = nullptr;
		return false;
	}
	sleepWake = registerPrioritySleepWakeInterest(onSleepWake, this);
	if (!sleepWake)
		LOG("no news of sleep and wake: the card will not work after a sleep");
	LOG("%s (8086:%04x/%04x, %s) hw_rev 0x%08x rf_id 0x%08x, BAR0 %llu KiB, interrupt %s", chipName, dev->device,
	    subdev, dev->integrated ? "integrated CNVi" : "discrete", hwRev, rfId,
	    (unsigned long long)map->getLength() / 1024, irq ? (msi ? "MSI" : "MSI-X") : "none (polling)");
	return true;
}

/* Asleep the card has no power: its firmware and registers are gone, and with them what it was told of our memory. So it is
 * stopped before (as iwlwifi does when the card is not to wake the machine); on waking the front end hears of a fatal
 * error and answers with powerOn(), which begins with the card's reset, and joins again. Before a restart or shutdown the
 * card is stopped too: nothing may write to memory that the next system owns. */
IOReturn IwlBackend::onSleepWake(void *self, void *, UInt32 what, IOService *, void *arg, vm_size_t)
{
	IwlBackend *b = (IwlBackend *)self;
	switch (what) {
	case kIOMessageSystemWillSleep:
	case kIOMessageSystemWillPowerOff:
	case kIOMessageSystemWillRestart:
		b->asleep = true;
		__sync_synchronize();
		if (b->gate.wait()) {                    /* a start or stop that runs ends first */
			b->slept |= b->up || b->blocked;
			b->stopCard();
		} else {
			LOG("the card is still being started or stopped as the machine goes down");
			b->slept = true;
			anaPCIQuiet(b->pci);
		}
		break;
	case kIOMessageSystemHasPoweredOn:
		b->asleep = false;
		if (b->slept)
			b->post(EV_WOKE);
		b->slept = false;
		break;
	default:
		return kIOReturnUnsupported;
	}
	if (arg)
		((sleepWakeNote *)arg)->returnValue = 0;        /* done already */
	return kIOReturnSuccess;
}

/* The control thread ends. The first thing every destructor does: the thread uses what a subclass owns, and its functions */
void IwlBackend::ctlEnd()
{
	if (sleepWake) {
		sleepWake->remove();
		sleepWake = nullptr;
	}
	asleep = true;
	quitting = true;
	__sync_synchronize();
	gate.drain();
	if (ctlThread) {
		post(EV_QUIT);
		anaThreadEnd(&ctlThread, &ctlRunning, "AnathemaWiFi: Intel");
	}
}

IwlBackend::~IwlBackend()
{
	ctlEnd();
	stopCard();
	if (poller) { poller->cancelTimeout(); wl->removeEventSource(poller); OSSafeReleaseNULL(poller); }
	if (irq) { irq->disable(); wl->removeEventSource(irq); OSSafeReleaseNULL(irq); }
	loose = !anaPCIOff(pci) && ran;
	OSSafeReleaseNULL(wl);
	OSSafeReleaseNULL(target);
	OSSafeReleaseNULL(map);
	DmaBlock *const blocks[] = { &ctxt, &rxFree, &rxUsed, &rxStatus, &rxBufs, &cmdTfd, &cmdBuf, &dataTfd, &dataBc, &dataBuf };
	for (DmaBlock *b : blocks)
		freeDma(*b);
	for (auto &b : fwSec)
		freeDma(b);
	DmaBlock *const blocks3[] = { &prphScratch, &prphInfo, &iml, &pnvmBuf, &pnvmDesc };
	for (DmaBlock *b : blocks3)
		freeDma(*b);
	for (auto &b : pnvmSeg)
		freeDma(b);
	for (auto &b : left)
		freeDma(b);
	if (kept)
		LOG("the card doesn't confirm that it is off the bus: %u KB it could write to are not given back", kept);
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
	/* software reset, then wake the MAC */
	if (dev->gen == IWL_GEN2)
		clearPersistence();
	swReset();
	if (dev->gen == IWL_GEN2 && dev->integrated && !forcePowerGating()) {
		LOG("MAC clock not ready for the power-gating cycle (GP_CNTRL 0x%08x)", rd(CSR_GP_CNTRL));
		return false;
	}
	apmInit();
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_SW_BIT_RFKILL);
	wr(CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED);
	if (!wakeMac()) {
		LOG("MAC clock not ready (GP_CNTRL 0x%08x)", rd(CSR_GP_CNTRL));
		return false;
	}
	fwDead = false;
	confMsix(MSIX_FH_INT_CAUSES_Q0 | MSIX_FH_INT_CAUSES_FH_ERR, MSIX_HW_INT_CAUSES_REG_ALIVE |
	    MSIX_HW_INT_CAUSES_REG_CT_KILL | MSIX_HW_INT_CAUSES_REG_RF_KILL | (gen3 ? MSIX_HW_INT_CAUSES_REG_RESET_DONE : 0));
	readMac();
	if (radioOff()) {
		/* loading firmware into a card whose radio is off leads nowhere (iwx_run_init_mvm_ucode refuses too) */
		LOG("the radio is switched off (RF-kill): waiting for the switch");
		return false;
	}

	/* RX queue 0: free RBDs (64-bit: address | vid), used RBDs (32-bit vid), status, the buffers */
	if (!allocRings()) {
		LOG("no memory for the rings");
		return false;
	}
	rxFill();
	/* the command queue: TFDs and one buffer per slot */
	bzero(cmdTfd.va, cmdTfd.len);
	cmdWrite = 0;
	dataQueue = -1;
	/* shadow registers (iwl_pcie_gen2_nic_init) */
	setBit(CSR_MAC_SHADOW_REG_CTRL, 0x800fffff);
	return loadFirmware();
}

/* From here on the card may use the bus: to fetch what it is told to, and for its interrupt messages. Only after a reset, when
 * it holds no ring address but the ones it gets from us; transStop() ends it */
void IwlBackend::busOn()
{
	ran = true;
	anaPCIMaster(pci, !gate.late());
}

/* MSI-X: every cause on vector 0 (iwl_pcie_conf_msix_hw with one vector: shared, no auto-clear); which ones are on.
 * A reset clears the table and the masks. Error causes are cleared here too, as iwlwifi does before a start; none was
 * ever left over on the real card so far (it would be logged). */
void IwlBackend::confMsix(uint32_t fhOn, uint32_t hwOn)
{
	busOn();
	wrUmacPrph(UREG_CHICK, UREG_CHICK_MSIX_ENABLE);
	for (int i = 0; i < 16; i++)
		wr8(CSR_MSIX_RX_IVAR(i), MSIX_NON_AUTO_CLEAR_CAUSE);
	for (int i = 0; i < 48; i++)
		wr8(CSR_MSIX_IVAR(i), MSIX_NON_AUTO_CLEAR_CAUSE);
	uint32_t fh = rd(CSR_MSIX_FH_INT_CAUSES_AD), hw = rd(CSR_MSIX_HW_INT_CAUSES_AD);
	if ((hw & fwErrCauses()) || (fh & MSIX_FH_INT_CAUSES_FH_ERR))
		LOG("causes from before the reset: hw 0x%08x, fh 0x%08x", hw, fh);
	wr(CSR_MSIX_FH_INT_CAUSES_AD, MSIX_FH_INT_CAUSES_FH_ERR);
	wr(CSR_MSIX_HW_INT_CAUSES_AD, fwErrCauses());
	hwErrOn = hwOn & fwErrCauses();
	wr(CSR_MSIX_FH_INT_MASK_AD, ~fhOn);
	wr(CSR_MSIX_HW_INT_MASK_AD, ~hwOn);
}

/* the firmware is ALIVE: from now on its errors are its own. iwlwifi, too, unmasks only ALIVE while it loads
 * (iwl_enable_fw_load_int_ctx_info) and the rest after it */
void IwlBackend::watchErrors()
{
	hwErrOn = fwErrCauses();
	wr(CSR_MSIX_HW_INT_MASK_AD, rd(CSR_MSIX_HW_INT_MASK_AD) & ~hwErrOn);
}

/* the card's address: CSR strap, else OTP (iwl_set_hw_address_from_csr); bytes 3..0 in the first word */
void IwlBackend::readMac()
{
	const uint32_t at = bz ? CSR_MAC_ADDR_BASE_BZ - CSR_MAC_ADDR0_OTP : 0;
	uint8_t m[6];
	/* (Bz has the second strap word where CSR_GIO_REG is, and apmInit() sets a bit there: a strap without its first four
	 * bytes is an empty one) */
	bool sure = macFrom(CSR_MAC_ADDR0_STRAP + at, CSR_MAC_ADDR1_STRAP + at, m) && (!bz || m[0] || m[1] || m[2] || m[3]);
	if (!sure)
		sure = macFrom(CSR_MAC_ADDR0_OTP + at, CSR_MAC_ADDR1_OTP + at, m);
	keepMac(m, sure);
}

/* an address out of two registers, bytes 3..0 in the first word. Only what is read twice in a row counts: one odd answer and
 * the card would have another address than the interface, and nobody would hear from it until the next start */
bool IwlBackend::macFrom(uint32_t r0, uint32_t r1, uint8_t *m)
{
	uint32_t a0 = rd(r0), a1 = rd(r1) & 0xffff;
	bool same = false;
	for (int i = 0; i < 10 && !same; i++) {
		uint32_t b0 = rd(r0), b1 = rd(r1) & 0xffff;
		same = a0 == b0 && a1 == b1;
		a0 = b0;
		a1 = b1;
	}
	m[0] = a0 >> 24; m[1] = a0 >> 16; m[2] = a0 >> 8; m[3] = a0; m[4] = a1 >> 8; m[5] = a1;
	return same && macOk(m);
}

/* the address of the first good start stays: the interface was made with it */
void IwlBackend::keepMac(const uint8_t *m, bool sure)
{
	if (!macRead) {
		memcpy(permMac, m, 6);
		macRead = sure;
	} else if (memcmp(permMac, m, 6)) {
		LOG("the card gives another address (%02x:%02x:%02x:%02x:%02x:%02x): the first one stays", m[0], m[1], m[2], m[3],
		    m[4], m[5]);
	}
	memcpy(mac, userMacSet ? userMac : permMac, 6);
}

/* iwl_pcie_ctxt_info_init + iwl_pcie_init_fw_sec: each firmware section in its own DMA block */
bool IwlBackend::loadFirmware()
{
	if (gen3)
		return gen3LoadFirmware();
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

	if (!allocFwSections())
		return false;
	unsigned s = 0;
	for (unsigned i = 0; i < fw.n_lmac; i++) ci->lmac_img[i] = fwSec[s++].pa;
	for (unsigned i = 0; i < fw.n_umac; i++) ci->umac_img[i] = fwSec[s++].pa;
	for (unsigned i = 0; i < fw.n_paging; i++) ci->virtual_img[i] = fwSec[s++].pa;

	alive = false;
	__sync_synchronize();
	/* kick the firmware self-load: the device reads the context info on the write of the high half */
	wr(CSR_CTXT_INFO_BA, (uint32_t)ctxt.pa);
	wr(CSR_CTXT_INFO_BA + 4, (uint32_t)(ctxt.pa >> 32));
	setLtr();
	wrPrph(UREG_CPU_INIT_RUN, 1);
	/* hand the device its free RBs (the write index must be a multiple of 8 on the 22000 family) */
	rxWrite = kRxQueueSize - 8;
	rxKick();
	return true;
}

#include "gen3/IwlGen3.inc"
#include "gen3/IwlMld.inc"

void IwlBackend::transStop()
{
	if (!regs)
		return;
	if (gen3)
		gen3StopHandshake();
	wr(CSR_MSIX_FH_INT_MASK_AD, 0xffffffff);
	wr(CSR_MSIX_HW_INT_MASK_AD, 0xffffffff);
	/* _iwl_trans_pcie_gen2_stop_device: no more DMA, then the reset, then the MAC back to sleep */
	stopRxDma();
	releaseNic();
	stopMaster();
	swReset();
	wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~(bz ? CSR_GP_CNTRL_REG_FLAG_MAC_INIT : CSR_GP_CNTRL_REG_FLAG_INIT_DONE));
	anaPCIQuiet(pci);
	alive = false;
	IOSimpleLockLock(txLock);
	dataQueue = -1;
	dataWrite = dataRead = 0;
	txClosed = true;
	IOSimpleLockUnlock(txLock);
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
	/* ring positions, compared modulo the ring as iwl_pcie_rx_handle does: the count the device gives may or may not
	 * run on past the ring's end */
	uint32_t closed = ((iwl_rb_status *)rxStatus.va)->closed_rb_num & (kRxQueueSize - 1);
	uint32_t n = 0;
	while (rxRead != closed && n < kRxQueueSize) {
		uint32_t slot = rxRead & (kRxQueueSize - 1);
		uint32_t vid = rxTake(slot);
		const uint8_t *rb = rxBufs.va + (size_t)(vid - 1) * kRbSize;
		uint32_t off = 0;
		while (off + 8 <= kRbSize && !(gen3 && gen3RxSkip(slot, off))) {
			uint32_t lnf = le32(rb + off);
			uint32_t len = lnf & FH_RSCSR_FRAME_SIZE_MSK;
			if (lnf == FH_RSCSR_FRAME_INVALID || len == 0 || off + 4 + len > kRbSize)
				break;
			handlePacket(rb + off + 4, len);
			off += (4 + len + FH_RSCSR_FRAME_ALIGN - 1) & ~(FH_RSCSR_FRAME_ALIGN - 1);
		}
		/* give the same buffer back at the write position */
		rxPut(rxWrite & (kRxQueueSize - 1), vid);
		rxWrite++;
		rxRead = (rxRead + 1) & (kRxQueueSize - 1);
		n++;
	}
	if (n) {
		__sync_synchronize();
		rxKick();
	}
}

void IwlBackend::interrupt(IOInterruptEventSource *, int count)
{
	if (inReset)
		return;                         /* (the reset clears causes and masks) */
	if (legacyInterrupt(count))
		return;
	uint32_t fh = rd(CSR_MSIX_FH_INT_CAUSES_AD), hw = rd(CSR_MSIX_HW_INT_CAUSES_AD);
	if (irq)
		irqCount++;
	if (fh == 0xffffffff && hw == 0xffffffff) {
		/* no card answers (pulled, or without power): these are no causes, and too hot or RF-kill would be read
		 * out of them. One end for all; pollTick() comes by every 5 ms until the control thread has acted on it */
		if (!fwDead) {
			LOG("the card does not answer (all ones)");
			fwDead = true;
			post(EV_FW_ERROR);
		}
		return;
	}
	wr(CSR_MSIX_FH_INT_CAUSES_AD, fh);
	wr(CSR_MSIX_HW_INT_CAUSES_AD, hw);
	if (hw & MSIX_HW_INT_CAUSES_REG_RESET_DONE)
		resetDone = true;               /* gen3: the answer to gen3StopHandshake() */
	if (gen3 && (hw & MSIX_HW_INT_CAUSES_REG_IML))
		imlDone = true;
	fhCauses(fh);
	if (hw & MSIX_HW_INT_CAUSES_REG_ALIVE)
		rxKick();                       /* the RFH is configured now: restock (rx.c) */
	if ((hw & hwErrOn) || (fh & MSIX_FH_INT_CAUSES_FH_ERR)) {
		LOG("firmware error (hw causes 0x%08x, fh causes 0x%08x)", hw, fh);
		fwDead = true;
		post(EV_FW_ERROR);
	}
	if (hw & MSIX_HW_INT_CAUSES_REG_RF_KILL)
		post(EV_RF_KILL);
	if (hw & MSIX_HW_INT_CAUSES_REG_CT_KILL)
		post(EV_CT_KILL);
	uint32_t before = rxRead;
	rxHandle();
	/* MSI-X auto-masks the vector after it fires: unmask vector 0. But not at once if nothing came of it time and
	 * again: a card whose causes read as zero, or as some old value, never gets them taken back, sends the next message
	 * the moment the vector opens, and a processor does nothing else any more. pollTick() opens it then. A card that
	 * sends messages whether its vector is closed or not (20000 in a second kept 1.3 processors busy) has all
	 * its messages masked in the PCI configuration until then. To stop listening alone saves nothing: measured, the
	 * delivery costs a whole processor */
	irqEmpty = rxRead != before ? 0 : irqEmpty + 1;
	if (irq && irqEmpty >= kEmptyIrqs) {
		if (irqOn && !irqHeld) {
			irqHeld = true;
			irq->disable();
			irqMask(true);
		}
		return;
	}
	wr(CSR_MSIX_AUTOMASK_ST_AD, 1);
}

void IwlBackend::pollTick(IOTimerEventSource *t)
{
	if (!up && !regs)
		return;
	bool storming = stormTick();
	if (inReset || (asleep && !gate.busy())) {
		/* next time */
	} else if (!irq) {
		interrupt(nullptr, 0);          /* nobody else reads the causes */
	} else {
		/* a message that got lost is the last one: the card masks its vector with each, until interrupt() opens it
		 * again. So look at the causes too, not at the receive ring alone. Once is seldom: come back soon */
		uint32_t before = rxRead, n = irqCount;
		bool closed = irqEmpty >= kEmptyIrqs && irqOn && !fwDead, cause = false;
		/* in a storm this runs every millisecond, and a card gone wrong may show a cause each time that nothing comes
		 * of. The ring costs nothing to look at, the registers do: they get every tenth look */
		if (!storming || ++stormLooks % 10 == 0)
			cause = irqOn && !fwDead && causesWait();
		if (closed)
			irqEmpty = kEmptyIrqs - 2;      /* one more try, until something is received again */
		if (cause) {
			interrupt(nullptr, 0);
			irqCount = n;                   /* (it counts the card's own) */
		} else {
			rxHandle();
			if (closed)
				wr(CSR_MSIX_AUTOMASK_ST_AD, 1);
		}
		if (rxRead != before)
			pollFound++;
		if (closed || ((cause || rxRead != before) && n == irqSeen))
			pollSoon = 200;
		else if (pollSoon)
			pollSoon--;
		irqSeen = n;
		irqRelease();
	}
	t->setTimeoutMS(storming ? 1 : irq && !pollSoon ? 100 : 5);
}

/* does the card wait for somebody to see to a cause that is switched on? */
bool IwlBackend::causesWait() const
{
	return (rd(CSR_MSIX_FH_INT_CAUSES_AD) & ~rd(CSR_MSIX_FH_INT_MASK_AD)) ||
	    (rd(CSR_MSIX_HW_INT_CAUSES_AD) & ~rd(CSR_MSIX_HW_INT_MASK_AD));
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
	while (!(events & mask) && !givesUp()) {
		if (fwDead && !(mask & EV_FW_ERROR))
			break;                          /* nothing will come any more */
		if (IOLockSleepDeadline(evLock, &events, deadline, THREAD_UNINT) == THREAD_TIMED_OUT)
			break;
	}
	uint32_t got = givesUp() ? mask & EV_QUIT : events & mask;
	events &= ~got;
	IOLockUnlock(evLock);
	return got;
}

/* the firmware stopped answering without raising an error (iwx_watchdog): treat it as one */
void IwlBackend::fwFailed(const char *what)
{
	LOG("%s: the firmware hangs", what);
	fwDead = true;
	post(EV_FW_ERROR);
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
	if (fwDead || givesUp())
		return kWiFiErrIO;
	IOLockLock(cmdLock);
	uint32_t idx = cmdWrite & (cmdQueueSize - 1);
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
	/* the device's write pointers wrap where they do whatever the ring's size (iwlwifi max_tfd_queue_size) */
	wr(HBUS_TARG_WRPTR, (0u << 16) | wrPtr(cmdWrite));

	int ret = kWiFiOK;
	if (!(waitEvents(EV_CMD_DONE, ms) & EV_CMD_DONE)) {
		bool cut = givesUp();                   /* says nothing about the firmware */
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
		/* most commands answer with a status word: 0 is success */
		uint32_t st = le32(cmdResp);
		if (group == LONG_GROUP && cmd == ADD_STA) {
			if ((st & 0xff) != IWL_ADD_STA_SUCCESS) {
				LOG("command %02x.%02x refused: status 0x%x", group, cmd, st);
				ret = kWiFiErrIO;
			}
			st = 0;
		}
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
			if (gen3 && plen >= IWL_ALIVE_V6_SKU_ID_OFF + 12)
				for (int i = 0; i < 3; i++)
					skuId[i] = le32(p + IWL_ALIVE_V6_SKU_ID_OFF + 4 * i);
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
	case WIDE_ID(REGULATORY_AND_NVM_GROUP, PNVM_INIT_COMPLETE_NTFY):
		if (plen >= 4 && le32(p))
			LOG("PNVM: the firmware reports status 0x%x", le32(p));
		post(EV_PNVM_DONE);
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
			else if (!n->start)
				sessionOn = false;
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
	case WIDE_ID(LEGACY_GROUP, MCC_CHUB_UPDATE_CMD):
		/* the firmware found out the country (iwl_mvm_rx_chub_update_mcc): it applies it once we say so too */
		if (plen >= 3 && lar) {
			IOLockLock(evLock);
			mccFound = le16(p);
			mccSource = p[2];
			IOLockUnlock(evLock);
			post(EV_COUNTRY);
		}
		break;
	case WIDE_ID(PHY_OPS_GROUP, CT_KILL_NOTIFICATION):
		LOG("critical temperature: %u degrees", plen >= 2 ? le16(p) : 0);
		post(EV_CT_KILL);
		break;
	case WIDE_ID(MAC_CONF_GROUP, CHANNEL_SWITCH_START_NOTIF):
		IOLockLock(evLock);
		if (csaAt)
			csaAt = 1;                      /* the AP goes now */
		IOLockUnlock(evLock);
		post(EV_BSS_CHANGED);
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
	/* everything before the scheduler's SSN is done. A place outside what is queued is not believed: the ring would
	 * count as full of frames that nobody sent */
	uint32_t was = txWaiting(), to = ssn & (kDataQueueSize - 1);
	if (((to - dataRead) & (kDataQueueSize - 1)) <= was)
		dataRead = to;
	txProgressMs = nowMs();
	anx_tx_meter_done(&txMeter, was - txWaiting(), txWaiting(), txProgressMs);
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
	/* gen3 has the longer descriptor (v3): the first 20 bytes are the same, the rest is not */
	const uint32_t descLen = gen3 ? IWL_RX_DESC_SIZE_V3 : IWL_RX_DESC_SIZE_V1;
	if (len < descLen + 10)
		return;
	uint16_t mpduLen = le16(p + RX_MPDU_LEN_OFF);
	uint32_t status = le32(p + RX_MPDU_STATUS_OFF);
	const uint8_t *energy = p + (gen3 ? RX_MPDU_V3_ENERGY_A_OFF : RX_MPDU_ENERGY_A_OFF);
	int8_t rssi = anx_rx_rssi(energy[0], energy[1]);
	uint8_t chan = p[gen3 ? RX_MPDU_V3_CHANNEL_OFF : RX_MPDU_CHANNEL_OFF];
	rxGp2 = le32(p + (gen3 ? RX_MPDU_V3_GP2_OFF : RX_MPDU_GP2_OFF));
	const uint8_t *f = p + descLen;
	uint32_t avail = len - descLen;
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
		/* the firmware put 2 bytes before the payload to align it: after the MAC header, and after the CCMP header
		 * when it decrypted the frame (iwx_rx_mpdu_mq). Take them out */
		uint32_t hl = anx_rx_pad_at(f, (status & IWL_RX_MPDU_STATUS_DECRYPTED) != 0);
		if (mpduLen < hl + 2 || mpduLen > sizeof rxPad)
			return;
		memcpy(rxPad, f, hl);
		memcpy(rxPad + hl, f + hl + 2, mpduLen - hl - 2);
		f = rxPad;
		mpduLen -= 2;
	}
	deliverMpdu(f, mpduLen, status, rssi, chan);
}

/* a received frame, whichever way the hardware described it: status in the bits of IWL_RX_MPDU_STATUS_* */
void IwlBackend::deliverMpdu(const uint8_t *f, uint32_t len, uint32_t status, int8_t rssi, uint8_t channel)
{
	switch (f[0] & 0x0c) {
	case 0x00:
		handleMgmt(f, len, rssi, channel, status);
		break;
	case 0x08:
		if (linkState != kLinkDown && !memcmp(f + 10, cur.r.bssid, 6)) {
			cur.r.rssi = rssi;
			stats.rssi = rssi;
		}
		handleData(f, len, status);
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

/* a deauthentication, disassociation or action frame in our access point's name, to us or to everybody: may it be acted
 * on? A protected one loses its CCMP header, a group addressed one the element with its MIC */
bool IwlBackend::mgmtBelieved(const uint8_t *&f, uint32_t &len, uint32_t status)
{
	const bool group = f[4] & 1, sealed = f[1] & 0x40;
	bool opened = false;
	IOLockLock(evLock);
	const bool on = pmf.on && pmf.keyed;
	IOLockUnlock(evLock);
	if (!on)                                        /* ... nor has anybody a key to protect it with */
		return !group && !sealed;
	if (sealed) {
		/* a whole frame, under the pairwise key (number 0), that the card has decrypted and checked */
		if (group || len < 24 + 8 || len > sizeof rxPad || (f[1] & 0x84) || (f[22] & 0x0f) || f[24 + 3] >> 6 ||
		    !(status & IWL_RX_MPDU_STATUS_DECRYPTED) || !(status & IWL_RX_MPDU_STATUS_MIC_OK)) {
			stats.rxErrors++;
			return false;
		}
		IOSimpleLockLock(pnLock);
		int fresh = anx_ccmp_replay_check(&rxPtk, anx_ccmp_replay_counter(f, len), anx_ccmp_hdr_pn(f + 24));
		IOSimpleLockUnlock(pnLock);
		if (!fresh) {
			stats.rxDropped++;
			stats.dropReplayed++;
			return false;
		}
		if (f != rxPad)
			memcpy(rxPad, f, 24);
		memmove(rxPad + 24, f + 32, len - 32);
		f = rxPad;
		len -= 8;
		opened = true;
	}
	size_t n = len;
	uint8_t out[4];
	uint16_t trid;
	read_random(&trid, sizeof trid);
	const uint64_t now = nowMs();
	IOLockLock(evLock);
	enum anx_pmf_verdict v = anx_pmf_rx(&pmf, f, &n, opened, now, trid, out);
	if (v == ANX_PMF_REPLY) {
		memcpy(saReply, out, 4);
		saReplyDue = true;
		events |= EV_SA_REPLY;
	} else if (v == ANX_PMF_ASK) {
		memcpy(saAsk, out, 4);
		saAskDue = true;
		events |= EV_SA_ASK;
	}
	if (v == ANX_PMF_REPLY || v == ANX_PMF_ASK)
		IOLockWakeup(evLock, &events, false);
	const uint32_t clear = pmf.clear, forged = pmf.forged, replayed = pmf.replayed;
	IOLockUnlock(evLock);
	len = (uint32_t)n;
	if (v == ANX_PMF_ASK) {
		LOG("%s in clear in the access point's name: not believed, asking it", (f[0] & 0xf0) == 0xc0 ? "a deauthentication" : "a disassociation");
	} else if (v == ANX_PMF_DROP && !opened) {
		stats.rxDropped++;
		if (!pmfLogAt || now - pmfLogAt >= 10000) {
			pmfLogAt = now;
			LOG("a management frame (0x%02x) that the access point did not protect: ignored (so far %u in clear, %u with a wrong check, %u old)",
			    f[0], clear, forged, replayed);
		}
	}
	return v == ANX_PMF_PASS;
}

void IwlBackend::handleMgmt(const uint8_t *f, uint32_t len, int8_t rssi, uint8_t channel, uint32_t status)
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
			if (sub == 0x80) {
				client->wifiBeacon(f, len);
				ownBeacon(f, len, channel);
			}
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
		if (n > sizeof b.ies) {                 /* cut between elements, never in one */
			uint32_t o = 0;
			while (o + 2 <= sizeof b.ies && o + 2 + ies[o + 1] <= sizeof b.ies)
				o += 2 + ies[o + 1];
			n = o;
		}
		b.r.iesLen = (uint16_t)n;
		memcpy(b.ies, ies, b.r.iesLen);
		b.r.ies = b.ies;
		b.seenAt = nowMs();
		client->wifiScanResult(b.r);
		return;
	}
	/* frames from the AP we are joining */
	if (memcmp(f + 16, cur.r.bssid, 6))
		return;
	if (sub == 0xc0 || sub == 0xa0 || sub == 0xd0) {
		if (linkState == kLinkDown || (memcmp(f + 4, mac, 6) && !(f[4] & 1)) || !mgmtBelieved(f, len, status))
			return;
	} else if (memcmp(f + 4, mac, 6)) {
		return;
	}
	if (sub == 0xb0 || sub == 0x10 || sub == 0x30) {   /* authentication, (re)association response */
		IOLockLock(evLock);
		if (saeWanted && sub == 0xb0) {         /* several frames, and which of them counts sae.c says */
			if (saeGot < 4 && len > 24 && len - 24 <= sizeof saeIn[0].body) {
				saeIn[saeGot].len = (uint16_t)(len - 24);
				memcpy(saeIn[saeGot++].body, f + 24, len - 24);
				events |= EV_AUTH;
				IOLockWakeup(evLock, &events, false);
			}
			IOLockUnlock(evLock);
			return;
		}
		if (answerWanted != (sub == 0x30 ? 0x10 : sub)) {
			IOLockUnlock(evLock);
			return;
		}
		answerWanted = 0;                       /* the first one counts: another could take its place before the join has read it */
		mgmtLen = len < sizeof mgmtFrame ? len : sizeof mgmtFrame;
		memcpy(mgmtFrame, f, mgmtLen);
		events |= sub == 0xb0 ? EV_AUTH : EV_ASSOC;
		if (sub != 0xb0 && len >= 28 && le16(f + 26) == 0)
			assocDone = true;                       /* status 0: message 1 of the 4-way handshake follows */
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
	} else if ((sub == 0xc0 || sub == 0xa0) && linkState != kLinkDown) {    /* deauthentication, disassociation */
		IOLockLock(evLock);
		const bool again = events & EV_DEAUTH;  /* the control thread has yet to act on the one before: anybody can send them without end */
		IOLockUnlock(evLock);
		if (again)
			return;
		deauthReason = len >= 26 ? le16(f + 24) : 0;
		LOG("%s by the access point, reason %u", sub == 0xc0 ? "deauthenticated" : "disassociated", deauthReason);
		post(EV_DEAUTH);
	} else if (sub == 0xd0 && len >= 26 + 5 && f[24] == 0 && f[25] == 4) {  /* spectrum management: channel switch */
		anx_bss_params p;
		anx_bss_params_parse(&p, f + 26, len - 26, 0, channel);
		announceSwitch(p);
	}
}

/* a beacon of the AP we are with: what it asks of its clients now, and its clock */
void IwlBackend::ownBeacon(const uint8_t *f, uint32_t len, uint8_t channel)
{
	anx_bss_params p;
	uint64_t tsf;
	anx_bss_params_parse(&p, f + 36, len - 36, le16(f + 34), channel);
	memcpy(&tsf, f + 24, 8);
	IOLockLock(evLock);
	bssNow = p;
	bcnGp2 = rxGp2;
	bcnTsf = tsf;
	bcnSeen = true;
	if (macAssoc && (anx_bss_params_differ(&p, &bssTold) || (p.hasTim && !timingTold))) {
		events |= EV_BSS_CHANGED;
		IOLockWakeup(evLock, &events, false);
	}
	IOLockUnlock(evLock);
	announceSwitch(p);
}

/* the AP says it will change channel after csaCount beacons */
void IwlBackend::announceSwitch(const anx_bss_params &p)
{
	if (!p.csa || linkState != kLinkUp || p.csaChannel == cur.r.channel)
		return;                         /* (some go on announcing it when they are there) */
	uint32_t bi = cur.r.beaconInterval ? cur.r.beaconInterval : 100;
	IOLockLock(evLock);
	bool first = csaAt == 0;
	csaChannel = p.csaChannel;
	csaAt = nowMs() + (uint64_t)p.csaCount * bi * 1024 / 1000 + 5;
	txQuiet = p.csaQuiet;
	IOLockUnlock(evLock);
	if (first) {
		LOG("the AP goes to channel %u in %u beacons%s", p.csaChannel, p.csaCount, p.csaQuiet ? ", quiet until then" : "");
		post(EV_BSS_CHANGED);
	}
}

/* A group frame under WPA2 on the 8000 family, where it isn't known whether the card decrypts them. Says who did, once per
 * join for each answer, and reads the frame itself if that was asked for. Returns the length to go on with: len for the frame
 * as it is, less for the plain one in rxSoft, 0 for neither */
uint32_t IwlBackend::groupFrame(const uint8_t *f, uint32_t len, uint32_t hl, uint32_t status)
{
	if ((status & IWL_RX_MPDU_STATUS_DECRYPTED) && (status & IWL_RX_MPDU_STATUS_MIC_OK)) {
		if (!groupRx.card++)
			LOG("broadcasts under WPA2: decrypted by the card (status 0x%08x)", status);
		return len;
	}
	if (!swGroup) {
		if (!groupRx.left++ && !groupRx.card)           /* else it is that frame's fault, not the card's way */
			LOG("broadcasts under WPA2: the card left one encrypted (status 0x%08x); anxwifi_swgroup=1 has the driver "
			    "read them", status);
		return len;                                     /* counted and dropped by the caller, as before */
	}
	uint32_t n = 0;
	if (len >= hl + 16 && len <= sizeof rxSoft) {
		AES_CTX ctx;
		uint8_t idx = f[hl + 3] >> 6;
		IOSimpleLockLock(pnLock);
		bool have = softGtk[idx].valid;
		if (have)
			memcpy(&ctx, &softGtk[idx].ctx, sizeof ctx);
		IOSimpleLockUnlock(pnLock);
		if (have)
			n = anx_ccmp_soft_open(&ctx, f, len, hl, rxSoft);
	}
	if (n && !groupRx.soft++)
		LOG("broadcasts under WPA2: decrypted by the driver (status 0x%08x)", status);
	else if (!n && !groupRx.unread++)
		LOG("broadcasts under WPA2: the driver couldn't read one (status 0x%08x, %u bytes, key %u)", status, len,
		    len > hl + 3 ? f[hl + 3] >> 6 : 0);
	return n;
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
		stats.dropPieces++;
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
	/* before our own ones are dropped: they come back under the group key too, and answer who decrypts in any network */
	if ((fc & 0x4000) && (f[4] & 1) && pre9000()) {
		uint32_t n = groupFrame(f, len, hl, status);
		if (!n) {
			stats.rxErrors++;
			return;
		}
		if (n != len) {
			f = rxSoft;
			len = n;
			status |= IWL_RX_MPDU_STATUS_DECRYPTED | IWL_RX_MPDU_STATUS_MIC_OK;     /* by us */
		}
	}
	/* our own broadcast, which the AP sends to its whole network, us too: IPv6 would take its own probe for somebody
	 * else's and give its address up (net80211 ieee80211_inputm, is_rx_mcastecho) */
	if ((f[4] & 1) && !memcmp(f + 16, mac, 6))
		return;
	if (anx_rx_duplicate(lastSeq, f)) {     /* sent again because our acknowledgement was lost */
		stats.rxDropped++;
		stats.dropTwice++;
		return;
	}
	if (fc & 0x4000) {
		/* protected: the firmware decrypted it and left the CCMP header (MIC stripped) */
		if (!(status & IWL_RX_MPDU_STATUS_DECRYPTED) || !(status & IWL_RX_MPDU_STATUS_MIC_OK) || len < hl + 8) {
			stats.rxErrors++;
			return;
		}
		const uint8_t *ch = f + hl;
		/* to us alone only the pairwise key counts, number 0: everybody on the network has the group key */
		if (!(f[4] & 1) && ch[3] >> 6) {
			stats.rxDropped++;
			return;
		}
		/* per key (a rekeyed group key starts again from its RSC) and, within a key, per TID: PNs of different
		 * TIDs are not ordered among themselves, so one counter for all of them drops genuine frames */
		struct anx_ccmp_replay *rc = (f[4] & 1) ? &rxGtk[ch[3] >> 6] : &rxPtk;
		IOSimpleLockLock(pnLock);
		int ctr = anx_ccmp_replay_counter(f, len);
		uint64_t pn = anx_ccmp_hdr_pn(ch), now = nowMs();
		int fresh = anx_ccmp_replay_check(rc, ctr, pn), lost = 0;
		if (fresh)
			anx_replay_row_note(&row, rc, f[4] & 1, ctr, pn, 1);
		else
			lost = anx_replay_row_refused(&row, rc, f[4] & 1, ctr, pn, now);
		IOSimpleLockUnlock(pnLock);
		if (lost)
			post(EV_NUMBERS);
		if (!fresh) {
			stats.rxDropped++;
			stats.dropReplayed++;
			return;
		}
		hl += 8;
	} else if (keysSet) {
		/* the port is protected: only EAPOL may come in clear */
		if (len < hl + 8 || f[hl + 6] != 0x88 || f[hl + 7] != 0x8e) {
			stats.rxDropped++;
			stats.dropClear++;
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
	if (eth[12] == 0x88 && eth[13] == 0x8e)
		eapolProtected = (fc & 0x4000) != 0;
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

/* rate_n_flags for frames we send at a fixed rate: the lowest basic rate, on the first antenna the NVM allows (A on 2x2
 * parts; a 1x1 such as the AX101 may have only one) */
uint32_t IwlBackend::basicRate() const
{
	static const uint8_t cck[] = { 2, 4, 11, 22 }, ofdm[] = { 12, 18, 24, 36, 48, 72, 96, 108 };
	uint32_t ant = (validTx & 1 ? 1 : validTx & 2 ? 2 : 1) << RATE_MCS_ANT_POS;
	uint8_t r = bssTold.lowestBasic;
	if (cur.r.channel <= 14)
		for (uint32_t i = 0; i < sizeof cck; i++)
			if (cck[i] == r)
				return ant | RATE_MCS_MOD_TYPE_CCK | i;
	for (uint32_t i = 0; i < sizeof ofdm; i++)
		if (ofdm[i] == r)
			return ant | RATE_MCS_MOD_TYPE_LEGACY_OFDM | i;
	return ant | (cur.r.channel <= 14 ? RATE_MCS_MOD_TYPE_CCK : RATE_MCS_MOD_TYPE_LEGACY_OFDM);
}

int IwlBackend::sendFrame(const uint8_t *hdr, uint32_t hdrLen, const uint8_t *body, uint32_t bodyLen, bool encrypt,
    bool mgmt, bool tlcRate)
{
	if (dataQueue < 0)
		return kWiFiErrNotUp;
	uint32_t pad = (hdrLen & 3) ? 2 : 0;
	const uint32_t cmdLen = gen3 ? sizeof(iwl_tx_cmd_gen3) : sizeof(iwl_tx_cmd_gen2);
	uint32_t total = 4 + cmdLen + hdrLen + pad + bodyLen;
	if (total > kTxBufSize)
		return kWiFiErrInval;
	IOSimpleLockLock(txLock);
	if (txClosed && !mgmt) {
		/* the link is being taken down: a frame queued behind the flush would be in the queue when it is removed */
		IOSimpleLockUnlock(txLock);
		return kWiFiErrNotUp;
	}
	if (noRoom(!mgmt && tlcRate)) {                 /* (tlcRate: not for EAPOL) */
		IOSimpleLockUnlock(txLock);
		return kWiFiErrBusy;
	}
	uint32_t idx = dataWrite & (kDataQueueSize - 1);
	uint8_t *b = dataBuf.va + (size_t)idx * kTxBufSize;
	iwl_cmd_header *h = (iwl_cmd_header *)b;
	h->cmd = TX_CMD;
	h->group_id = 0;
	h->sequence = QUEUE_TO_SEQ(dataQueue) | INDEX_TO_SEQ(idx);
	iwl_tx_cmd_gen2 g3tc, *tc = gen3 ? &g3tc : (iwl_tx_cmd_gen2 *)(b + 4);   /* gen3: rewritten below */
	bzero(tc, sizeof *tc);
	tc->len = (uint16_t)(hdrLen + bodyLen);
	tc->offload_assist = (uint16_t)(((hdrLen / 2) << TX_CMD_OFFLD_MH_SIZE) | (pad ? (1u << TX_CMD_OFFLD_PAD) : 0));
	/* data frames once TLC is configured: the firmware's rate scaling picks the rate (no CMD_RATE, rate 0, as
	 * iwlmvm sends them); management and EAPOL frames: the network's lowest basic rate, which is the one every station
	 * of it has to hear (iwx_tx_fill_cmd, iwl_mvm_mac_ctxt_get_lowest_rate). An AP whose low rates are switched off
	 * does not answer 1 Mb/s */
	tlcRate = tlcRate && tlcSet && !mgmt;
	tc->flags = (tlcRate ? 0 : IWL_TX_FLAGS_CMD_RATE) | (encrypt ? 0 : IWL_TX_FLAGS_ENCRYPT_DIS) |
	    (mgmt ? IWL_TX_FLAGS_HIGH_PRI : 0);
	tc->rate_n_flags = tlcRate ? 0 : basicRate();
	if (gen3)
		gen3PutTxCmd(b + 4, *tc);
	uint8_t *mh = b + 4 + cmdLen;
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
	/* byte count table entry: the scheduler sizes the transmission from it, so a wrong one shows only on a card (or
	 * on a model that checks it) */
	((uint16_t *)dataBc.va)[idx] = gen3 ? iwl_gen3_bc_entry(hdrLen + bodyLen, tfd->num_tbs) :
	    iwl_gen2_bc_entry(hdrLen + bodyLen, tfd->num_tbs);
	if (!txPending())
		anx_tx_meter_begin(&txMeter, txProgressMs = nowMs());   /* the watchdog counts from here as well */
	dataWrite++;
	__sync_synchronize();
	wr(HBUS_TARG_WRPTR, ((uint32_t)dataQueue << 16) | wrPtr(dataWrite));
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
	if (txQuiet) {
		/* the AP is changing channel and wants silence: wifiTxSpace() says when it goes on */
		txFull = true;
		return kWiFiErrBusy;
	}
	uint8_t hdr[24] = {};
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
	 * encrypted (the group key handshake), unless the AP asked in clear: it repeats message 3 that way when message 4
	 * was lost, and has no key yet to read a protected answer with */
	int r = sendFrame(hdr, 24, body, (uint32_t)(len - 14 + 8), keysSet && (!eapol || eapolProtected), false, !eapol);
	if (r == kWiFiErrBusy) {
		IOSimpleLockLock(txLock);
		/* a TX response may have come in since sendFrame looked: then there is room already */
		bool full = noRoom(!eapol);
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

int IwlBackend::sendEapol(const uint8_t *eapol, size_t len, bool protect)
{
	uint8_t eth[14 + 512];
	if (len > 512)
		return kWiFiErrInval;
	memcpy(eth, cur.r.bssid, 6);
	memcpy(eth + 6, mac, 6);
	eth[12] = 0x88; eth[13] = 0x8e;
	memcpy(eth + 14, eapol, len);
	uint8_t hdr[24] = {}, body[8 + 512];
	wle16(hdr, 0x0108);
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);
	memcpy(hdr + 10, mac, 6);
	memcpy(hdr + 16, cur.r.bssid, 6);
	static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };
	memcpy(body, snap, 8);
	memcpy(body + 8, eapol, len);
	/* EAPOL of the 4-way handshake goes out unencrypted (the PTK is installed after message 4); later ones (the
	 * group key handshake) are protected with the PTK, as 802.11 wants once a pairwise key is in place. A message the
	 * AP sent in clear although we have the key is a repeat by an AP that has not: it is answered in clear */
	return sendFrame(hdr, 24, body, (uint32_t)(8 + len), protect, true);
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
	watchErrors();
	if (gen3 && gen3LoadPnvm() != kWiFiOK)
		return kWiFiErrIO;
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
	LOG("NVM version 0x%04x, SKU 0x%x, tx/rx antennas 0x%x/0x%x, %u channels, LAR %s, MAC %02x:%02x:%02x:%02x:%02x:%02x",
	    nvm.nvm_version, nvm.mac_sku_flags, validTx, validRx, nvm.n_channels, nvm.lar_enabled ? "on" : "off",
	    permMac[0], permMac[1], permMac[2], permMac[3], permMac[4], permMac[5]);
	skuFlags = nvm.mac_sku_flags;
	lar = nvm.lar_enabled != 0;
	setChannelMap(nvm.channel_profile, nvm.n_channels);
	keepChannelMap();

	if (userMacSet) {
		LOG("station address %02x:%02x:%02x:%02x:%02x:%02x (set by the client)", mac[0], mac[1], mac[2], mac[3],
		    mac[4], mac[5]);
	}

	iwl_tx_ant_cfg_cmd ant = { validTx };
	sendCmd(TX_ANT_CONFIGURATION_CMD, 0, &ant, sizeof ant);
	/* no PHY_CONFIGURATION_CMD: this firmware does its own calibrations at init, and neither iwlmvm (only without
	 * unified firmware) nor iwx (only for SISO diversity parts) sends it one */

	/* The rest of the runtime set-up that iwlmvm's iwl_mvm_up() and OpenBSD's iwx_init_hw() send after the
	 * firmware is up. The model accepts these without needing them; real firmware expects them. BT coex goes
	 * Wi-Fi only (no BT shared antenna). SoC config (iwl_set_soc_latency): a discrete card (AX200) says so and has
	 * no crystal latency; a CNVi (AX201/AX101/AX203) gives the platform's crystal latency, LTR apply delay and,
	 * on Tiger Lake, the low-latency crystal flag (the device table row). Device power is CAM (no power save; flags 0). Reduced scan config gives the chains only (v5:
	 * no broadcast station). Beacon filtering is off (all zero), because beacon loss is timed from received
	 * beacons. A refusal is logged, not fatal. */
	iwl_bt_coex_cmd bt = { BT_COEX_WIFI, 0 };
	iwl_soc_configuration_cmd soc = { SOC_CONFIG_CMD_FLAGS_DISCRETE, 0 };
	if (dev->integrated) {
		soc.flags = ((uint32_t)dev->ltr_delay << 2 & SOC_FLAGS_LTR_APPLY_DELAY_MASK) |
		    (dev->low_latency_xtal ? SOC_CONFIG_CMD_FLAGS_LOW_LATENCY : 0);
	}
	soc.latency = dev->xtal_latency;                /* 0 on the AX200; the AX210 (discrete) has 500 us */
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

	/* an empty threshold list hands the firmware the job of throttling and stopping a card that gets too hot
	 * (iwx_send_temp_report_ths_cmd, iwl_mvm_up) */
	if (fw.capa[IWL_UCODE_TLV_CAPA_CT_KILL_BY_FW / 32] & (1u << (IWL_UCODE_TLV_CAPA_CT_KILL_BY_FW % 32))) {
		iwl_temp_report_ths_cmd th;
		bzero(&th, sizeof th);
		if (sendCmd(WIDE_ID(PHY_OPS_GROUP, TEMP_REPORTING_THRESHOLDS_CMD), 0, &th, sizeof th))
			LOG("temperature control refused by the firmware");
	}

	if (lar)
		askCountry();
	return kWiFiOK;
}

/* LAR (location-aware regulatory, set in most cards' NVM): the firmware keeps TX off and only scans passively until it has a
 * country; like iwlmvm's iwl_mvm_init_mcc and iwx's iwx_send_update_mcc_cmd, ask for "ZZ" (world) with source GET_CURRENT,
 * which lets the firmware keep what it knows (BIOS, beacons). A country somebody gave is asked for by name */
void IwlBackend::askCountry()
{
	char cc[2];
	IOLockLock(evLock);
	memcpy(cc, country, 2);
	mccFound = 0;
	IOLockUnlock(evLock);
	if (cc[0] != '0')
		updateCountry((uint16_t)(cc[0] << 8 | cc[1]), MCC_SOURCE_MCC_API);
	else
		updateCountry((uint16_t)('Z' << 8 | 'Z'), (fw.api[IWL_UCODE_TLV_API_WIFI_MCC_UPDATE / 32] &
		    (1u << (IWL_UCODE_TLV_API_WIFI_MCC_UPDATE % 32))) ? MCC_SOURCE_GET_CURRENT : MCC_SOURCE_OLD_FW);
}

/* the list just set is the card's own */
void IwlBackend::keepChannelMap()
{
	memcpy(nvmFlags, chFlags, sizeof nvmFlags);
	nvmKnown = chKnown;
}

/* no usable answer about a country: the card's own list again, not that of the country before (the firmware keeps to its own
 * rules in any case). Without a line: whoever calls this has said why */
void IwlBackend::ownChannelMap()
{
	memcpy(chFlags, nvmFlags, sizeof chFlags);
	chKnown = nvmKnown;
}

/* tell the firmware the country; its answer is the list of channels with what is allowed on them */
int IwlBackend::updateCountry(uint16_t mcc, uint8_t source)
{
	iwl_mcc_update_cmd mc;
	bzero(&mc, sizeof mc);
	mc.mcc = mcc;
	mc.source_id = source;
	uint8_t rsp[kCmdRespSize];              /* all that arrived: 110 channels on an AX210, 115 on a BE200, we use the first 51 */
	uint32_t n = sizeof rsp;
	const uint8_t ver = iwl_fw_notif_version(&fw, LONG_GROUP, MCC_UPDATE_CMD, 4);
	iwl_mcc_answer a;
	int rc = sendCmd(MCC_UPDATE_CMD, 0, &mc, sizeof mc, rsp, &n);
	/* (no channels at all would read as "nothing known, all allowed") */
	if (rc || !iwl_mcc_parse(ver, rsp, n, &a) || !a.n_channels) {
		LOG("LAR: country \"%c%c\" failed (%d, %u bytes, version %u): the card's own channels, scans may stay passive", mcc >> 8,
		    mcc & 0xff, rc, n, ver);
		ownChannelMap();
		return rc ? rc : kWiFiErrIO;
	}
	LOG("LAR: regulatory domain \"%c%c\" (status %u, source 0x%x), %u channels", a.mcc >> 8, a.mcc & 0xff,
	    a.status, a.source_id, a.n_channels);
	setChannelMap((const uint32_t *)(rsp + a.channels), a.n_channels);
	return kWiFiOK;
}

/* the channels of the NVM's and the country answer's lists, in their order (iwx_nvm_channels_8000) */
static const uint8_t nvmChannels[51] = {
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
	36, 40, 44, 48, 52, 56, 60, 64, 68, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136,
	140, 144, 149, 153, 157, 161, 165, 169, 173, 177, 181
};

void IwlBackend::setChannelMap(const uint32_t *flags, uint32_t n)
{
	uint32_t ok = 0;
	bool g5 = !skuFlags || (skuFlags & NVM_MAC_SKU_FLAGS_BAND_5_2_ENABLED);
	bool g24 = !skuFlags || (skuFlags & NVM_MAC_SKU_FLAGS_BAND_2_4_ENABLED);
	for (uint32_t i = 0; i < sizeof nvmChannels; i++) {
		chFlags[i] = i < n ? flags[i] : 0;
		if (!(nvmChannels[i] <= 14 ? g24 : g5))
			chFlags[i] = 0;                 /* the list alone does not say what the SKU leaves out */
		ok += chFlags[i] & NVM_CHANNEL_VALID;
	}
	chKnown = n != 0;
	LOG("%u channels may be used here", ok);
}

bool IwlBackend::channelOk(uint8_t ch) const
{
	for (uint32_t i = 0; i < sizeof nvmChannels; i++)
		if (nvmChannels[i] == ch)
			return !chKnown || (chFlags[i] & NVM_CHANNEL_VALID);
	return false;
}

/* (1.5) at any time; the control thread passes it on while the firmware runs, powerOn() otherwise */
int IwlBackend::setCountry(const char cc[2])
{
	bool world = cc[0] == '0' && cc[1] == '0';
	if (!world && (cc[0] < 'A' || cc[0] > 'Z' || cc[1] < 'A' || cc[1] > 'Z'))
		return kWiFiErrInval;
	IOLockLock(evLock);
	bool same = !memcmp(country, cc, 2);
	memcpy(country, cc, 2);
	if (!same) {
		mccFound = 0;
		if (up && lar) {
			mccFound = world ? (uint16_t)('Z' << 8 | 'Z') : (uint16_t)(cc[0] << 8 | cc[1]);
			mccSource = world ? MCC_SOURCE_GET_CURRENT : MCC_SOURCE_MCC_API;
			events |= EV_COUNTRY;
			IOLockWakeup(evLock, &events, false);
		}
	}
	IOLockUnlock(evLock);
	if (!same && up && !lar)
		LOG("country %c%c: this card's NVM has its own fixed channel list", cc[0], cc[1]);
	return kWiFiOK;
}

int IwlBackend::powerOn()
{
	return gate.run(asleep, slept, [this] { return back.start(pci, [this] { return start(); }); }, [this] { stopCard(); });
}

int IwlBackend::start()
{
	if (up)
		return kWiFiOK;
	if (!fwParsed)
		return kWiFiErrIO;
	irqSwitch(true);
	poller->setTimeoutMS(5);
	IOLockLock(evLock);
	events = 0;
	IOLockUnlock(evLock);
	blocked = 0;
	irqCount = pollFound = 0;
	if (!transInit()) {
		bool off = radioOff();
		transStop();
		if (off) {
			blocked = kRadioSwitchedOff;
			radioSwitch();                  /* listen for the switch */
			return kWiFiErrRadioOff;
		}
		return kWiFiErrIO;
	}
	int r = fwInit();
	/* the last commands of the set-up may be refused, but not because the firmware died under them */
	if (!r && fwDead) {
		LOG("the firmware died during its set-up");
		r = kWiFiErrIO;
	}
	if (r) {
		transStop();
		return r;
	}
	up = true;
	/* if it died just now, the control thread may have had the news while nothing was up, and thrown it away */
	__sync_synchronize();
	if (fwDead)
		post(EV_FW_ERROR);
	return kWiFiOK;
}

void IwlBackend::powerOff()
{
	gate.off(asleep, [this] { stopCard(); }, [] {});
}

void IwlBackend::stopCard()
{
	if (blocked) {
		/* stopped already, listening for the radio switch or cooling down: not any more */
		blocked = 0;
		if (regs)
			maskRfKill();
		irqSwitch(false);
		anaPCIQuiet(pci);
	}
	if (!up)
		return;
	LOG("power off after %u interrupts (%u receive passes only the poll found)", irqCount, pollFound);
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
	irqSwitch(false);
	staAdded = macAdded = phyAdded = bound = keysSet = macAssoc = sessionOn = false;
}

void IwlBackend::getCapabilities(WiFiCapabilities *c) const
{
	bzero(c, sizeof *c);
	memcpy(c->mac, mac, 6);
	c->bands = (!skuFlags || (skuFlags & NVM_MAC_SKU_FLAGS_BAND_2_4_ENABLED) ? 1 << kWiFiBand2GHz : 0) |
	    (!skuFlags || (skuFlags & NVM_MAC_SKU_FLAGS_BAND_5_2_ENABLED) ? 1 << kWiFiBand5GHz : 0);
	c->securities = kWiFiSecOpen | kWiFiSecWPA2PSK | (saeCan ? kWiFiSecWPA3SAE : 0);
	c->flags = kCapHardwareCrypto | kCapInternalSupplicant | kCapExternalSupplicant | (pmfCan ? kCapProtectedMgmt : 0);
	c->maxScanSSIDs = 1;
	strlcpy(c->chip, chipName, sizeof c->chip);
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
	const uint8_t scanVer = iwl_fw_cmd_version(&fw, LONG_GROUP, SCAN_REQ_UMAC, 15);
	uint64_t scanStart = nowMs();
	bzero(&s, sizeof s);
	scanUid = (scanUid + 1) & 0xff;
	s.uid = scanUid;
	s.ooc_priority = 2;                  /* IWL_SCAN_PRIORITY_EXT_6 */
	/* adaptive dwell, as iwlmvm always asks for (iwl_mvm_scan_umac_dwell_v11): the firmware stays longer on a channel
	 * where it hears access points, up to so many TU more in the whole scan. A real AX201 missed a third of them without */
	s.general_params.flags = IWL_UMAC_SCAN_GEN_FLAGS_V2_PASS_ALL | IWL_UMAC_SCAN_GEN_FLAGS_V2_ADAPTIVE_DWELL |
	    (q.passive ? IWL_UMAC_SCAN_GEN_FLAGS_V2_FORCE_PASSIVE : 0) |
	    (q.ssidLen ? IWL_UMAC_SCAN_GEN_FLAGS_V2_USE_ALL_RX_CHAINS : 0);
	s.general_params.adwell_default_2g = 2;
	s.general_params.adwell_default_5g = 8;
	s.general_params.adwell_default_social_chn = 10;
	s.general_params.adwell_max_budget = q.ssidLen ? 100 : 300;
	s.channel_params.flags = IWL_SCAN_CHANNEL_FLAG_ENABLE_CHAN_ORDER;
	s.channel_params.n_aps_override[0] = 10;
	s.channel_params.n_aps_override[1] = 2;
	s.general_params.active_dwell[0] = s.general_params.active_dwell[1] = 10;
	s.general_params.passive_dwell[0] = s.general_params.passive_dwell[1] = 110;
	s.general_params.scan_start_mac_or_link_id = kMacId;
	bool linked = linkState >= kLinkKeying;
	if (linked) {
		/* with a link the firmware goes back to the AP between channels: traffic goes on and beacons are heard
		 * (iwx_scan_umac_dwell_v11, iwl_mvm_scan_type "wild") */
		s.general_params.max_out_of_time[0] = s.general_params.max_out_of_time[1] = IWL_SCAN_MAX_OUT_OF_TIME;
		s.general_params.suspend_time[0] = s.general_params.suspend_time[1] = IWL_SCAN_SUSPEND_TIME;
	}
	int n = 0;
	auto addChan = [&](uint8_t ch) {
		if (n >= SCAN_MAX_NUM_CHANS_V3 || !channelOk(ch))
			return;                         /* (a channel this card may not use here) */
		iwl_scan_set_channel(&s.channel_params.channel_config[n++], scanVer, ch, ch <= 14 ? PHY_BAND_24 : PHY_BAND_5, !q.passive);
	};
	if (q.nChannels) {
		for (int i = 0; i < q.nChannels && i < kWiFiMaxScanChannels; i++)
			addChan(q.channels[i]);
	} else {
		/* every channel the NVM and the country allow (iwx_umac_scan_fill_channels_v5) */
		for (uint8_t ch : nvmChannels)
			addChan(ch);
	}
	if (!n) {
		LOG("scan: none of the %u channels asked for may be used here", q.nChannels);
		return kWiFiOK;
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
	int r = sendCmd(WIDE_ID(LONG_GROUP, SCAN_REQ_UMAC), scanVer, &s, sizeof s);
	if (r) {
		scanning = false;
		return r;
	}
	return finishScan(scanStart);
}

/* The end of a scan. The access point's key messages are answered by this thread, and it gives up after some three seconds, sooner than
 * a scan of all channels ends: so a key message ends the scan (what was found counts), and the control loop answers it */
uint32_t IwlBackend::waitScan(uint32_t mask, uint32_t ms)
{
	bool keys = linkState == kLinkUp && keysSet && !externalSupplicant;
	/* an access point waits 200 ms for a key message's answer, and a second for "still there", then it forgets us */
	const uint32_t urgent = keys ? EV_EAPOL | EV_SA_REPLY : 0;
	uint32_t got = waitEvents(mask | urgent, ms);
	if (!(got & urgent))
		return got;
	if (!(got & mask)) {
		LOG("%s from the access point: the scan ends early", got & EV_EAPOL ? "a key message" : "a question");
		abortScan();
		got |= waitEvents(mask, 1000);
	}
	post(got & urgent);
	return got & mask;
}

/* wait for a scan the firmware has taken, and count what came in since it started */
int IwlBackend::finishScan(uint64_t scanStart)
{
	uint32_t got = waitScan(EV_SCAN_DONE | EV_QUIT, linkState >= kLinkKeying ? 25000 : 10000);
	scanning = false;
	if (!(got & EV_SCAN_DONE)) {
		sendScanAbort(true);
		return kWiFiErrTimeout;
	}
	/* no names or addresses here: the kernel log goes into bug reports, and these are the neighbours' */
	int found = 0, on5 = 0, best = -128;
	for (int i = 0; i < kMaxScan; i++) {
		if (!bss[i].valid || bss[i].seenAt < scanStart)
			continue;
		found++;
		on5 += bss[i].r.channel > 14;
		if (bss[i].r.rssi > best)
			best = bss[i].r.rssi;
	}
	LOG("scan %u done: %d networks seen, %d of them on 5 GHz, strongest %d dBm", scanUid, found, on5, best);
	return kWiFiOK;
}

/* ---- join ------------------------------------------------------------------------------------------------- */

/* The PHY context (the channel) lives from a join to the leaving, so a join never moves one to another band by MODIFY:
 * this firmware (capability BINDING_CDB_SUPPORT) wants it removed and added for that (iwl_mvm_phy_ctxt_changed,
 * iwx_phy_ctxt_update). RLC_CONFIG_CMD then says which antennas to receive on and how many chains to keep on
 * (iwx_phy_send_rlc, iwl_mvm_phy_send_rlc); without it the firmware is never told. As iwlmvm does for a one-stream
 * link: every chain the card has, all the time, so it can combine them (maximum ratio combining); iwx keeps one on. */
int IwlBackend::addPhyContext(uint8_t channel)
{
	int r;
	removePhyContext();
	iwl_phy_context_cmd phy;
	bzero(&phy, sizeof phy);
	phy.id_and_color = kPhyId;
	phy.action = FW_CTXT_ACTION_ADD;
	phy.ci.channel = channel;
	phy.ci.band = channel <= 14 ? PHY_BAND_24 : PHY_BAND_5;
	phy.ci.width = IWL_PHY_CHANNEL_MODE20;
	phy.ci.ctrl_pos = IWL_PHY_CTRL_POS_ABOVE;
	phy.lmac_id = 0;                        /* the only one, but for CDB parts (AX411), which we do not drive */
	if ((r = sendCmd(PHY_CONTEXT_CMD, phyCtxtVer(), &phy, sizeof phy))) return r;
	phyAdded = true;
	phyChannel = channel;
	return sendRlc();
}

int IwlBackend::sendRlc()
{
	iwl_rlc_config_cmd rlc;
	bzero(&rlc, sizeof rlc);
	rlc.phy_id = kPhyId;
	uint32_t chains = (uint32_t)__builtin_popcount(validRx & 7);
	rlc.rx_chain_info = (validRx & 7) << PHY_RX_CHAIN_VALID_POS | chains << PHY_RX_CHAIN_CNT_POS |
	    chains << PHY_RX_CHAIN_MIMO_CNT_POS;
	return sendCmd(WIDE_ID(DATA_PATH_GROUP, RLC_CONFIG_CMD), 2, &rlc, sizeof rlc);
}

void IwlBackend::removePhyContext()
{
	if (!phyAdded)
		return;
	iwl_phy_context_cmd phy;
	bzero(&phy, sizeof phy);
	phy.id_and_color = kPhyId;
	phy.action = FW_CTXT_ACTION_REMOVE;
	phy.ci.channel = phyChannel;
	phy.ci.band = phyChannel <= 14 ? PHY_BAND_24 : PHY_BAND_5;
	phy.ci.width = IWL_PHY_CHANNEL_MODE20;
	phy.ci.ctrl_pos = IWL_PHY_CTRL_POS_ABOVE;
	sendCmd(PHY_CONTEXT_CMD, phyCtxtVer(), &phy, sizeof phy);
	phyAdded = false;
}

/* the AP moved to another channel of the same band: the PHY context goes with it, everything bound to it stays
 * (iwx_phy_ctxt_update) */
int IwlBackend::movePhyContext(uint8_t channel)
{
	iwl_phy_context_cmd phy;
	bzero(&phy, sizeof phy);
	phy.id_and_color = kPhyId;
	phy.action = FW_CTXT_ACTION_MODIFY;
	phy.ci.channel = channel;
	phy.ci.band = channel <= 14 ? PHY_BAND_24 : PHY_BAND_5;
	phy.ci.width = IWL_PHY_CHANNEL_MODE20;
	phy.ci.ctrl_pos = IWL_PHY_CTRL_POS_ABOVE;
	int r = sendCmd(PHY_CONTEXT_CMD, phyCtxtVer(), &phy, sizeof phy);
	if (r) return r;
	phyChannel = channel;
	return sendRlc();
}

/*
 * The MAC context: our address, the AP's, and what its network asks of every station in it: the rates of our
 * acknowledgements, slot, preamble, 802.11g protection, and once associated the AID and the clock of its DTIM beacons
 * (iwx_mac_ctxt_cmd_common, iwx_mac_ctxt_cmd_fill_sta; iwl_mvm_mac_ctxt_cmd_sta). bssTold holds the network's side.
 * ac[] goes by access category, each with the FIFO it uses.
 */
int IwlBackend::macContext(uint32_t action, bool assoc)
{
	if (mld)
		return mldMacContext(action, assoc);
	iwl_mac_ctx_cmd m;
	bzero(&m, sizeof m);
	m.id_and_color = kMacId;
	m.action = action;
	if (action != FW_CTXT_ACTION_REMOVE) {
		m.mac_type = FW_MAC_TYPE_BSS_STA;
		memcpy(m.node_addr, mac, 6);
		memcpy(m.bssid_addr, cur.r.bssid, 6);
		m.cck_rates = bssTold.ackCck;
		m.ofdm_rates = bssTold.ackOfdm;
		m.short_slot = bssTold.shortSlot ? MAC_FLG_SHORT_SLOT : 0;
		m.cck_short_preamble = bssTold.shortPreamble ? MAC_FLG_SHORT_PREAMBLE : 0;
		m.protection_flags = bssTold.erpProtect ? MAC_PROT_FLG_TGG_PROTECT : 0;
		/* beacons always come up: our beacon loss timer and the AP's changes live on them */
		m.filter_flags = MAC_FILTER_IN_BEACON | MAC_FILTER_ACCEPT_GRP;
		for (int i = 0; i < 4; i++) {
			m.ac[i].cw_min = 15; m.ac[i].cw_max = 1023; m.ac[i].aifsn = 2; m.ac[i].fifos_mask = txFifoMask(i);
		}
		uint32_t bi = cur.r.beaconInterval ? cur.r.beaconInterval : 100;
		m.sta.bi = bi;
		m.sta.dtim_interval = bi * bssTold.dtimPeriod;
		m.sta.listen_interval = 10;
		if (assoc) {
			m.sta.is_assoc = 1;
			m.sta.assoc_id = aid;
			IOLockLock(evLock);
			bool clock = bcnSeen && bssNow.hasTim;
			uint32_t off = bssNow.dtimCount * bi * 1024, gp2 = bcnGp2;
			uint64_t tsf = bcnTsf;
			timingTold = clock;
			IOLockUnlock(evLock);
			if (clock) {
				m.sta.dtim_time = gp2 + off;
				m.sta.dtim_tsf = tsf + off;
				m.sta.assoc_beacon_arrive_time = gp2;
			}
		}
	}
	finishMacCtx(m);
	int r = sendCmd(MAC_CONTEXT_CMD, 0, &m, sizeof m);
	if (!r)
		macAssoc = assoc;
	return r;
}

/* the AP accepted us: the MAC context with the association, the station with its AID */
void IwlBackend::setAssociated()
{
	macContext(FW_CTXT_ACTION_MODIFY, true);
	addStation(true);
}

/* a beacon differs from what the firmware was told (an 802.11b station came or went, the slot changed, or it is the
 * first one with the DTIM clock): iwx_mac_ctxt_task, iwx_updateprot, iwx_updateslot */
void IwlBackend::followBeacon()
{
	if (!macAssoc || !macAdded)
		return;
	IOLockLock(evLock);
	anx_bss_params now = bssNow;
	bool news = bcnSeen && (anx_bss_params_differ(&now, &bssTold) || (now.hasTim && !timingTold));
	IOLockUnlock(evLock);
	if (!news)
		return;
	if (anx_bss_params_differ(&now, &bssTold))
		LOG("the AP's network: protection %s, %s slots, %s preambles, DTIM every %u beacons, acknowledgements 0x%x/0x%02x",
		    now.erpProtect ? "on" : "off", now.shortSlot ? "short" : "long", now.shortPreamble ? "short" : "long",
		    now.dtimPeriod, now.ackCck, now.ackOfdm);
	bssTold = now;
	macContext(FW_CTXT_ACTION_MODIFY, true);
}

/* the announced channel switch is due: go along when the new channel is one we can use in the same band, else leave
 * (and the front end joins again) */
void IwlBackend::channelSwitch()
{
	IOLockLock(evLock);
	uint8_t ch = csaChannel;
	bool quiet = txQuiet;
	csaAt = 0;
	IOLockUnlock(evLock);
	if (linkState == kLinkUp && ch != cur.r.channel) {
		bool sameBand = (ch <= 14) == (cur.r.channel <= 14);
		if (sameBand && channelOk(ch) && movePhyContext(ch) == kWiFiOK) {
			LOG("followed the AP from channel %u to %u", cur.r.channel, ch);
			cur.r.channel = ch;
			for (auto &b : bss)
				if (b.valid && !memcmp(b.r.bssid, cur.r.bssid, 6))
					b.r.channel = ch;
			lastBeaconMs = nowMs();
		} else {
			LOG("the AP goes to channel %u, where we do not follow: leaving", ch);
			forgetBss(cur.r.bssid);
			doDisconnect(4 /* inactivity */, !quiet);
		}
	}
	txQuiet = false;
	if (txFull) {
		txFull = false;
		client->wifiTxSpace();
	}
}

int IwlBackend::addContexts(const Bss &b)
{
	int r;
	if ((r = addPhyContext(b.r.channel))) return r;
	if (mld)
		return mldAddContexts();

	if ((r = macContext(macAdded ? FW_CTXT_ACTION_MODIFY : FW_CTXT_ACTION_ADD, false))) return r;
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
	if (mld)
		return mldStaConfig(assoc);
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
	if (!allocRings())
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
	int made = iwl_scd_queue_made(&rsp, n);
	if (made < 0) {
		LOG("SCD_QUEUE_CONFIG: no queue (%u bytes, queue %u flags 0x%x)", n, rsp.queue_number, rsp.flags);
		/* should there be one after all: the next one for this station and TID would stop the firmware (0x20103522) */
		removeDataQueue();
		return kWiFiErrIO;
	}
	IOSimpleLockLock(txLock);
	dataQueue = made;
	dataWrite = wrPtr(rsp.write_pointer);
	dataRead = rsp.write_pointer & (kDataQueueSize - 1);
	anx_tx_meter_init(&txMeter, kDataQueueSize - 1);
	txClosed = false;
	IOSimpleLockUnlock(txLock);
	LOG("data queue %d for station %d (TID %d), flags 0x%x, from %u", dataQueue, kStaId, IWL_MGMT_TID, rsp.flags,
	    rsp.write_pointer);
	return kWiFiOK;
}

/* the same key again would start its packet numbers over (key reinstallation). wpa.c does not ask for it; an external
 * supplicant might */
bool IwlBackend::keyThere(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len) const
{
	auto &in = keyIn[pairwise ? 0 : 1 + (idx & 3)];
	if (!in.valid || len > sizeof in.key || memcmp(in.key, key, len))
		return false;
	LOG("%s key %u is in the firmware already", pairwise ? "pairwise" : "group", idx);
	return true;
}

void IwlBackend::keyTaken(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, bool ok)
{
	auto &in = keyIn[pairwise ? 0 : 1 + (idx & 3)];
	in.valid = ok && len <= sizeof in.key;
	if (in.valid) {
		bzero(in.key, sizeof in.key);
		memcpy(in.key, key, len);
	}
}

int IwlBackend::installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc)
{
	if (keyThere(pairwise, idx, key, len))
		return kWiFiOK;
	iwl_sec_key_cmd k;
	bzero(&k, sizeof k);
	k.action = FW_CTXT_ACTION_ADD;
	k.u.add.sta_mask = 1u << kStaId;
	k.u.add.key_id = idx;
	k.u.add.key_flags = IWL_SEC_KEY_FLAG_CIPHER_CCMP | (!pairwise ? IWL_SEC_KEY_FLAG_MCAST_KEY : pmf.on ? IWL_SEC_KEY_FLAG_MFP : 0);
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
	keyTaken(pairwise, idx, key, len, !r);
	return r;
}

/* the key under which the access point signs group addressed management frames. The check that counts is ours
 * (anx_pmf_rx): what the firmware does with such a frame differs between them */
int IwlBackend::installMgmtKey(uint8_t idx, const uint8_t key[16], const uint8_t ipn[6])
{
	iwl_sec_key_cmd k;
	bzero(&k, sizeof k);
	k.action = FW_CTXT_ACTION_ADD;
	k.u.add.sta_mask = 1u << kStaId;
	k.u.add.key_id = idx;
	k.u.add.key_flags = IWL_SEC_KEY_FLAG_CIPHER_CCMP | IWL_SEC_KEY_FLAG_MCAST_KEY | IWL_SEC_KEY_FLAG_MFP;
	memcpy(k.u.add.key, key, 16);
	memcpy(&k.u.add.rx_seq, ipn, 6);
	int r = sendCmd(WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD), 1, &k, sizeof k);
	anxWipe(&k, sizeof k);
	return r;
}

/* what the access point sent with its group key */
void IwlBackend::installIgtk()
{
	IOLockLock(evLock);
	int n = anx_pmf_set_igtk(&pmf, (unsigned)wpa.igtk_id, wpa.igtk_ipn, wpa.igtk, sizeof wpa.igtk);
	IOLockUnlock(evLock);
	if (n < 0)
		return;
	int r = n ? installMgmtKey((uint8_t)wpa.igtk_id, wpa.igtk, wpa.igtk_ipn) : 0;
	LOG("key %d for the access point's management frames (%s)", wpa.igtk_id, !n ? "in use already" : r ? "checked here only, the firmware refused it" : "installed");
}

/* a new association begins, or the old one is over: nothing of it is left */
void IwlBackend::pmfStart(bool on)
{
	IOLockLock(evLock);
	anx_pmf_start(&pmf, mac, cur.r.bssid, on);
	saReplyDue = saAskDue = false;
	events &= ~(EV_SA_REPLY | EV_SA_ASK);
	IOLockUnlock(evLock);
}

/* a protected action frame to the access point */
int IwlBackend::sendAction(const uint8_t *body, uint32_t len)
{
	uint8_t hdr[24] = { 0xd0, 0x40 };
	memcpy(hdr + 4, cur.r.bssid, 6);
	memcpy(hdr + 10, mac, 6);
	memcpy(hdr + 16, cur.r.bssid, 6);
	return sendFrame(hdr, sizeof hdr, body, len, true, true);
}

/* what the RX path left to say, and the repeats of a question that has no answer yet */
void IwlBackend::pmfWork()
{
	if (!pmfOn())
		return;
	uint8_t reply[4], ask[4];
	IOLockLock(evLock);
	const bool r = saReplyDue, a = saAskDue;
	memcpy(reply, saReply, 4);
	memcpy(ask, saAsk, 4);
	saReplyDue = saAskDue = false;
	const enum anx_pmf_tick t = a ? ANX_PMF_SEND : anx_pmf_poll(&pmf, nowMs(), ask);
	IOLockUnlock(evLock);
	if (r && sendAction(reply, 4) != kWiFiOK)
		LOG("no room to tell the access point that we are here");      /* it asks again */
	if (t == ANX_PMF_SEND && sendAction(ask, 4) != kWiFiOK) {
		IOLockLock(evLock);
		pmf.asked--;                            /* what was never sent has no answer */
		IOLockUnlock(evLock);
	}
	if (t == ANX_PMF_LOST) {
		LOG("the access point does not answer: it has forgotten us");
		doDisconnect(2 /* the authentication is no longer valid */, true);
	}
}

int IwlBackend::sendAuth()
{
	uint8_t hdr[24] = {}, body[6];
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

/* stay on the channel for longer: the time the firmware gave us may be over */
void IwlBackend::protectAgain()
{
	unprotectSession();
	IOLockLock(evLock);
	events &= ~EV_SESSION_START;
	IOLockUnlock(evLock);
	sessionOn = true;
	if (protectSession() || !(waitEvents(EV_SESSION_START, 1000) & EV_SESSION_START))
		LOG("join: no session protection start, going on");
	sessionSince = nowMs();
}

/*
 * WPA3's authentication (802.11 12.4), the password element being ready in sae. Every wait has an end: a commit goes out
 * three times at most (and once more for each token the access point asks back, two at most), a confirm three times, and
 * all of it has five seconds. Frames that make no sense are passed over, not answered: anybody can write one.
 * A refusal that has nothing to do with the password is returned as its 802.11 status (> 0): macOS asks for the password
 * again after kWiFiErrAuth, and the right one would be typed in vain.
 */
int IwlBackend::saeAuth()
{
	uint8_t hdr[24] = {}, body[ANX_SAE_FRAME_MAX], in[ANX_SAE_FRAME_MAX], rnd[64];
	const uint64_t deadline = nowMs() + 5000;
	uint64_t protectedAt = nowMs();
	int commits = 0, confirms = 0, r = -1;
	bool wrong = false;

	for (int i = 0; i < 8 && r; i++) {
		read_random(rnd, sizeof rnd);
		r = anx_sae_commit(&sae, rnd);
	}
	anxWipe(rnd, sizeof rnd);
	if (r)
		return kWiFiErrIO;
	wle16(hdr, 0x00b0);
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);
	memcpy(hdr + 10, mac, 6);
	memcpy(hdr + 16, cur.r.bssid, 6);
	while (nowMs() < deadline && !joinCancelled()) {       /* also when powerOff() waits for us: seen after 0.7 s at most */
		const bool first = sae.state == ANX_SAE_COMMITTED;
		if (first ? commits >= 3 + (int)sae.tokens : confirms >= 3)
			break;
		if (nowMs() - protectedAt > 400) {
			protectAgain();
			protectedAt = nowMs();
		}
		(first ? commits : confirms)++;
		const uint32_t n = (uint32_t)(first ? anx_sae_commit_body(&sae, body) : anx_sae_confirm_body(&sae, body));
		if (!n || sendFrame(hdr, 24, body, n, false, true) != kWiFiOK)
			LOG("no room for an authentication frame");    /* the next round sends it again */
		const uint64_t until = nowMs() + (first ? 700 : 400);
		for (bool send = false; !send && nowMs() < until;) {
			const uint32_t got = waitEvents(EV_AUTH | EV_DEAUTH | EV_QUIT, (uint32_t)(until - nowMs()) + 1);
			if (got & (EV_DEAUTH | EV_QUIT))
				return got & EV_QUIT ? kWiFiErrNotUp : confirms ? kWiFiErrAuth : 16;
			if (!(got & EV_AUTH))
				break;
			for (;;) {
				uint32_t len = 0;
				IOLockLock(evLock);
				if (saeGot && send) {
					events |= EV_AUTH;      /* its confirm came along: ours has to go out first */
				} else if (saeGot) {
					len = saeIn[0].len;
					memcpy(in, saeIn[0].body, len);
					memmove(&saeIn[0], &saeIn[1], --saeGot * sizeof saeIn[0]);
				}
				IOLockUnlock(evLock);
				if (!len)
					break;
				switch (anx_sae_input(&sae, in, len)) {
				case ANX_SAE_DONE:
					memcpy(wpa.pmk, sae.pmk, sizeof wpa.pmk);
					protectAgain();         /* for the association */
					return kWiFiOK;
				case ANX_SAE_REFUSED:
					LOG("authentication refused (SAE, status %u%s)", sae.status, sae.status == 15 ? ": wrong password?" :
					    sae.status == 76 ? ": it asks for a token again and again" :
					    sae.status == 77 ? ": it does not take our group, 19" : "");
					return sae.status == 15 || sae.status == 1 ? (int)kWiFiErrAuth : sae.status;
				case ANX_SAE_SEND_COMMIT:
				case ANX_SAE_SEND_CONFIRM:
					send = true;
					break;
				case ANX_SAE_IGNORED:
					wrong |= sae.state == ANX_SAE_CONFIRMED && len >= 40 && in[2] == 2;
					break;
				}
			}
		}
	}
	if (wrong) {
		LOG("the access point's proof does not fit: wrong password?");
		return kWiFiErrAuth;
	}
	LOG("authentication timed out (SAE, %d commits, %d confirms sent)", commits, confirms);
	/* silence before the password played a part is only silence; after our confirm it may mean that it was wrong */
	return confirms ? kWiFiErrTimeout : 16;
}

int IwlBackend::sendAssoc(const WiFiJoinParams &p)
{
	uint8_t hdr[24] = {}, body[256];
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
	if (p.security != kWiFiSecOpen && !(p.flags & kJoinExternalSupplicant)) {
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
	if (linkState == kLinkUp)
		LOG("so far %llu frames received, %llu not taken: %u sent twice, %u replayed, %u unencrypted, %u in pieces",
		    stats.rxPackets, stats.rxDropped, stats.dropTwice, stats.dropReplayed, stats.dropClear, stats.dropPieces);
	linkState = state;
	if (state == kLinkDown)
		anxWipe(&wpa, sizeof wpa);      /* the network's key is not kept: a join brings its own */
	if (state == kLinkDown)
		anxWipe(&sae, sizeof sae);
	if (state == kLinkUp)
		lastBeaconMs = linkUpMs = nowMs();
	if (state == kLinkKeying)
		keyingSince = nowMs();
	txGateFor(state, openNet, keysSet);
	if (state == kLinkDown && saeHold && saeStep != kSaeNone && !saeTold) { /* doJoin() may try again, and says it if that fails too */
		if (!saeHeld)
			saeReason = reason;
		saeHeld = true;
		return;
	}
	if (state == kLinkKeying || state == kLinkUp) {
		saeTold = true;
		saeHeld = false;
	}
	client->wifiLinkChanged(state, reason);
}

/* before each try: a new stay when the running one ends within it. An answer that comes in between is kept (EV_AUTH, EV_ASSOC) */
void IwlBackend::stayOnChannel()
{
	if (!joinStayShort(nowMs(), sessionSince, kSessionTu * 1024 / 1000))
		return;
	unprotectSession();
	IOLockLock(evLock);
	events &= ~EV_SESSION_START;
	IOLockUnlock(evLock);
	sessionOn = true;
	int r = protectSession();
	if (r || !(waitEvents(EV_SESSION_START, kJoinAnswerMs) & EV_SESSION_START))
		LOG("join: the stay on the channel was not renewed (%d), going on", r);
	sessionSince = nowMs();
}

int IwlBackend::protectSession()
{
	iwl_mvm_session_prot_cmd sp;
	bzero(&sp, sizeof sp);
	sp.id_and_color = kMacId;
	sp.action = FW_CTXT_ACTION_ADD;
	sp.conf_id = SESSION_PROTECT_CONF_ASSOC;
	sp.duration_tu = kSessionTu;
	return sendCmd(WIDE_ID(MAC_CONF_GROUP, SESSION_PROTECTION_CMD), 1, &sp, sizeof sp);
}

/* a leave, another join or the end of the driver came while we ask */
bool IwlBackend::joinCancelled()
{
	IOLockLock(evLock);
	bool r = req == REQ_JOIN || req == REQ_DISCONNECT;
	IOLockUnlock(evLock);
	return r || !up;
}

/*
 * A join. On a network that offers WPA2 beside WPA3 (same password) WPA3 is tried first, twice; when it fails for another
 * reason than the password, or has done so lately (sae_fails.h), the join goes on with WPA2: a router whose WPA3 does not work
 * with us must not cost the network. That is no less than such a network gave before we could do WPA3, but somebody who
 * disturbs the exchange can bring it about. A network with WPA3 alone is never joined in another way.
 */
int IwlBackend::doJoin(const WiFiJoinParams &p)
{
	if (p.security != kWiFiSecWPA3SAE)
		return joinOnce(p, false);
	const uint64_t t0 = nowMs();
	int r = 0, first = 0;
	const SaeFails before = saeFails;
	bool psk = saeFails.tired(p.ssid, p.ssidLen, t0);
	saeHeld = saeTold = false;
	for (int attempt = 0;; attempt++) {
		saeHold = true;
		if (!psk)
			saeStep = kSaeNone;
		pskToo = false;
		r = joinOnce(p, psk);
		saeHold = false;
		if (!r) {
			if (!psk && saeStep == kSaeDone)
				saeFails.good();
			return r;
		}
		if (!first || saeTold)
			first = r;
		if (psk && attempt && !authAnswered)
			saeFails = before;              /* silent to WPA2 as well: it is gone or starting anew, not bad at WPA3 */
		if (psk || saeStep == kSaeNone || r == kWiFiErrNotUp || joinCancelled() || fwDead)
			break;                          /* WPA3 had no part in it */
		const bool password = saeStep == kSaeTried && r == kWiFiErrAuth;
		saeFails.failed(p.ssid, p.ssidLen, nowMs(), password ? 2 : saeStep == kSaeDone ? SaeFails::kEnough : 3);
		const bool tired = saeFails.tired(p.ssid, p.ssidLen, nowMs());
		/* macOS allows a join 15 s; what comes too late here is made good by the next request */
		if ((password && !tired) || !pskToo || saeTold || nowMs() - t0 > kSaeLastMs)
			break;
		psk = tired || attempt || nowMs() - t0 > kSaeTwiceMs;
		for (auto &s : bss)                     /* silence made it forgotten; its beacon was heard a moment ago: no new search */
			if (s.r.ssidLen == p.ssidLen && !memcmp(s.r.bssid, cur.r.bssid, 6)) {
				s.valid = true;
				s.seenAt = nowMs();
			}
		LOG("WPA3 failed (%d) on a network that offers WPA2 as well: again with %s", r, psk ? "WPA2" : "WPA3");
	}
	if (saeHeld) {
		saeHeld = false;
		client->wifiLinkChanged(kLinkDown, saeReason);
	}
	return first;
}

int IwlBackend::joinOnce(const WiFiJoinParams &p, bool psk)
{
	authAnswered = false;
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
		LOG("join: the network (a name of %u bytes) was not found", p.ssidLen);
		return kWiFiErrNotFound;
	}
	bool wpa3 = p.security == kWiFiSecWPA3SAE;
	if (p.security != kWiFiSecOpen && p.security != kWiFiSecWPA2PSK && !(wpa3 && saeCan && !p.hasPMK && !(p.flags & kJoinExternalSupplicant)))
		return kWiFiErrUnsupported;
	int protect = 0, h2e = 0, must = 0;
	if (p.security != kWiFiSecOpen) {
		const uint8_t *rsn = nullptr;
		uint32_t n = b->r.iesLen;
		for (uint32_t i = 0; !rsn && i + 2 <= n && i + 2 + b->ies[i + 1] <= n; i += 2 + b->ies[i + 1])
			if (b->ies[i] == 48)
				rsn = b->ies + i;
		const size_t rsnLen = rsn ? 2u + rsn[1] : 0;
		if (wpa3) {
			const size_t pw = strnlen(p.passphrase, sizeof p.passphrase);
			pskToo = anx_sae_offered(rsn, rsnLen, &must) && anx_rsn_offers_psk(rsn, rsnLen) && pw >= 8 && pw <= 63;
			/* WPA3 without protected management frames is none: such a router can only be joined with WPA2 */
			if (pskToo && (psk || anx_pmf_negotiate(rsn, rsnLen, pmfCan, 1) < 0)) {
				LOG("join: this network's WPA2 is taken, not its WPA3 (%s)", psk ? "that failed before" : "without protected management frames");
				wpa3 = false;
			}
		}
		/* the front end's own supplicant would have to know the management key */
		protect = anx_pmf_negotiate(rsn, rsnLen, pmfCan && !(p.flags & kJoinExternalSupplicant), wpa3);
		if (protect > 0 && !wpa3 && !pmfWide && !anx_pmf_required(rsn, rsnLen))
			protect = 0;
		if (protect < 0) {
			LOG("join: the network requires protected management frames, which %s: refused", pmfCan ? "we cannot agree on" : "are switched off here");
			return kWiFiErrUnsupported;
		}
		if (wpa3) {
			if (!anx_sae_offered(rsn, rsnLen, &must)) {
				LOG("join: the access point does not offer WPA3: refused");
				return kWiFiErrUnsupported;
			}
			int only;
			h2e = anx_sae_offers_h2e(b->ies, n, &only) || only;
		}
	}
	cur = *b;
	cur.r.ies = nullptr;
	externalSupplicant = (p.flags & kJoinExternalSupplicant) != 0;
	openNet = p.security == kWiFiSecOpen;
	saeLink = wpa3;
	keysSet = false;
	bzero(keyIn, sizeof keyIn);
	eapolProtected = false;
	for (auto &q : lastSeq)
		q = 0xffff;
	pmfStart(protect > 0);
	anx_bss_params_parse(&bssTold, cur.ies, cur.r.iesLen, cur.r.capability, cur.r.channel);
	IOLockLock(evLock);
	bssNow = bssTold;
	bcnSeen = timingTold = false;
	csaAt = 0;
	txQuiet = false;
	IOLockUnlock(evLock);
	IOSimpleLockLock(pnLock);
	anx_ccmp_replay_reset(&rxPtk, 0);
	for (auto &g : rxGtk)
		anx_ccmp_replay_reset(&g, 0);
	anx_replay_row_anew(&row);
	bzero(softGtk, sizeof softGtk);
	IOSimpleLockUnlock(pnLock);
	bzero(&groupRx, sizeof groupRx);
	groupToldAt = 0;
	if (p.security != kWiFiSecOpen && !externalSupplicant) {
		memcpy(wpa.spa, mac, 6);
		if (wpa3) {
			/* now, not when the access point waits: it takes a few milliseconds */
			if (anx_sae_start(&sae, h2e, mac, cur.r.bssid, cur.r.ssid, cur.r.ssidLen, p.passphrase, strnlen(p.passphrase, sizeof p.passphrase))) {
				LOG("join: no usable password");
				return kWiFiErrInval;
			}
		} else if (p.hasPMK) {
			memcpy(wpa.pmk, p.pmk, 32);
		} else if (anx_wpa_pmk_from_passphrase(wpa.pmk, p.passphrase, p.ssid, p.ssidLen)) {
			LOG("join: the passphrase must be 8 to 63 characters");
			return kWiFiErrInval;
		}
		read_random(wpa.snonce, sizeof wpa.snonce);
		if (wpa3)
			anx_wpa_sae_ie(&wpa, must, h2e);
		else if (protect > 0)
			anx_wpa_pmf_ie(&wpa);
		else
			anx_wpa_default_ie(&wpa);
		anx_wpa_reset(&wpa, cur.r.bssid, cur.ies, cur.r.iesLen);
	}
	LOG("joining a network (a name of %u bytes) on channel %u, %d dBm (%s)", cur.r.ssidLen, cur.r.channel, cur.r.rssi,
	    p.security == kWiFiSecOpen ? "open" : wpa3 ? (h2e ? "WPA3, hash-to-element" : "WPA3, hunting and pecking") : protect > 0 ? "WPA2-PSK, protected management frames" : "WPA2-PSK");
	setLink(kLinkAssociating, 0);

	int r;
	if ((r = addContexts(cur)) || (r = addStation(false)) || (r = addDataQueue())) {
		LOG("join: firmware setup failed (%d)", r);
		doDisconnect(1, false);
		return r;
	}
	/* stay on the channel for the exchange (iwl_mvm_protect_assoc / session protection) */
	IOLockLock(evLock);
	events &= ~(EV_SESSION_START | EV_AUTH | EV_ASSOC | EV_EAPOL | EV_DEAUTH | EV_NUMBERS);
	assocDone = false;
	answerWanted = wpa3 ? 0 : 0xb0;
	saeWanted = wpa3;
	saeGot = 0;
	earlyEapolLen = 0;
	IOLockUnlock(evLock);
	sessionOn = true;
	if ((r = protectSession()) ||
	    !(waitEvents(EV_SESSION_START, 1000) & EV_SESSION_START))
		LOG("join: no session protection start (%d), going on", r);
	sessionSince = nowMs();

	bool ok = false;
	if (wpa3) {
		saeStep = kSaeTried;
		r = saeAuth();
		if (!r)
			saeStep = kSaeDone;
		IOLockLock(evLock);
		saeWanted = false;
		IOLockUnlock(evLock);
		anxWipe(&sae, sizeof sae);
		if (r && joinCancelled()) {
			LOG("join: called off");
			doDisconnect(1, false);
			return up ? kWiFiErrTimeout : kWiFiErrNotUp;
		}
		if (r) {
			if (r == kWiFiErrTimeout || r == 16)
				forgetBss(cur.r.bssid);
			doDisconnect(r > 0 ? (uint16_t)r : 1, false);   /* this one the front end hears, not what we return */
			return r;
		}
		ok = true;
	}
	/* authentication: open system */
	for (int attempt = 0; attempt < kJoinTries && !ok && !joinCancelled(); attempt++) {
		stayOnChannel();
		sendAuth();
		if (waitEvents(EV_AUTH, kJoinAnswerMs) & EV_AUTH) {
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
	if (!ok && joinCancelled()) {
		LOG("join: called off");
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	if (!ok) {
		LOG("authentication timed out");
		forgetBss(cur.r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	LOG("authenticated");
	authAnswered = true;
	ok = false;
	IOLockLock(evLock);
	answerWanted = 0x10;
	IOLockUnlock(evLock);
	int comebacks = 0;
	for (int attempt = 0; attempt < kJoinTries && !ok && !joinCancelled(); attempt++) {
		stayOnChannel();
		sendAssoc(p);
		if (waitEvents(EV_ASSOC, kJoinAnswerMs) & EV_ASSOC) {
			IOLockLock(evLock);
			uint16_t st = mgmtLen >= 30 ? le16(mgmtFrame + 26) : 0xffff;
			aid = mgmtLen >= 30 ? (le16(mgmtFrame + 28) & 0x3fff) : 0;
			uint32_t later = st == 30 && mgmtLen > 30 ? anx_pmf_comeback_ms(mgmtFrame + 30, mgmtLen - 30) : 0;
			IOLockUnlock(evLock);
			if (later && protect > 0 && comebacks < 2) {
				/* it still has us from before (we slept, or went without a word) and asks that station first
				 * whether it lives; when no answer comes it takes us */
				if (later > 2000)
					later = 2000;
				LOG("the access point still holds our last association: again in %u ms", later);
				comebacks++;
				attempt = -1;
				if ((waitEvents(EV_QUIT, later) & EV_QUIT) || !up) {
					doDisconnect(3, false);
					return kWiFiErrNotUp;
				}
				IOLockLock(evLock);
				events &= ~EV_ASSOC;
				answerWanted = 0x10;
				IOLockUnlock(evLock);
				protectAgain();
				continue;
			}
			if (st != 0) {
				LOG("association refused (status %u)", st);
				doDisconnect(1, false);
				return kWiFiErrAuth;
			}
			ok = true;
		}
	}
	if (!ok && joinCancelled()) {
		LOG("join: called off");
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	if (!ok) {
		LOG("association timed out");
		forgetBss(cur.r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	LOG("associated, AID %u", aid);
	IOLockLock(evLock);
	answerWanted = 0;
	IOLockUnlock(evLock);
	assocDone = true;
	setAssociated();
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
		if (!up) {                              /* powerOff() waits, and not for ever */
			doDisconnect(3 /* leaving */, true);
			return kWiFiErrNotUp;
		}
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
		if (ev & ANX_WPA_EV_BAD_IE) {
			LOG("4-way handshake: message 3 does not repeat the RSN element of the AP's beacon: refused");
			doDisconnect(ANX_WPA_REASON_IE_DIFFERS, true);
			return kWiFiErrAuth;
		}
		if (ev & ANX_WPA_EV_SEND)
			sendEapol(out, outLen, false);
		if (ev & ANX_WPA_EV_INSTALL_PTK) {
			IOSleep(5);   /* let message 4 leave unencrypted before the key is in place */
			int k = installKey(true, 0, anx_wpa_tk(&wpa), 16, nullptr);
			if (k) {                /* nothing the access point sends could be read: that is no link */
				LOG("the card refused the pairwise key: leaving");
				doDisconnect(1, true);
				return k;
			}
			IOLockLock(evLock);
			anx_pmf_keyed(&pmf);
			IOLockUnlock(evLock);
		}
		if (ev & ANX_WPA_EV_INSTALL_IGTK)
			installIgtk();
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
	LOG("link up (%s, CCMP keys in the firmware%s)", wpa3 ? "WPA3" : "WPA2-PSK", pmfOn() ? ", protected management frames" : "");
	return kWiFiOK;
}

int IwlBackend::setKey(const WiFiKey &k)
{
	if (!up || linkState < kLinkKeying)
		return kWiFiErrNotUp;
	if (k.pairwise && linkState == kLinkUp) {
		if (keyThere(true, k.index, k.key, k.keyLen))
			return kWiFiOK;
		int c = changePairwise(k.key, k.keyLen);
		if (c) {
			deauthReason = 1;
			post(EV_DEAUTH);
		}
		return c;
	}
	int r = installKey(k.pairwise, k.index, k.key, k.keyLen, k.pairwise ? nullptr : k.rsc);
	if (!r && k.pairwise) {
		keysSet = true;
		setLink(kLinkUp, 0);
	}
	return r;
}

void IwlBackend::doDisconnect(uint16_t reason, bool sendDeauth)
{
	IOLockLock(evLock);
	assocDone = false;
	answerWanted = 0;
	IOLockUnlock(evLock);
	if (sendDeauth && dataQueue >= 0 && linkState != kLinkDown) {
		const bool sealed = pmfOn();            /* in clear the access point would not believe it either */
		uint8_t hdr[24] = {}, body[2];
		wle16(hdr, sealed ? 0x40c0 : 0x00c0);
		wle16(hdr + 2, 0);
		memcpy(hdr + 4, cur.r.bssid, 6);
		memcpy(hdr + 10, mac, 6);
		memcpy(hdr + 16, cur.r.bssid, 6);
		wle16(body, reason);
		if (sealed)
			closeTx(true);                  /* it goes behind what waits, and it needs the key that goes next */
		sendFrame(hdr, 24, body, 2, sealed, true);
		if (sealed)
			txDrained(200);
		else
			IOSleep(10);
	}
	LOG("leaving: %u interrupts so far (%u receive passes only the poll found)", irqCount, pollFound);
	IOLockLock(evLock);
	csaAt = 0;
	txQuiet = false;
	IOLockUnlock(evLock);
	closeTx(true);
	txStop(kGateShut, [] { IOSleep(1); });
	if (staAdded && dataQueue >= 0) {
		/* no frame may outlive the key it is to be sent under: with a dead firmware nothing below reaches the card, and
		 * the reset that follows empties the queue */
		if (!txEmpty() && !fwDead)
			fwFailed("frames left in the queue on leaving");
	}
	if (macAdded && macAssoc)
		macContext(FW_CTXT_ACTION_MODIFY, false);       /* iwx_run_stop: the firmware stops following the AP */
	unprotectSession();
	removeContexts();
	pmfStart(false);
	keysSet = false;
	tlcSet = false;
	setLink(kLinkDown, reason);
}

/* before a station or its queue goes: nothing more goes out for it, and what waits is thrown away (iwx_flush_sta);
 * the firmware asserts over a queue removed with frames in it */
void IwlBackend::flushStation()
{
	auto drain = [this](bool on) -> int {
		if (mld)
			return kWiFiOK;                 /* not needed, and no command for it (iwx_drain_sta, iwl_mvm_mld_rm_sta) */
		iwl_mvm_add_sta_cmd a;
		bzero(&a, sizeof a);
		a.add_modify = STA_MODE_MODIFY;
		a.mac_id_n_color = kMacId;
		a.sta_id = kStaId;
		a.station_flags = on ? STA_FLG_DRAIN_FLOW : 0;
		a.station_flags_msk = STA_FLG_DRAIN_FLOW;
		return sendCmd(ADD_STA, 12, &a, sizeof a);
	};
	if (drain(true))
		return;
	iwl_tx_path_flush_cmd fl;
	bzero(&fl, sizeof fl);
	fl.sta_id = kStaId;
	fl.tid_mask = 0xffff;
	struct { uint16_t sta_id, n; struct { uint16_t tid, queue, before, after; } q[16]; } rsp;
	uint32_t n = sizeof rsp;
	bzero(&rsp, sizeof rsp);
	if (!sendCmd(TXPATH_FLUSH, 2, &fl, sizeof fl, &rsp, &n)) {
		for (uint32_t i = 0; i < rsp.n && i < 16; i++) {
			if (rsp.q[i].queue != dataQueue)
				continue;
			IOSimpleLockLock(txLock);
			uint32_t left = (dataWrite - rsp.q[i].after) & (kDataQueueSize - 1);
			uint32_t gone = (rsp.q[i].after - dataRead) & (kDataQueueSize - 1);
			dataRead = rsp.q[i].after & (kDataQueueSize - 1);
			IOSimpleLockUnlock(txLock);
			if (gone || left)
				LOG("%u frames thrown away or never reported, %u left", gone, left);
		}
	}
	drain(false);
}

/* iwx_unprotect_session: the time on the AP's channel asked for in doJoin(), if it is still running */
void IwlBackend::unprotectSession()
{
	if (!sessionOn)
		return;
	iwl_mvm_session_prot_cmd sp;
	bzero(&sp, sizeof sp);
	sp.id_and_color = kMacId;
	sp.action = FW_CTXT_ACTION_REMOVE;
	sp.conf_id = SESSION_PROTECT_CONF_ASSOC;
	sendCmd(WIDE_ID(MAC_CONF_GROUP, SESSION_PROTECTION_CMD), 1, &sp, sizeof sp);
	sessionOn = false;
}

/* the firmware keeps the queue by station and TID, its number is not in the command */
void IwlBackend::removeDataQueue()
{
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

void IwlBackend::removeContexts()
{
	if (dataQueue >= 0)
		removeDataQueue();
	if (mld)
		mldRemoveContexts();            /* leaves nothing of the MAC, link and station for the rest */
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
		macContext(FW_CTXT_ACTION_REMOVE, false);
		macAdded = false;
	}
	removePhyContext();
}

/* ---- the control thread: runs scans and joins so the front end never waits on the firmware ---------------- */

void IwlBackend::removePairwiseKey()
{
	iwl_sec_key_cmd k;
	bzero(&k, sizeof k);
	k.action = FW_CTXT_ACTION_REMOVE;
	k.u.remove.sta_mask = 1u << kStaId;
	k.u.remove.key_id = 0;
	k.u.remove.key_flags = IWL_SEC_KEY_FLAG_CIPHER_CCMP | (pmf.on ? IWL_SEC_KEY_FLAG_MFP : 0);
	sendCmd(WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD), 1, &k, sizeof k);
}

/* a data frame without data, to the access point (never encrypted), behind the others in the queue; marked as management,
 * for on leaving the queue takes nothing else any more */
int IwlBackend::sendNull()
{
	uint8_t h[24] = { 0x48, 0x01 };                 /* null, to the distribution system */
	memcpy(h + 4, cur.r.bssid, 6);
	memcpy(h + 10, mac, 6);
	memcpy(h + 16, cur.r.bssid, 6);
	return sendFrame(h, sizeof h, h, 0, false, true);
}

/* The card has sent, or given up on, every frame it was given. A second without a report is the end of the wait, MS in all.
 * A report names the place that the card has reached in the queue, so it speaks for every frame before it as well: when
 * the last one was lost, that of a frame without data behind it does */
bool IwlBackend::txDrained(uint32_t ms)
{
	uint64_t start = nowMs(), nullAt = 0;
	unsigned nulls = 0;
	while (txPending() && !fwDead) {
		IOSimpleLockLock(txLock);
		uint64_t now = nowMs(), still = now - (txProgressMs > start ? txProgressMs : start);
		IOSimpleLockUnlock(txLock);
		if (still >= 1000 || now - start >= ms)
			break;
		if (still >= kTxQuietMs && now - nullAt >= kTxQuietMs && nulls < 5 && staAdded &&
		    sendNull() == kWiFiOK) {
			nulls++;
			nullAt = now;
		}
		IOSleep(2);
	}
	return !txPending();
}

/* the card is told to throw away what it still has. The newer firmware's answer names the place in the queue, the older
 * one reports each frame; the wait is for those reports, and for that of a frame behind them if the last one is lost */
bool IwlBackend::txEmpty()
{
	if (txPending() && !fwDead)
		flushStation();
	return txDrained(300);
}

/* a new pairwise key while the link is up. Both keys have id 0, so the old one goes first, and in between
 * the card has none: no frame is sent while a key is changed. On an error the gate stays shut and the caller leaves */
int IwlBackend::changePairwise(const uint8_t *key, uint32_t len)
{
	int r = kWiFiErrTimeout;
	if (holdTx()) {
		removePairwiseKey();
		keyIn[0].valid = false;
		r = installKey(true, 0, key, len, nullptr);
	}
	LOG("pairwise rekey: new pairwise key (%s)", r ? "not installed, leaving" : "installed");
	txOpen(r ? kGateShut : kGateKeyed);
	client->wifiTxSpace();
	return r;
}

/* EAPOL while the link is up: the AP's group key handshake (a GTK rekey); message 2 goes back under the PTK */
void IwlBackend::groupRekey()
{
	uint8_t in[512], out[256];
	size_t inLen, outLen = 0;
	IOLockLock(evLock);
	inLen = eapolLen;
	memcpy(in, eapolFrame, inLen);
	IOLockUnlock(evLock);
	/* message 1 of a new 4-way handshake, a pairwise rekey, needs a fresh SNonce (IEEE 802.11 12.7.6.2) */
	if (anx_wpa_wants_snonce(&wpa, in, inLen)) {
		read_random(wpa.snonce, sizeof wpa.snonce);
		LOG("pairwise rekey: message 1 from the AP");
	}
	int ev = anx_wpa_input(&wpa, in, inLen, out, &outLen);
	LOG("EAPOL-Key from the AP while up (%zu bytes): events 0x%x", inLen, ev);
	if (ev & ANX_WPA_EV_BAD_IE) {
		LOG("message 3 does not repeat the RSN element of the AP's beacon: leaving");
		doDisconnect(ANX_WPA_REASON_IE_DIFFERS, true);
		return;
	}
	if ((ev & ANX_WPA_EV_DONE) && !(ev & ANX_WPA_EV_INSTALL_PTK))
		LOG("message 3 again: answered, the pairwise key stays as it is");
	/* message 4 goes out under the old key, behind the frames already queued; held first, so that it finds room */
	if ((ev & ANX_WPA_EV_INSTALL_PTK) && !holdTx()) {
		LOG("pairwise rekey: the card does not let go of its frames, leaving");
		doDisconnect(1, true);
		return;
	}
	if (ev & ANX_WPA_EV_SEND)
		sendEapol(out, outLen, eapolProtected);
	if (ev & ANX_WPA_EV_INSTALL_PTK) {
		if (changePairwise(anx_wpa_tk(&wpa), 16)) {
			doDisconnect(1, true);
			return;
		}
	}
	if (ev & ANX_WPA_EV_INSTALL_GTK) {
		int r = installKey(false, (uint8_t)wpa.gtk_idx, wpa.gtk, (uint32_t)wpa.gtk_len, wpa.gtk_rsc);
		LOG("group key %d from the AP (%s)", wpa.gtk_idx, r ? "not installed" : "installed");
	}
	if (ev & ANX_WPA_EV_INSTALL_IGTK)
		installIgtk();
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
	anaThreadOver(&((IwlBackend *)arg)->ctlRunning);
}

/* the TX watchdog (iwx_watchdog): frames wait and the firmware answers none */
void IwlBackend::periodic()
{
	/* silence is an answer too: a card that drops them says nothing at all */
	if (pre9000() && linkState == kLinkUp && keysSet && !groupToldAt && nowMs() - linkUpMs >= 30000) {
		groupToldAt = nowMs();
		LOG("broadcasts under WPA2 in the first 30 s: %u decrypted by the card, %u left encrypted, %u decrypted by the "
		    "driver, %u unreadable", groupRx.card, groupRx.left, groupRx.soft, groupRx.unread);
	}
	if (dataQueue < 0 || !txPending() || txQuiet || nowMs() - txProgressMs <= kTxStuckMs)
		return;
	/* one lost report on a quiet link looks the same: a card that is well reports the next frame */
	if (txDrained(300))
		LOG("sent frames were never reported done, the card goes on");
	else
		fwFailed("no TX response for 10 s");
}

void IwlBackend::ctlLoop()
{
	uint64_t heard = 0, still = 0;  /* the last beacon seen here, and how long the machine has stood still since */
	while (!quitting) {
		uint32_t wait = tickMs;
		uint64_t sw = csaAt, now = nowMs();
		if (sw)
			wait = sw <= now ? 1 : sw - now < wait ? (uint32_t)(sw - now) : wait;
		if (pmf.query && wait > 50)
			wait = 50;
		uint32_t got = waitEvents(EV_REQUEST | EV_DEAUTH | EV_NUMBERS | EV_FW_ERROR | EV_QUIT | EV_EAPOL | EV_BSS_CHANGED | EV_RF_KILL |
		    EV_CT_KILL | EV_COUNTRY | EV_WOKE | EV_SA_REPLY | EV_SA_ASK, wait);
		const uint64_t took = nowMs() - now;
		if (quitting || (got & EV_QUIT))
			break;
		if (got & EV_WOKE) {
			if (!up && !blocked) {
				LOG("the machine is awake again: the card starts anew");
				client->wifiFatalError(kWiFiErrSlept);
			}
			continue;
		}
		if (got & EV_FW_ERROR) {
			if (up) {
				/* the firmware is gone: no deauthentication or context removal (nothing would answer), just
				 * stop; the front end decides whether to powerOn() again */
				LOG("firmware error: the device is stopped");
				dumpFwError();
				dropDevice(kWiFiErrIO);
				irqSwitch(false);
				client->wifiFatalError(kWiFiErrIO);
			}
			continue;
		}
		if ((got & EV_CT_KILL) && up) {
			LOG("the card is too hot: off for %u s", kCoolDownMs / 1000);
			blockRadio(kRadioTooHot);
			coolAt = nowMs() + kCoolDownMs;
			continue;
		}
		if (got & EV_RF_KILL) {
			radioSwitch();
			if (!up)
				continue;
		}
		/* "off" may have been one wrong read, or the switch moved while the card could not say so: no interrupt comes then,
		 * and the radio stayed off until the user switched Wi-Fi off and on */
		if (blocked == kRadioSwitchedOff && !up && !asleep && nowMs() >= switchAt) {
			switchAt = nowMs() + kSwitchLookMs;
			if (!radioOff())
				radioSwitch();
			continue;
		}
		if (blocked == kRadioTooHot && nowMs() >= coolAt) {
			blocked = 0;
			LOG("cooled down: the radio may be used again");
			client->wifiRadioBlocked(0);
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
		if ((got & EV_NUMBERS) && linkState == kLinkUp) {
			LOG("every frame from the access point counts as sent before: the link is made anew");
			doDisconnect(1 /* unspecified */, true);
		}
		if ((got & EV_EAPOL) && linkState == kLinkUp && keysSet && !externalSupplicant)
			groupRekey();
		pmfWork();
		if (got & EV_BSS_CHANGED)
			followBeacon();
		if (csaAt && nowMs() >= csaAt)
			channelSwitch();
		if (got & EV_COUNTRY) {
			IOLockLock(evLock);
			uint16_t mcc = mccFound;
			uint8_t src = mccSource;
			mccFound = 0;
			IOLockUnlock(evLock);
			/* what beacons say is not taken while we are in a network (iwl_mvm_rx_chub_update_mcc) */
			if (mcc && lar && !(src == MCC_SOURCE_WIFI && linkState != kLinkDown))
				updateCountry(mcc, src);
		}
		periodic();
		/* an external supplicant that never installs the pairwise key (wrong passphrase, gone): give up, as the
		 * internal one does after its 5 s */
		if (linkState == kLinkKeying && externalSupplicant && nowMs() - keyingSince > kExtKeyingMs) {
			LOG("external supplicant: no pairwise key after %u ms", (unsigned)kExtKeyingMs);
			doDisconnect(15 /* 4-way handshake timeout */, true);
			client->wifiLinkChanged(kLinkDown, kWiFiErrTimeout);
		}
		/* no beacon from our AP for a while (the AP is gone or out of range): drop the link so the front end
		 * rejoins (or the IO80211 side roams) instead of sending into the void */
		if (heard != lastBeaconMs) {
			heard = lastBeaconMs;
			still = 0;
		}
		/* a wait that took much longer than asked for: the whole machine stood still (a paused VM, a firmware that kept the
		 * processors). Beacons of that time may still lie in the ring, so it is not the access point's silence */
		if (took > wait + 500)
			still += took - wait;
		const uint64_t silent = nowMs() - heard;        /* (read after heard: a beacon may come at any time) */
		if (linkState == kLinkUp && heard && silent > kBeaconLossMs + still) {
			LOG("no beacon from the access point for %llu ms: link lost", silent);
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
		dropSecret();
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
			if (e)
				anxWipe(&wpa, sizeof wpa);
			break;
		}
		case REQ_DISCONNECT:
			doDisconnect(reason, true);
			break;
		default:
			break;
		}
		anxWipe(&jp, sizeof jp);
		ctlBusy = false;
	}
}

/* the link and everything the firmware knew are gone; the device is reset */
void IwlBackend::dropDevice(int reason)
{
	txStop(kGateShut, [] { IOSleep(1); });
	LOG("%u interrupts in this run (%u receive passes only the poll found)", irqCount, pollFound);
	up = false;
	if (linkState != kLinkDown)
		setLink(kLinkDown, reason);
	transStop();
	pmfStart(false);
	staAdded = macAdded = phyAdded = bound = keysSet = macAssoc = sessionOn = false;
	tlcSet = false;
	scanning = false;
	IOLockLock(evLock);
	req = REQ_NONE;                         /* a request nobody took would keep the next ones out (Busy) */
	dropSecret();
	IOLockUnlock(evLock);
}

/* the radio may not be used, by no wish of ours: stop, say so, and listen for the switch (wifi_backend.h 1.6) */
void IwlBackend::blockRadio(int why)
{
	dropDevice(kWiFiErrRadioOff);
	blocked = why;
	/* the reset cleared the interrupt set-up; a stopped card still reports its switch */
	apmInit();
	if (wakeMac())
		listenRfKill();
	client->wifiRadioBlocked(why);
}

/* the machine's radio switch (iwx_check_rfkill), at its interrupt and after a start it stopped */
void IwlBackend::radioSwitch()
{
	bool off = radioOff();
	if (off && up) {
		LOG("the radio was switched off");
		blockRadio(kRadioSwitchedOff);
	} else if (blocked == kRadioSwitchedOff && !off) {
		LOG("the radio was switched on");
		blocked = 0;
		client->wifiRadioBlocked(0);
	} else if (blocked == kRadioSwitchedOff && !up) {
		apmInit();
		if (wakeMac())
			listenRfKill();
		else
			LOG("the card does not wake: the switch is noticed at the next start only");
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
	return sendScanAbort(false);
}

/* last: nobody waits for the scan's end any more */
int IwlBackend::sendScanAbort(bool)
{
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
	i->security = openNet ? kWiFiSecOpen : saeLink ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK;
	i->txRateKbps = i->rxRateKbps = cur.r.channel <= 14 ? 1000 : 6000;
}

void IwlBackend::getStats(WiFiStats *s) const
{
	*s = stats;
}

#include "gen1/IwlGen1.inc"
#include "gen1/IwlGen8000.inc"
#include "gen1/IwlGen7000.inc"

} /* namespace */

anxwifi::WiFiBackend *anxwifi_intel_create(IOService *owner, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x8086)
		return nullptr;
	uint16_t id = pci->configRead16(kIOPCIConfigDeviceID);
	const iwl_pci_dev *d = iwl_pci_lookup(id);
	if (!d) {
		IOLog("AnathemaWiFi: 8086:%04x is not supported by the Intel backend\n", id);
		return nullptr;
	}
	if (d->gen != IWL_GEN1 && d->gen != IWL_GEN2 && d->gen != IWL_GEN3) {
		/* other transport generations have their own backends; none is wired here */
		IOLog("AnathemaWiFi: 8086:%04x needs the gen%u transport, not in this backend\n", id, d->gen);
		return nullptr;
	}
	if (d->flags & IWL_DEV_BZ) {
		/* host tests only so far: without the argument the card is left alone, not even its registers are read */
		uint32_t on = 0;
		if (!PE_parse_boot_argn("anxwifi7", &on, sizeof on) || !on) {
			IOLog("AnathemaWiFi: 8086:%04x is a Wi-Fi 7 card, untested so far: boot with anxwifi7=1 to try it\n", id);
			return nullptr;
		}
	}
	IwlBackend *b = d->gen == IWL_GEN1 ? new IwlGen1Backend(owner, pci, client, d) :
	    new IwlBackend(owner, pci, client, d);
	if (!b)
		return nullptr;
	if (!b->attach()) {
		delete b;
		return nullptr;
	}
	return b;
}
