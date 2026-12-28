/*
 * The Qualcomm backend of the Anathema Wi-Fi driver: WCN6855 (17cb:1103, "QCNFA765") and QCA6390 (17cb:1101), behind
 * the narrow interface in include/wifi_backend.h.
 *
 *  - The chip code (MHI and the firmware download, QMI, the copy engines, WMI, HTT and the data rings) is OpenBSD's
 *    qwx(4) in qwx.c and if_qwx_pci.c, C, kept close to OpenBSD's text through qwx_compat.h. qwx_xnu.c drives it.
 *  - This file is the rest: the IOKit side (BAR, interrupt, DMA memory, threads) and a small station MLME
 *    (open-system authentication, association, 802.11 <-> Ethernet II), with the WPA2 supplicant in src/wpa. The MLME
 *    follows our own one for the Intel chips (src/iwl/IwlBackend.cpp).
 *
 * Locks: cardLock is the driver's "splnet" (qwx_compat.h): held around every call into the chip code, given up by its
 * tsleep. Callbacks to the front end are never made with it held: what the interrupt path receives is queued and
 * handed on after the lock is dropped (service()). evLock covers the events and requests of the control thread.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
/* RootDomain.h uses these three, and 27's public headers define them nowhere */
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
typedef uint64_t IOPMDriverAssertionID;
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/random.h>
#include <sys/errno.h>
#include <libkern/OSAtomic.h>
#include <string.h>

#include "../../include/wifi_backend.h"
#include "qwx_glue.h"
#include "../../../shared/fw_file.h"
#include "../../../shared/irq_storm_wifi.h"
#include "../../../shared/pci_quiet.h"
#include "../../../shared/thread_end.h"
#include "qwx_fw.h"
#include "../wpa/wpa.h"
#include "../wpa/ccmp_replay.h"
#include "../wpa/replay_row.h"
#include "../iwl/bss_params.h"
#include "../mlme/card_back.h"
#include "../mlme/join_tries.h"
#include "../mlme/start_gate.h"

extern "C" void qwx_os_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(fmt, ...) qwx_os_printf("AnathemaWiFi: " fmt "\n", ##__VA_ARGS__)

using namespace anxwifi;

namespace {

enum {
	kMaxScan = 128,           /* scan results kept */
	kMaxIes = 2048,           /* elements kept of each: a whole frame's */
	kBssMaxAgeMs = 6000,      /* scan results older than this are not joined without a fresh scan */
	kKeyingMs = 10000,        /* time for the 4-way handshake */
	kExtKeyingMs = 10000,     /* external supplicant: time from association to setKey(pairwise) */
	kScanMs = 21000,          /* a scan takes a few seconds; the firmware gives up by itself after 20, and says so */
	kRxiHwDecrypted = 1,      /* IEEE80211_RXI_HWDEC */
};

struct Bss {
	bool valid;
	WiFiScanResult r;
	uint8_t ies[kMaxIes];
	uint64_t seenAt;
};

enum : uint32_t {
	EV_SCAN_DONE = 1u << 3,
	EV_AUTH = 1u << 5,
	EV_ASSOC = 1u << 6,
	EV_EAPOL = 1u << 7,
	EV_DEAUTH = 1u << 8,
	EV_REQUEST = 1u << 9,
	EV_FW_ERROR = 1u << 10,
	EV_BEACON_MISS = 1u << 11,
	EV_AP_SEEN = 1u << 12,    /* a beacon or probe response from the AP we are with */
	EV_REG = 1u << 13,        /* a country or radio rules to hand on */
	EV_BSS = 1u << 14,        /* the AP's beacon asks for something new */
	EV_WOKE = 1u << 15,       /* the machine was asleep, and the card in use before */
	EV_NUMBERS = 1u << 16,    /* the packet numbers are lost (replay_row.h) */
	EV_SA = 1u << 17,         /* protected management frames: something to ask the AP, or to answer (saWork()) */
	EV_QUIT = 1u << 31,
};

enum Req { REQ_NONE, REQ_SCAN, REQ_JOIN, REQ_DISCONNECT };

static inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline void wle16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static struct qwx_bss_params bssWants(const struct anx_bss_params &p)
{
	struct qwx_bss_params q = { p.shortSlot, p.shortPreamble, p.erpProtect, (uint8_t)(p.hasTim ? p.dtimPeriod : 0) };
	return q;
}
static const uint8_t zeroMac[6] = {};
static const uint8_t llcSnap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };

static uint64_t nowNs()
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}
static uint64_t nowMs() { return nowNs() / 1000000; }

}
#include "../crypto/ccmp.h"
#include "../wpa/wpa3_join.h"
namespace {

/* A wait that took this much longer than asked: the machine itself stood still (a paused VM, firmware that keeps every CPU).
 * What the card said meanwhile still lies in its rings, so that time is no silence of the card */
static const uint64_t kStandMs = 500;
/* sleep for 2 ms; how many ms the machine stood still in it */
static uint64_t napMs()
{
	uint64_t t = nowMs();
	IOSleep(2);
	t = nowMs() - t;
	return t > kStandMs ? t : 0;
}

/* errno from the chip code (positive) -> the interface's codes */
static int wifiErr(int e)
{
	switch (e) {
	case 0: return kWiFiOK;
	case ENOMEM: case ENOBUFS: return kWiFiErrNoMem;
	case ENOSPC: case EBUSY: return kWiFiErrBusy;
	case EINVAL: return kWiFiErrInval;
	case ENXIO: return kWiFiErrNotUp;
	case EWOULDBLOCK: case ETIMEDOUT: return kWiFiErrTimeout;
	default: return kWiFiErrIO;
	}
}

class QwxBackend;

} /* namespace */

/* IOKit event-source actions are called with an OSObject owner; this one carries the backend pointer */
class AnxQwxTarget : public OSObject {
	OSDeclareDefaultStructors(AnxQwxTarget)
public:
	QwxBackend *be;
	bool initTarget(QwxBackend *b) { be = b; return OSObject::init(); }
};
OSDefineMetaClassAndStructors(AnxQwxTarget, OSObject)

namespace {

/* the chip code's buffer pool is shared by all cards and outlives them */
static IOSimpleLock *volatile poolLock;
static void showNotes(IOPCIDevice *pci);

class QwxBackend : public WiFiBackend {
public:
	QwxBackend(IOService *o, IOPCIDevice *p, WiFiBackendClient *c) : owner(o), pci(p), client(c)
	{
		bzero(bss, sizeof bss);
		bzero(&wpa, sizeof wpa);
	}
	~QwxBackend() override;
	bool attach();
	static IOReturn onSleepWake(void *self, void *, UInt32 what, IOService *, void *arg, vm_size_t);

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
	int disconnect(uint16_t reason) override;
	int setKey(const WiFiKey &k) override;
	int setCountry(const char cc[2]) override;
	int tx(const void *frame, size_t len) override;
	void getLinkInfo(WiFiLinkInfo *info) const override;
	void getStats(WiFiStats *s) const override
	{
		*s = stats;
		s->txErrors += qwx_card_tx_errors(card);
	}

	IOService *owner;
	IOPCIDevice *pci;
	WiFiBackendClient *client;
	IOMemoryMap *map = nullptr;
	IOWorkLoop *wl = nullptr;
	IOInterruptEventSource *irq = nullptr;
	IOTimerEventSource *poller = nullptr;
	AnaStorm storm = {};
	AnxQwxTarget *target = nullptr;
	IOLock *cardLock = nullptr;
	IOLock *evLock = nullptr;
	struct qwx_softc *card = nullptr;
	volatile bool up = false;
	volatile bool asleep = false;
	bool slept = false;                                     /* went to sleep with the card in use */
	StartGate gate;                                         /* powerOn() or powerOff() runs */
	bool ran = false;                                       /* the card was told where our memory is */
	CardBack back;						/* its configuration, for a slot that lost its power */
	IONotifier *sleepWake = nullptr;

	/* under cardLock */
	struct mbuf *rxHead = nullptr, *rxTail = nullptr;       /* received, not handed on yet */
	bool inIntr = false;
	uint32_t lateEvents = 0;                                /* to post once the queue has been handed on */
	bool txFull = false, txSpace = false;
	uint64_t pollAt = 0;                                    /* when the poller is due (ms) */
	uint32_t irqs = 0, pollFinds = 0;                       /* interrupts; times the poller found work without one */
	uint64_t heardAt = 0;                                   /* when the card last had something for us (ns) */
	bool irqDead = false;

	/* under evLock */
	uint32_t events = 0;
	Req req = REQ_NONE;
	WiFiScanRequest scanReq{};
	WiFiJoinParams joinReq{};
	/* the password or key of a join is taken over by the worker, or never needed: evLock held */
	void dropSecret() { anxWipe(joinReq.passphrase, sizeof joinReq.passphrase); anxWipe(joinReq.pmk, sizeof joinReq.pmk); joinReq.hasPMK = 0; }
	uint8_t joinIEs[256];
	uint16_t discReason = 0;
	uint8_t mgmtFrame[512];
	uint32_t mgmtLen = 0;
	uint8_t eapolFrame[512];
	uint32_t eapolLen = 0;
	uint8_t earlyEapol[14 + 512];
	uint32_t earlyEapolLen = 0;
	struct anx_bss_params heard{};                          /* the AP's beacon, as last heard (EV_BSS) */
	uint64_t csaAt = 0;                                     /* a channel switch the AP announced: when (ms), where to */
	uint8_t csaChannel = 0;
	volatile bool txQuiet = false;                          /* ... and nothing may be sent until then */

	thread_t ctlThread = nullptr;
	volatile bool quitting = false, ctlRunning = false;
	bool givesUp() const { return anaThreadGivesUp(ctlThread, quitting); }
	volatile bool ctlBusy = false;

	Bss bss[kMaxScan];
	volatile bool scanning = false;
	uint8_t mac[6] = {}, permMac[6] = {}, userMac[6] = {};
	bool userMacSet = false, macDirty = false;              /* dirty: the firmware's interface has another address */
	char chipName[48] = {}, fwName[64] = {};
	bool fiveGHz = false;
	volatile uint32_t linkState = kLinkDown;
	Bss cur{};
	uint16_t aid = 0;
	uint16_t mgmtSeq = 0;
	bool openNet = false;
	volatile bool keysSet = false, externalSupplicant = false, assocDone = false;
	struct anx_wpa wpa;
	Wpa3Join w3;                                            /* its queue of frames under evLock */
	/* protected management frames (../wpa/pmf.h), all under evLock. The card encrypts and decrypts those between the AP and us; the
	 * packet numbers, both ways, and the frames to everybody are ours */
	struct anx_pmf pmf{};
	uint64_t mgmtTxPn = 0, mgmtRxPn = 0;                    /* the last one used, and the last one taken */
	struct { bool reply, ask; uint8_t replyBody[4], askBody[4]; } sa{};
	uint16_t deauthReason = 0;
	uint64_t keyingSince = 0;
	uint64_t gtkStart[4] = {};
	uint16_t rxSeq[17];                                     /* the work loop's: the last sequence control, by TID */
	struct anx_replay_row row{};                            /* the work loop's */
	struct anx_ccmp_replay rxPtk{};                         /* and frames no reorder queue has checked (joinEpoch) */
	struct KeyInUse { bool set; uint8_t key[16]; } inUse[5] = {};  /* the group keys by number, then the pairwise one */
	volatile uint32_t joinEpoch = 0;
	uint32_t joinSeen = 0;
	struct anx_ccmp_replay rxGtk[4] = {};                   /* the work loop's; gtkEpoch says when to start over */
	volatile uint32_t gtkEpoch[4] = {};
	uint32_t gtkSeen[4] = {};
	WiFiStats stats{}, statsUp{};
	uint32_t rxOurs = 0, rxAll = 0;                         /* frames from the access point: to us alone, to everybody */
	uint64_t upSince = 0;
	unsigned told = 0;
	uint8_t rxEth[2400];                                    /* work loop only */

	void lock() { IOLockLock(cardLock); }
	void unlock() { IOLockUnlock(cardLock); }
	uint32_t service(bool timer);
	void interrupt(int count);
	void handleMgmt(uint8_t *f, uint32_t len, int rssi, uint32_t channel);
	bool believed(uint8_t *&f, uint32_t &len);
	void saWork(bool away);
	void sayCounts();
	void handleData(const uint8_t *f, uint32_t len, uint32_t flags, const uint8_t *iv);

	void post(uint32_t ev);
	uint32_t waitEvents(uint32_t mask, uint32_t ms);
	uint32_t waitScan(uint32_t mask, uint32_t ms);
	void clearEvents(uint32_t mask)
	{
		IOLockLock(evLock);
		events &= ~mask;
		IOLockUnlock(evLock);
	}

	int doScan(const WiFiScanRequest &q);
	int scanBand(const WiFiScanRequest &q, const uint8_t *chans, int n);
	volatile bool scanStop = false;
	WiFiScanRequest wanted = {};                            /* the network last scanned for by name: kept in the list */
	uint32_t scansShown = 0;
	int slotFor(const WiFiScanResult &r) const;
	bool joinCancelled();
	int doJoin(const WiFiJoinParams &p);
	int joinOnce(const WiFiJoinParams &p);
	void installIgtk();
	/* a frame whose number has to be new. Said when nothing gets in any more: the link has to be made anew */
	bool numberFresh(struct anx_ccmp_replay *r, bool group, int counter, uint64_t pn)
	{
		if (anx_ccmp_replay_check(r, counter, pn)) {
			anx_replay_row_note(&row, r, group, counter, pn, 1);
			return true;
		}
		if (anx_replay_row_refused(&row, r, group, counter, pn, nowMs()))
			post(EV_NUMBERS);
		return false;
	}
	void doDisconnect(uint16_t reason, bool sendDeauth);
	void apSays(const uint8_t *ies, uint32_t len, uint16_t capability);
	void channelSwitch();
	void checkAp();
	void rekey();
	int restartIfNeeded();
	bool txDrained(uint32_t ms);
	bool txEmpty();
	bool txFlush();
	/* a full queue takes longer than a second at the lowest rates, and it is worth the wait while it gets shorter. An access
	 * point gives up on message 4 after about three seconds, so what is still there then is thrown away */
	bool holdTx() { return txStop(kGateHeld, [] { IOSleep(1); }) && (txDrained(2000) || txEmpty()); }
	int changePairwise(const uint8_t *key, uint32_t len);
	int installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc);
	int sendMgmt(uint16_t fc, const uint8_t *body, uint32_t len);
	int sendAssoc(const WiFiJoinParams &p);
	int sendData(const uint8_t *da, const uint8_t *typeAndPayload, size_t len);
	int sendEapol(const uint8_t *eapol, size_t len);
	void setLink(uint32_t state, int reason);
	const Bss *findBss(const WiFiJoinParams &p);
	void forgetBss(const uint8_t *bssid)
	{
		for (auto &b : bss)
			if (b.valid && !memcmp(b.r.bssid, bssid, 6))
				b.valid = false;
	}
	void ctlLoop();
	static void ctlMain(void *arg, wait_result_t)
	{
		((QwxBackend *)arg)->ctlLoop();
		anaThreadOver(&((QwxBackend *)arg)->ctlRunning);
	}
};

/* ---- what the chip code asks for (qwx_compat.h) --------------------------------------------------------- */

struct DmaMem {
	IOBufferMemoryDescriptor *md;
	IODMACommand *cmd;
	DmaMem *next;           /* in keptDma */
	uint8_t *piece;         /* a piece of the reserve: where (md and cmd belong to the reserve) */
	size_t size, align;
	uint64_t pa;
};

} /* namespace */

extern "C" {

/*
 * Every line also goes into a buffer that report() below shows in the device tree: neither the message buffer nor
 * macOS's log keeps the lines of a driver that starts early in the boot (seen on 27.3), and a tester's report lives on
 * them. The first lines stay, and the latest. Nothing in them names a network or an address.
 */
static char noteFirst[6144], noteLast[6144];
static uint32_t noteFirstLen, noteLastLen;          /* noteLastLen counts on: the place is what is left over */
static volatile bool noteNew;

void qwx_os_printf(const char *fmt, ...)
{
	char line[200];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	IOLog("%s", line);
	if (n <= 0 || !poolLock)
		return;
	if (n >= (int)sizeof line) {
		n = sizeof line - 1;
		line[n - 1] = '\n';
	}
	IOSimpleLockLock(poolLock);
	if (noteFirstLen + n <= sizeof noteFirst && noteLastLen == 0) {
		memcpy(noteFirst + noteFirstLen, line, n);
		noteFirstLen += n;
	} else {
		for (int i = 0; i < n; i++)
			noteLast[noteLastLen++ % sizeof noteLast] = line[i];
	}
	noteNew = true;
	IOSimpleLockUnlock(poolLock);
}

/* sizes are kept in front: the OpenBSD code gives 0 or a different size to free() in places */
void *qwx_os_malloc(size_t size, int)
{
	uint64_t *p = (uint64_t *)IOMalloc(size + 16);
	if (!p)
		return nullptr;
	bzero(p, size + 16);
	p[0] = size + 16;
	return p + 2;
}

void qwx_os_free(void *v, size_t)
{
	if (v) {
		uint64_t *p = (uint64_t *)v - 2;
		IOFree(p, p[0]);
	}
}

int qwx_os_tsleep(void *ctx, void *chan, const char *what, uint64_t ns)
{
	QwxBackend *be = (QwxBackend *)ctx;
	uint64_t deadline, dt;
	nanoseconds_to_absolutetime(ns, &dt);
	clock_absolutetime_interval_to_deadline(dt, &deadline);
	uint64_t since = nowNs();
	if (be->givesUp())
		return EWOULDBLOCK;
	if (IOLockSleepDeadline(be->cardLock, chan, deadline, THREAD_UNINT) != THREAD_TIMED_OUT)
		return 0;
	if (nowNs() - since > ns + kStandMs * 1000000) {        /* the machine stood still: the whole time once more */
		since = nowNs();
		clock_absolutetime_interval_to_deadline(dt, &deadline);
		if (IOLockSleepDeadline(be->cardLock, chan, deadline, THREAD_UNINT) != THREAD_TIMED_OUT)
			return 0;
	}
	/* a second or more without the answer to a command, nor anything else: the firmware is gone */
	if (be->up && ns >= 1000000000ULL && be->heardAt < since) {
		LOG("no answer from the firmware (%s)", what);
		be->post(EV_FW_ERROR);
	}
	return EWOULDBLOCK;
}

void qwx_os_wakeup(void *chan) { thread_wakeup((event_t)chan); }

void qwx_os_delay(uint32_t us)
{
	if (us >= 1000)
		IOSleep((us + 999) / 1000);     /* (with the card's lock held: nothing else has business there then) */
	else
		IODelay(us);
}

uint32_t qwx_os_random(void)
{
	uint32_t v;
	read_random(&v, sizeof v);
	return v;
}

uint64_t qwx_os_uptime_ns(void) { return nowNs(); }

/*
 * The chip code gives its memory back when it stops and asks for the same pieces when it starts, some of them megabytes in one
 * piece below 4 GiB. A few minutes into macOS there is no such piece left (seen with 3 GB of memory: every start after the
 * first one failed), so what was given back is kept here for the next start, until the card's driver goes.
 */
static DmaMem *keptDma;
static void dropDma(DmaMem *d);

static DmaMem *takeKept(size_t size, size_t align, bool any)
{
	DmaMem *d = nullptr;
	if (!poolLock)
		return nullptr;
	IOSimpleLockLock(poolLock);
	for (DmaMem **pp = &keptDma; *pp; pp = &(*pp)->next)
		if (any || ((*pp)->size == size && (*pp)->align == align)) {
			d = *pp;
			*pp = d->next;
			break;
		}
	IOSimpleLockUnlock(poolLock);
	return d;
}

static bool leftLoose;                  /* what is kept there may still be written to by a card that is gone from here */
static uint32_t keptKB()
{
	size_t n = 0;
	if (!poolLock)
		return 0;
	IOSimpleLockLock(poolLock);
	for (DmaMem *d = keptDma; d; d = d->next)
		n += d->size;
	IOSimpleLockUnlock(poolLock);
	return (uint32_t)(n >> 10);
}

static DmaMem *newDma(size_t size, size_t align)
{
	DmaMem *d = (DmaMem *)IOMalloc(sizeof *d);
	if (!d)
		return nullptr;
	bzero(d, sizeof *d);
	d->size = size;
	d->align = align;
	UInt64 off = 0;
	IODMACommand::Segment64 seg;
	UInt32 n = 1;
	d->md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, 0xffffffffULL & ~(mach_vm_address_t)(align - 1));
	if (!d->md || d->md->prepare() != kIOReturnSuccess) {
		OSSafeReleaseNULL(d->md);
		IOFree(d, sizeof *d);
		return nullptr;
	}
	d->cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, 0, IODMACommand::kMapped, 0,
	    (UInt32)align);
	IOReturn e1 = d->cmd ? d->cmd->setMemoryDescriptor(d->md) : kIOReturnNoMemory;
	IOReturn e2 = e1 ? e1 : d->cmd->gen64IOVMSegments(&off, &seg, &n);
	/* memory from above 4 GiB would be copied to a place below by IODMACommand: the card and we would look at
	 * different pages */
	IOByteCount whole = 0;
	if (!e2 && d->md->getPhysicalSegment(0, &whole, kIOMemoryMapperNone) >> 32)
		e2 = kIOReturnNotAligned;
	if (e2 || n != 1 || seg.fLength < size || (seg.fIOVMAddr & (align - 1))) {
		LOG("DMA memory of %zu bytes, alignment %zu: 0x%x 0x%x, %u segments, 0x%llx + 0x%llx", size, align, e1, e2,
		    (unsigned)n, seg.fIOVMAddr, seg.fLength);
		dropDma(d);
		return nullptr;
	}
	bzero(d->md->getBytesNoCopy(), size);
	d->pa = seg.fIOVMAddr;
	return d;
}

/*
 * The reserve: one piece of memory below 4 GiB, taken when the card is first seen, early in the boot, and kept for good. What
 * the chip code asks for in pieces of more than 64 KiB is cut from it (about 20 MiB: the firmware's image and the room for its
 * crash dump, its own memory, the large rings). When the firmware comes from files on the disk the card starts minutes later,
 * and by then not even its image could be had in one piece (seen with 3 GB of memory).
 * It outlives this kext: an unload by hand would lose it, and minutes after the start there is no second one. The platform
 * object of macOS holds its IODMACommand (which holds the memory; the registry shows neither addresses nor contents of one),
 * and the next load takes it from there. Not when the card stays and didn't confirm
 * that it is off the bus: that piece may be written to. A card that macOS is taking out of its slot never confirms (its
 * configuration space reads as ones from then on), but the next card there comes after a reset, and only a card uses this memory.
 */
static DmaMem *reserve;
static const char kReserveKey[] = "AnathemaWiFi card memory";
static struct { uint32_t at, len; } reserveUsed[64];       /* sorted by place */
static uint32_t reserveN;

static void leaveReserve(bool forNext)
{
	IOService *p = IOService::getPlatform();
	if (!reserve || !p)
		return;
	if (forNext)
		p->setProperty(kReserveKey, reserve->cmd);
	else
		p->removeProperty(kReserveKey);
}

/* what an earlier load of this kext left */
static DmaMem *leftReserve()
{
	IOService *p = IOService::getPlatform();
	OSObject *o = p ? p->copyProperty(kReserveKey) : nullptr;
	IODMACommand *cmd = OSDynamicCast(IODMACommand, o);
	IOBufferMemoryDescriptor *md = cmd ? OSDynamicCast(IOBufferMemoryDescriptor, cmd->getIOMemoryDescriptor()) : nullptr;
	IODMACommand::Segment64 seg = {};
	UInt64 off = 0;
	UInt32 n = 1;
	DmaMem *d = nullptr;
	if (md && cmd->gen64IOVMSegments(&off, &seg, &n) == kIOReturnSuccess && n == 1 && seg.fLength >= md->getLength() &&
	    !(seg.fIOVMAddr & ((8u << 20) - 1)) && (d = (DmaMem *)IOMalloc(sizeof *d))) {
		bzero(d, sizeof *d);
		md->retain();
		d->md = md;
		d->cmd = cmd;                   /* with the count copyProperty() took */
		d->size = (size_t)md->getLength();
		d->align = 8u << 20;
		d->pa = seg.fIOVMAddr;
		LOG("the card's memory of the last load is used again");
		return d;
	}
	OSSafeReleaseNULL(o);
	return nullptr;
}

static void takeReserve()
{
	if (!poolLock) {
		IOSimpleLock *l = IOSimpleLockAlloc();
		if (l && !OSCompareAndSwapPtr(nullptr, l, (void *volatile *)&poolLock))
			IOSimpleLockFree(l);
	}
	if (reserve || !poolLock)
		return;
	if ((reserve = leftReserve()))
		return;
	/* (aligned to 8 MiB: the firmware wants its memory aligned to its size) */
	for (uint32_t mb = 32; mb >= 16 && !reserve; mb -= 8)
		reserve = newDma((size_t)mb << 20, 8u << 20);
	leaveReserve(true);
	if (reserve)
		LOG("%u MB of memory set aside for the card", (unsigned)(reserve->size >> 20));
	else
		LOG("no 16 MB in one piece are left for the card: it is started with what there is; if that fails, restart macOS with the card in place");
}

static DmaMem *cutReserve(size_t size, size_t align)
{
	DmaMem *d;
	if (!reserve || size > reserve->size || !(d = (DmaMem *)IOMalloc(sizeof *d)))
		return nullptr;
	bzero(d, sizeof *d);
	d->size = size;
	d->align = align;
	IOSimpleLockLock(poolLock);
	uint64_t at = 0;
	uint32_t i = 0;
	bool fits = false;
	for (; reserveN < 64 && i <= reserveN; i++) {
		at = ((reserve->pa + at + align - 1) & ~(uint64_t)(align - 1)) - reserve->pa;
		if (at + size <= (i < reserveN ? reserveUsed[i].at : reserve->size)) {
			fits = true;
			break;
		}
		if (i < reserveN)
			at = (uint64_t)reserveUsed[i].at + reserveUsed[i].len;
	}
	if (fits) {
		for (uint32_t k = reserveN++; k > i; k--)
			reserveUsed[k] = reserveUsed[k - 1];
		reserveUsed[i].at = (uint32_t)at;
		reserveUsed[i].len = (uint32_t)size;
	}
	IOSimpleLockUnlock(poolLock);
	if (!fits) {
		IOFree(d, sizeof *d);
		return nullptr;
	}
	d->piece = (uint8_t *)reserve->md->getBytesNoCopy() + at;
	d->pa = reserve->pa + at;
	return d;
}

static void giveBack(DmaMem *d)
{
	uint32_t at = (uint32_t)(d->pa - reserve->pa);
	IOSimpleLockLock(poolLock);
	for (uint32_t i = 0; i < reserveN; i++)
		if (reserveUsed[i].at == at) {
			for (reserveN--; i < reserveN; i++)
				reserveUsed[i] = reserveUsed[i + 1];
			break;
		}
	IOSimpleLockUnlock(poolLock);
	IOFree(d, sizeof *d);
}

void *qwx_os_dma_alloc(size_t size, size_t align, uint64_t *paddr, void **handle)
{
	DmaMem *d = nullptr;
	size = (size + 4095) & ~(size_t)4095;
	/* one page alone can come from above 4 GiB despite the mask (seen on 27.3); two are allocated as asked */
	if (size < 8192)
		size = 8192;
	if (align < 4096)
		align = 4096;
	if (size > 65536)
		d = cutReserve(size, align);
	if (!d)
		d = takeKept(size, align, false);
	if (!d)
		d = newDma(size, align);
	if (!d)
		return nullptr;
	void *va = d->piece ? d->piece : d->md->getBytesNoCopy();
	bzero(va, size);
	*paddr = d->pa;
	*handle = d;
	return va;
}

void qwx_os_dma_free(void *handle)
{
	DmaMem *d = (DmaMem *)handle;
	if (!d)
		return;
	if (d->piece) {
		giveBack(d);
		return;
	}
	IOSimpleLockLock(poolLock);
	d->next = keptDma;
	keptDma = d;
	IOSimpleLockUnlock(poolLock);
}

static void dropDma(DmaMem *d)
{
	if (d->cmd) {
		d->cmd->clearMemoryDescriptor();
		d->cmd->release();
	}
	if (d->md) {
		d->md->complete();
		d->md->release();
	}
	IOFree(d, sizeof *d);
}

/* (the card's own 256 bytes; nothing here uses the extended ones) */
uint32_t qwx_os_pci_read(void *ctx, uint32_t off)
{
	return off < 256 ? ((QwxBackend *)ctx)->pci->configRead32((UInt8)off) : ~0u;
}
void qwx_os_pci_write(void *ctx, uint32_t off, uint32_t v)
{
	if (off < 256)
		((QwxBackend *)ctx)->pci->configWrite32((UInt8)off, v);
}

int qwx_os_firmware(const char *name, const uint8_t **data, size_t *len)
{
	for (const struct qwx_fw_image *i = qwx_fw_images; i->name; i++) {
		if (!strcmp(i->name, name)) {
			*data = i->data;
			*len = i->len;
			return 0;
		}
	}
	/* the chip's "wcn6855-hw2.0/amss" is wcn6855-amss.bin on the disk (hw2.1 has the same files; shared/fw_file.h) */
	const char *slash = strchr(name, '/');
	char file[48];
	if (!slash || strncmp(name + 7, "-hw", 3))
		return ENOENT;
	snprintf(file, sizeof file, "%.7s-%s.bin", name, slash + 1);
	return anx_fw_get(file, data, len) ? 0 : ENOENT;
}

/* LEN bytes of physical memory; CALL gets them (mapped only for that time) */
extern "C++" {
template <typename F> static bool withPhysical(uint64_t pa, uint32_t len, F call)
{
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(pa, len, kIODirectionIn | kIOMemoryMapperNone, nullptr);
	IOMemoryMap *mm = md ? md->map(kIOMapReadOnly) : nullptr;
	bool ok = mm != nullptr;
	if (ok)
		call((const uint8_t *)mm->getVirtualAddress());
	OSSafeReleaseNULL(mm);
	OSSafeReleaseNULL(md);
	return ok;
}
}

/* the firmware's SMBIOS tables, where the EFI configuration table (which the loader puts in the device tree) says */
int qwx_os_smbios(uint8_t type, int nth, uint8_t *buf, size_t len)
{
	static const struct { const char *path; bool v3; } entries[] = {
		{ "/efi/configuration-table/F2FD1544-9794-4A2C-992E-E5BBCF20E394", true },
		{ "/efi/configuration-table/EB9D2D31-2D88-11D3-9A16-0090273FC14D", false },
	};
	bzero(buf, len);
	for (const auto &e : entries) {
		IORegistryEntry *n = IORegistryEntry::fromPath(e.path, gIODTPlane);
		OSObject *o = n ? n->copyProperty("table") : nullptr;
		OSData *d = OSDynamicCast(OSData, o);
		uint64_t pa = 0, table = 0;
		uint32_t size = 0;
		if (d && d->getLength() == 8)
			memcpy(&pa, d->getBytesNoCopy(), 8);
		OSSafeReleaseNULL(o);
		OSSafeReleaseNULL(n);
		if (!pa)
			continue;
		withPhysical(pa, 32, [&](const uint8_t *p) {
			uint32_t a;
			uint16_t l;
			if (e.v3 && !memcmp(p, "_SM3_", 5)) {
				memcpy(&size, p + 12, 4);
				memcpy(&table, p + 16, 8);
			} else if (!e.v3 && !memcmp(p, "_SM_", 4)) {
				memcpy(&l, p + 0x16, 2);
				memcpy(&a, p + 0x18, 4);
				size = l;
				table = a;
			}
		});
		if (!table || size < 4 || size > 1024 * 1024)
			continue;
		bool found = false;
		withPhysical(table, size, [&](const uint8_t *p) {
			/* each: type, length, handle, the rest; then strings, each with a zero, and one more zero */
			for (uint32_t i = 0; i + 4 <= size && p[i + 1] >= 4 && i + p[i + 1] <= size; ) {
				uint32_t end = i + p[i + 1];
				uint32_t s = end;
				while (end + 1 < size && (p[end] || p[end + 1]))
					end++;
				if (p[i] == type && nth-- == 0) {
					while (s < size && p[s])
						s++;
					uint32_t k = s - i;
					memcpy(buf, p + i, k < len ? k : len - 1);
					found = true;
					return;
				}
				if (p[i] == 127)
					return;
				i = end + 2;
			}
		});
		return found ? 0 : ENOENT;
	}
	return ENOENT;
}

void qwx_os_pool_lock(void) { IOSimpleLockLock(poolLock); }
void qwx_os_pool_unlock(void) { IOSimpleLockUnlock(poolLock); }

/* (cardLock held) */
void qwx_os_timer_kick(void *ctx, uint64_t ms)
{
	QwxBackend *be = (QwxBackend *)ctx;
	uint64_t at = nowMs() + (ms ? ms : 1);
	if (be->poller && at < be->pollAt) {
		be->pollAt = at;
		be->poller->setTimeoutMS((UInt32)(ms ? ms : 1));
	}
}

/* ---- what the chip code reports (qwx_glue.h), cardLock held --------------------------------------------- */

static void queueFrame(QwxBackend *be, struct mbuf *m, uint64_t note)
{
	qwx_frame_note(m, note);
	qwx_frame_set_next(m, nullptr);
	if (be->rxTail)
		qwx_frame_set_next(be->rxTail, m);
	else
		be->rxHead = m;
	be->rxTail = m;
}

/* note: bit 63 management; bits 0-7 RSSI, 8-31 rxi flags (data) or the channel (management) */
void qwx_glue_mgmt_rx(void *os, struct mbuf *m, int rssi, uint32_t channel)
{
	queueFrame((QwxBackend *)os, m, 1ull << 63 | (uint8_t)rssi | (uint64_t)(channel & 0xffffff) << 8);
}

void qwx_glue_data_rx(void *os, struct mbuf *m, int rssi, uint32_t flags)
{
	queueFrame((QwxBackend *)os, m, (uint8_t)rssi | (uint64_t)(flags & 0xffffff) << 8);
}

static void report(QwxBackend *be, uint32_t ev)
{
	if (be->inIntr)
		be->lateEvents |= ev;   /* after the frames that came before it */
	else
		be->post(ev);
}

void qwx_glue_scan_done(void *os, int failed)
{
	(void)failed;
	report((QwxBackend *)os, EV_SCAN_DONE);
}
void qwx_glue_reg_changed(void *os) { report((QwxBackend *)os, EV_REG); }
void qwx_glue_beacon_miss(void *os) { report((QwxBackend *)os, EV_BEACON_MISS); }
void qwx_glue_bus_master(void *os) { QwxBackend *b = (QwxBackend *)os; b->ran = true; anaPCIMaster(b->pci, !b->gate.late()); }

void qwx_glue_fw_crash(void *os) { report((QwxBackend *)os, EV_FW_ERROR); }

void qwx_glue_tx_done(void *os)
{
	QwxBackend *be = (QwxBackend *)os;
	if (be->txFull) {
		be->txFull = false;
		be->txSpace = true;
	}
}

} /* extern "C" */

namespace {

/* ---- attach: map, interrupt, threads ------------------------------------------------------------------- */

bool QwxBackend::attach()
{
	w3.allow(true);
	if (!poolLock) {
		IOSimpleLock *l = IOSimpleLockAlloc();
		if (!l)
			return false;
		if (!OSCompareAndSwapPtr(nullptr, l, (void *volatile *)&poolLock))
			IOSimpleLockFree(l);
	}
	cardLock = IOLockAlloc();
	evLock = IOLockAlloc();
	wl = IOWorkLoop::workLoop();
	target = OSTypeAlloc(AnxQwxTarget);
	if (!cardLock || !evLock || !wl || !target || !target->initTarget(this))
		return false;

	anaPCIQuiet(pci);                                       /* (on: qwx_glue_bus_master()) */
	pci->setMemoryEnable(true);
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map || map->getLength() < 0x100000) {
		LOG("no usable BAR0");
		return false;
	}

	/* registering a message interrupt switches bus mastering on: the card must have forgotten earlier rings by then
	 * (its global reset, PCIE_SOC_GLOBAL_RESET, as qwx_pci_soc_global_reset() does before each start) */
	volatile uint32_t *reset = (volatile uint32_t *)(map->getVirtualAddress() + 0x3008);
	uint32_t was = *reset;
	if (was != 0xffffffff) {
		*reset = was | 1;
		(void)*reset;
		IOSleep(10);
		*reset = was & ~1u;
		(void)*reset;
		IOSleep(10);
	}
	int irqIndex = -1;
	for (int i = 0, type = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++) {
		if ((type & kIOInterruptTypePCIMessaged) && irqIndex < 0)
			irqIndex = i;
	}
	if (irqIndex >= 0) {
		irq = IOInterruptEventSource::interruptEventSource(target,
		    [](OSObject *o, IOInterruptEventSource *, int n) { ((AnxQwxTarget *)o)->be->interrupt(n); },
		    pci, irqIndex);
		if (!irq || wl->addEventSource(irq) != kIOReturnSuccess) {
			LOG("cannot use interrupt source %d: polling only", irqIndex);
			OSSafeReleaseNULL(irq);
		} else {
			/* the MSI address and data are in the PCI capability from here on: the rings are told them */
			irq->enable();
		}
	} else {
		LOG("no message-signalled interrupt: polling only");
	}
	anaPCIQuiet(pci);
	poller = IOTimerEventSource::timerEventSource(target,
	    [](OSObject *o, IOTimerEventSource *) { ((AnxQwxTarget *)o)->be->service(true); });
	if (!poller || wl->addEventSource(poller) != kIOReturnSuccess)
		return false;

	lock();
	card = qwx_card_attach(this, (volatile void *)map->getVirtualAddress(), map->getLength(),
	    map->getPhysicalAddress());
	unlock();
	showNotes(pci);
	if (!card)
		return false;
	ctlRunning = true;
	if (kernel_thread_start(&QwxBackend::ctlMain, this, &ctlThread) != KERN_SUCCESS) {
		ctlRunning = false;
		ctlThread = nullptr;
		return false;
	}
	sleepWake = registerPrioritySleepWakeInterest(onSleepWake, this);
	if (!sleepWake)
		LOG("no news of sleep and wake: the card will not work after a sleep");
	return true;
}

/* Asleep the card has no power: its firmware and its registers are gone, and what it was told of our memory with them. So it is
 * stopped before, which is all Linux does for a card that is not to wake the machine; on waking the front end hears of a
 * fatal error and answers with powerOn(), which begins with the card's reset, and joins again. Before a restart or shutdown the
 * card is stopped too: nothing may write to memory that the next system owns. */
IOReturn QwxBackend::onSleepWake(void *self, void *, UInt32 what, IOService *, void *arg, vm_size_t)
{
	QwxBackend *b = (QwxBackend *)self;
	switch (what) {
	case kIOMessageSystemWillSleep:
	case kIOMessageSystemWillPowerOff:
	case kIOMessageSystemWillRestart:
		b->asleep = true;
		__sync_synchronize();
		if (b->gate.wait()) {                    /* a start or stop that runs ends first */
			b->slept |= b->up;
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

QwxBackend::~QwxBackend()
{
	if (sleepWake)
		sleepWake->remove();
	asleep = true;
	__sync_synchronize();
	quitting = true;
	gate.drain();
	if (ctlThread) {
		post(EV_QUIT);
		anaThreadEnd(&ctlThread, &ctlRunning, "AnathemaWiFi: Qualcomm");
	}
	stopCard();
	anaStormOver(&storm, pci, nullptr);
	if (poller) { poller->cancelTimeout(); wl->removeEventSource(poller); OSSafeReleaseNULL(poller); }
	if (irq) { irq->disable(); wl->removeEventSource(irq); OSSafeReleaseNULL(irq); }
	const bool off = anaPCIOff(pci), loose = !off && (ran || leftLoose);
	leftLoose = loose;
	leaveReserve(!loose || pci->isInactive());
	OSSafeReleaseNULL(wl);
	if (card) {
		lock();
		qwx_card_detach(card);
		card = nullptr;
		unlock();
	}
	/* A card that doesn't confirm it is off the bus may still write there: what it was told about stays where it is, until a card
	 * does confirm it, else until the restart. The reserve and the frames always do */
	if (!loose)
		while (DmaMem *d = takeKept(0, 0, true))
			dropDma(d);
	else if (uint32_t kept = keptKB())
		LOG("the card doesn't confirm that it is off the bus: %u KB it could write to are not given back", kept);
	while (rxHead) {
		struct mbuf *m = rxHead;
		rxHead = qwx_frame_next(m);
		qwx_frame_free(m);
	}
	OSSafeReleaseNULL(target);
	OSSafeReleaseNULL(map);
	if (cardLock) IOLockFree(cardLock);
	if (evLock) IOLockFree(evLock);
}

/* the driver's lines as one property of the card, with | between them ("AnathemaWiFi log") */
static void showNotes(IOPCIDevice *pci)
{
	if (!noteNew || !poolLock)
		return;
	uint32_t size = sizeof noteFirst + sizeof noteLast + 1, n;
	char *t = (char *)IOMalloc(size);
	if (!t)
		return;
	IOSimpleLockLock(poolLock);
	noteNew = false;
	memcpy(t, noteFirst, n = noteFirstLen);
	uint32_t from = noteLastLen > sizeof noteLast ? noteLastLen - (uint32_t)sizeof noteLast : 0;
	while (from < noteLastLen)
		t[n++] = noteLast[from++ % sizeof noteLast];
	IOSimpleLockUnlock(poolLock);
	t[n] = 0;
	for (uint32_t i = 0; i < n; i++)
		if (t[i] == '\n' || (uint8_t)t[i] < ' ')
			t[i] = '|';
	pci->setProperty("AnathemaWiFi log", t);
	IOFree(t, size);
}

/* ---- the interrupt and the timer (the work loop's thread) ------------------------------------------------ */

void QwxBackend::interrupt(int count)
{
	uint32_t found = service(false);
	/* (also while it is off: then it stays quiet until start(), which has the timer running from the beginning) */
	if (anaStormCount(&storm, nowNs(), count, found, pci, irq)) {
		if (up) {
			lock();
			pollAt = nowMs() + 1;
			poller->setTimeoutMS(1);
			unlock();
		}
		if (storm.times == 1)
			LOG("the card interrupts without end: polling for %d s each time", kAnaStormSeconds);
	}
}

/* how much there was to do: frames, and rounds that had work for the rings without any */
uint32_t QwxBackend::service(bool timer)
{
	if (timer)
		anaStormTick(&storm, nowNs(), pci, irq);
	lock();
	if (!card) {
		unlock();
		return 0;
	}
	uint64_t now = nowMs();
	inIntr = true;
	/* the timer looks at the rings too: a backstop for a lost interrupt, and the only way without one. Several
	 * passes while there is work: the one message covers every ring */
	int passes = 0;
	while (passes < 8 && qwx_card_intr(card))
		passes++;
	if (passes)
		heardAt = nowNs();
	if (!timer)
		irqs++;
	else if (passes)
		pollFinds++;
	if (timer) {
		/* (an interrupt that never comes must not go unnoticed behind this) */
		if (irq && !irqDead && irqs == 0 && pollFinds >= 20) {
			irqDead = true;
			LOG("the card has had work %u times and never interrupted: polling only", pollFinds);
		}
		uint32_t next = storm.end ? 1 : irq && !irqDead ? 100 : 5;
		pollAt = now + next;
		poller->setTimeoutMS(next);
		qwx_card_timeouts(card, now);
	}
	inIntr = false;
	struct mbuf *list = rxHead;
	rxHead = rxTail = nullptr;
	uint32_t ev = lateEvents;
	lateEvents = 0;
	bool space = txSpace;
	txSpace = false;
	unlock();

	uint32_t found = passes;
	while (list) {
		struct mbuf *m = list;
		list = qwx_frame_next(m);
		found++;
		uint64_t note = qwx_frame_noted(m);
		int len;
		uint8_t *f = qwx_frame_data(m, &len);
		int rssi = (int8_t)(note & 0xff);
		uint32_t info = (uint32_t)(note >> 8) & 0xffffff;
		if (len >= 24) {
			if (note >> 63)
				handleMgmt(f, (uint32_t)len, rssi, info);
			else
				handleData(f, (uint32_t)len, info, qwx_frame_iv(m));
		}
		qwx_frame_free(m);
	}
	if (ev)
		post(ev);
	if (space)
		client->wifiTxSpace();
	return found;
}

void QwxBackend::post(uint32_t ev)
{
	IOLockLock(evLock);
	events |= ev;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
}

uint32_t QwxBackend::waitEvents(uint32_t mask, uint32_t ms)
{
	uint64_t deadline, start = nowMs();
	clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
	IOLockLock(evLock);
	for (bool again = false; !(events & mask) && !givesUp();) {
		if (IOLockSleepDeadline(evLock, &events, deadline, THREAD_UNINT) != THREAD_TIMED_OUT)
			continue;
		if (again || (events & mask) || nowMs() - start <= ms + kStandMs)
			break;
		again = true;           /* the machine stood still: once more */
		clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
	}
	uint32_t got = givesUp() ? mask & EV_QUIT : events & mask;
	events &= ~got;
	IOLockUnlock(evLock);
	return got;
}

/* ---- received frames ------------------------------------------------------------------------------------ */

/* how much of a list of LEN bytes are whole elements that fit in MAX */
static uint32_t wholeElements(const uint8_t *ies, uint32_t len, uint32_t max)
{
	uint32_t n = 0;
	while (n + 2 <= len && n + 2 + ies[n + 1] <= len && n + 2 + ies[n + 1] <= max)
		n += 2 + ies[n + 1];
	return n;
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

/* A deauthentication, disassociation or action frame in our access point's name, on a link with protected management frames: may it be
 * acted on? What the card could not decrypt never gets here (qwx_mgmt_rx_event()). One it did decrypt still has its CCMP header and MIC,
 * and its number is for us to check: it comes out of here without them, one to everybody without the element with its MIC */
bool QwxBackend::believed(uint8_t *&f, uint32_t &len)
{
	const bool group = f[4] & 1, sealed = f[1] & 0x40;
	uint8_t out[4];
	uint16_t trid;
	enum anx_pmf_verdict v = ANX_PMF_DROP;
	/* (half in its name: a forgery) */
	bool ok = !memcmp(f + 10, cur.r.bssid, 6) && !memcmp(f + 16, cur.r.bssid, 6) && (group || !memcmp(f + 4, mac, 6));
	read_random(&trid, sizeof trid);
	IOLockLock(evLock);
	if (ok && sealed) {
		/* a whole frame, under the pairwise key (number 0), with a number not seen before */
		ok = !group && pmf.keyed && len >= 24 + ANX_CCMP_MORE && !(f[1] & 0x84) && !(f[22] & 0x0f) && !(f[27] >> 6) &&
		    anx_ccmp_hdr_pn(f + 24) > mgmtRxPn;
		if (ok) {
			mgmtRxPn = anx_ccmp_hdr_pn(f + 24);
			memmove(f + ANX_CCMP_HDR, f, 24);
			f += ANX_CCMP_HDR;
			len -= ANX_CCMP_MORE;
		}
	}
	if (ok) {
		size_t n = len;
		v = anx_pmf_rx(&pmf, f, &n, sealed, nowMs(), trid, out);
		len = (uint32_t)n;
	}
	/* (what there is to say goes out from the control thread) */
	if (v == ANX_PMF_REPLY) {
		memcpy(sa.replyBody, out, 4);
		sa.reply = true;
	} else if (v == ANX_PMF_ASK) {
		memcpy(sa.askBody, out, 4);
		sa.ask = true;
	}
	if (v == ANX_PMF_REPLY || v == ANX_PMF_ASK) {
		events |= EV_SA;
		IOLockWakeup(evLock, &events, false);
	}
	IOLockUnlock(evLock);
	if (v == ANX_PMF_ASK)
		LOG("a farewell in clear in the access point's name: not believed, asking it");
	if (v == ANX_PMF_DROP)
		stats.rxDropped++;
	return v == ANX_PMF_PASS;
}

/* the control thread's: what believed() left to say, and the repeats of a question that has no answer yet. AWAY: a scan has the card on
 * other channels, no time to count an answer as missing */
void QwxBackend::saWork(bool away)
{
	uint8_t reply[4], ask[4];
	enum anx_pmf_tick t = ANX_PMF_IDLE;
	IOLockLock(evLock);
	const bool on = pmf.on && pmf.keyed, answer = on && sa.reply;
	if (answer)
		memcpy(reply, sa.replyBody, 4);
	if (on && sa.ask) {
		memcpy(ask, sa.askBody, 4);
		t = ANX_PMF_SEND;
	} else if (on && pmf.query) {
		if (away)
			pmf.query_sent = nowMs();
		else
			t = anx_pmf_poll(&pmf, nowMs(), ask);
	}
	sa.reply = sa.ask = false;
	IOLockUnlock(evLock);
	if (answer)
		sendMgmt(0x00d0, reply, 4);             /* (not sent: it asks again) */
	if (t == ANX_PMF_SEND && sendMgmt(0x00d0, ask, 4)) {
		IOLockLock(evLock);
		if (pmf.asked > 0)
			pmf.asked--;                    /* what was never sent has no answer */
		IOLockUnlock(evLock);
	}
	if (t == ANX_PMF_LOST) {
		LOG("the access point does not know us any more: leaving");
		doDisconnect(2 /* authentication no longer valid */, true);
	}
}

void QwxBackend::handleMgmt(uint8_t *f, uint32_t len, int rssi, uint32_t channel)
{
	uint8_t sub = f[0] & 0xf0;
	if ((f[0] & 0x0c) != 0)
		return;
	if (sub == 0x80 || sub == 0x50) {          /* beacon, probe response */
		if (len < 36)
			return;
		if (linkState != kLinkDown && !memcmp(f + 16, cur.r.bssid, 6)) {
			stats.beacons++;
			cur.r.rssi = (int8_t)rssi;
			stats.rssi = (int8_t)rssi;
			if (sub == 0x80)
				client->wifiBeacon(f, len);
			apSays(f + 36, len - 36, le16(f + 34));
			post(EV_AP_SEEN);
		}
		if (!scanning)
			return;
		const uint8_t *ies = f + 36;
		uint32_t n = wholeElements(ies, len - 36, kMaxIes);
		WiFiScanResult r;
		bzero(&r, sizeof r);
		memcpy(r.bssid, f + 16, 6);
		memcpy(&r.tsf, f + 24, 8);
		r.beaconInterval = le16(f + 32);
		r.capability = le16(f + 34);
		r.channel = (uint8_t)channel;
		r.rssi = (int8_t)rssi;
		r.noise = -95;
		for (uint32_t i = 0; i + 2 <= n && i + 2 + ies[i + 1] <= n; i += 2 + ies[i + 1]) {
			if (ies[i] == 0 && ies[i + 1] <= kWiFiMaxSSID) {
				memcpy(r.ssid, ies + i + 2, ies[i + 1]);
				r.ssidLen = ies[i + 1];
			} else if (ies[i] == 3 && ies[i + 1] == 1) {
				r.channel = ies[i + 2];     /* (heard on a neighbouring channel) */
			}
		}
		if (r.channel == 0)
			return;                             /* 6 GHz: not joined, so not shown */
		r.band = r.channel <= 14 ? kWiFiBand2GHz : kWiFiBand5GHz;
		r.security = parseSecurity(ies, n, r.capability);
		int slot = slotFor(r);
		if (slot < 0) {
			client->wifiScanResult((r.ies = ies, r.iesLen = (uint16_t)n, r));
			return;
		}
		Bss &b = bss[slot];
		b.valid = false;
		__sync_synchronize();
		b.r = r;
		b.r.iesLen = (uint16_t)n;
		memcpy(b.ies, ies, n);
		b.r.ies = b.ies;
		b.seenAt = nowMs();
		__sync_synchronize();
		b.valid = true;
		client->wifiScanResult(b.r);
		return;
	}
	if (pmf.on && linkState != kLinkDown && (sub == 0xc0 || sub == 0xa0 || sub == 0xd0) &&
	    (!memcmp(f + 10, cur.r.bssid, 6) || !memcmp(f + 16, cur.r.bssid, 6)) && !believed(f, len))
		return;
	if (memcmp(f + 16, cur.r.bssid, 6) || linkState == kLinkDown)
		return;
	if (sub == 0xb0 || sub == 0x10 || sub == 0x30) {   /* authentication, (re)association response */
		if (memcmp(f + 4, mac, 6))
			return;
		IOLockLock(evLock);
		if (sub == 0xb0 && w3.heard(f + 24, len - 24)) {        /* WPA3: several frames, and which of them counts sae.c says */
			events |= EV_AUTH;
			IOLockWakeup(evLock, &events, false);
			IOLockUnlock(evLock);
			return;
		}
		mgmtLen = len < sizeof mgmtFrame ? len : (uint32_t)sizeof mgmtFrame;
		memcpy(mgmtFrame, f, mgmtLen);
		events |= sub == 0xb0 ? EV_AUTH : EV_ASSOC;
		if (sub != 0xb0 && len >= 28 && le16(f + 26) == 0)
			assocDone = true;                       /* status 0: message 1 of the 4-way handshake follows */
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
	} else if ((sub == 0xc0 || sub == 0xa0) &&         /* deauthentication, disassociation: for us, or for all */
	    (!memcmp(f + 4, mac, 6) || (f[4] & 1))) {
		deauthReason = len >= 26 ? le16(f + 24) : 0;
		LOG("%s by the AP, reason %u", sub == 0xc0 ? "deauthenticated" : "disassociated", deauthReason);
		post(EV_DEAUTH);
	} else if (sub == 0xd0 && len >= 26 && !memcmp(f + 10, cur.r.bssid, 6)) {
		/* action frames that announce a channel switch: spectrum management (its elements follow), and the public one
		 * without (mode, operating class, channel, count) */
		if (f[24] == 0 && f[25] == 4) {
			apSays(f + 26, len - 26, cur.r.capability);
		} else if (f[24] == 4 && f[25] == 4 && len >= 30) {
			uint8_t e[6] = { 60, 4, f[26], f[27], f[28], f[29] };
			apSays(e, sizeof e, cur.r.capability);
		}
	}
}

/* Where a network goes in the list. In a full one (a crowded building) an entry not heard for half a minute makes room, or
 * the weakest; but never the network we are with, nor the one asked for by name, or it could not be joined. -1: this one is
 * the weakest. */
int QwxBackend::slotFor(const WiFiScanResult &r) const
{
	int slot = -1, least = 1000;
	uint64_t now = nowMs();
	auto kept = [&](const WiFiScanResult &x) {
		return (wanted.ssidLen && x.ssidLen == wanted.ssidLen && !memcmp(x.ssid, wanted.ssid, x.ssidLen)) ||
		    (linkState != kLinkDown && !memcmp(x.bssid, cur.r.bssid, 6));
	};
	for (int i = 0; i < kMaxScan; i++) {
		if (!bss[i].valid) {
			if (least > -1000) { slot = i; least = -1000; }
			continue;
		}
		if (!memcmp(bss[i].r.bssid, r.bssid, 6))
			return i;
		int worth = kept(bss[i].r) ? 500 : now - bss[i].seenAt > 30000 ? -500 : bss[i].r.rssi;
		if (worth < least) { slot = i; least = worth; }
	}
	return least < (kept(r) ? 400 : r.rssi) || least <= -500 ? slot : -1;
}

/* a beacon, probe response or announcement of the AP we are with: what it wants of its stations may have changed */
void QwxBackend::apSays(const uint8_t *ies, uint32_t len, uint16_t capability)
{
	struct anx_bss_params p;
	if (linkState != kLinkUp)
		return;
	anx_bss_params_parse(&p, ies, len, capability, cur.r.channel);
	uint32_t ev = 0;
	IOLockLock(evLock);
	if (p.csa && p.csaChannel != cur.r.channel) {
		uint64_t at = nowMs() + (uint64_t)p.csaCount * (cur.r.beaconInterval ? cur.r.beaconInterval : 100) * 1024 / 1000 + 5;
		if (!csaAt)
			LOG("the AP goes to channel %u in %u beacons%s", p.csaChannel, p.csaCount, p.csaQuiet ? ", quiet until then" : "");
		csaAt = at;
		csaChannel = p.csaChannel;
		txQuiet = p.csaQuiet;
		ev = EV_BSS;                            /* (the control thread looks at the clock) */
	}
	/* (an announcement alone says nothing of the rest) */
	if (len > 8 && p.hasTim && anx_bss_params_differ(&p, &heard)) {
		heard = p;
		ev = EV_BSS;
	}
	IOLockUnlock(evLock);
	if (ev)
		post(ev);
}

/* A data frame from the AP, decrypted by the chip: 802.11 header + LLC/SNAP -> Ethernet II. IV: the CCMP header as it
 * came over the air, of a frame whose packet number the chip has not checked: a group frame, or one that no reorder
 * queue took */
void QwxBackend::handleData(const uint8_t *f, uint32_t len, uint32_t flags, const uint8_t *iv)
{
	uint8_t *const eth = rxEth;
	uint16_t fc = le16(f);
	bool qos = f[0] & 0x80;
	uint32_t hl = qos ? ((fc & 0x8000) ? 30 : 26) : 24;
	if ((f[0] & 0x0c) != 0x08 || (f[0] & 0x40) || len < hl)
		return;
	/* no fragments, and no A-MSDU the chip has not split (see IwlBackend::handleData) */
	if ((fc & 0x0400) || (le16(f + 22) & 0x000f) || (qos && (f[24] & 0x80))) {
		stats.rxDropped++;
		return;
	}
	bool early = linkState < kLinkKeying;
	if ((fc & 0x0300) != 0x0200 || linkState == kLinkDown || (early && !assocDone))
		return;
	if (memcmp(f + 10, cur.r.bssid, 6) || (!(f[4] & 1) && memcmp(f + 4, mac, 6)))
		return;
	if (joinSeen != joinEpoch) {
		joinSeen = joinEpoch;
		__sync_synchronize();
		memset(rxSeq, 0xff, sizeof rxSeq);              /* (no frame without fragments has this) */
		anx_ccmp_replay_reset(&rxPtk, 0);
		anx_replay_row_anew(&row);
	}
	if (f[4] & 1) {
		/* our own broadcast, which the AP sends on to all its stations */
		if (!memcmp(f + 16, mac, 6))
			return;
	} else {
		/* the same frame again, because our acknowledgement was lost (the chip's reorder queue drops it too) */
		uint16_t &last = rxSeq[qos ? f[24] & 15 : 16], seq = le16(f + 22);
		if ((fc & 0x0800) && seq == last) {
			stats.rxDropped++;
			return;
		}
		last = seq;
	}
	const uint8_t *p = f + hl;
	uint32_t n = len - hl;
	if (flags & kRxiHwDecrypted) {
		/* the chip takes the CCMP header out; should it have left it, the payload starts 8 bytes later */
		if (n >= 16 && memcmp(p, llcSnap, 3) && (p[3] & 0x20) && !memcmp(p + 8, llcSnap, 3)) {
			if (!iv)
				iv = p;
			p += 8;
			n -= 8;
		}
		if (f[4] & 1) {
			if (!iv || !(iv[3] & 0x20)) {
				stats.rxErrors++;
				return;
			}
			unsigned k = iv[3] >> 6;
			uint32_t epoch = gtkEpoch[k];
			if (gtkSeen[k] != epoch) {
				__sync_synchronize();
				anx_ccmp_replay_reset(&rxGtk[k], gtkStart[k]);
				gtkSeen[k] = epoch;
			}
			if (!numberFresh(&rxGtk[k], true, anx_ccmp_replay_counter(f, len), anx_ccmp_hdr_pn(iv))) {
				stats.rxDropped++;
				return;
			}
		} else if (iv && (iv[3] >> 6 || !numberFresh(&rxPtk, false, anx_ccmp_replay_counter(f, len), anx_ccmp_hdr_pn(iv)))) {
			/* (under a group key, which everybody on the network has, or a replay; qwx_rxkey.h for the usual frames) */
			stats.rxDropped++;
			return;
		}
	} else if (keysSet) {
		/* the port is protected: only EAPOL may come in clear */
		if (n < 8 || p[6] != 0x88 || p[7] != 0x8e) {
			stats.rxDropped++;
			return;
		}
	}
	if (n < 8 || memcmp(p, llcSnap, 3) || 14 + n - 8 > sizeof rxEth)
		return;
	uint32_t payload = n - 8;
	bool eapol = p[6] == 0x88 && p[7] == 0x8e;
	if (early && !eapol)
		return;
	memcpy(eth, f + 4, 6);                                  /* DA = addr1 */
	memcpy(eth + 6, f + 16, 6);                             /* SA = addr3 */
	memcpy(eth + 12, p + 6, 2);
	memcpy(eth + 14, p + 8, payload);
	if (eapol && externalSupplicant && early) {
		/* the front end's supplicant starts on kLinkKeying: hand this over right after that (doJoin) */
		IOLockLock(evLock);
		earlyEapolLen = 14 + payload <= sizeof earlyEapol ? 14 + payload : 0;
		if (earlyEapolLen)
			memcpy(earlyEapol, eth, earlyEapolLen);
		IOLockUnlock(evLock);
		return;
	}
	if (eapol && !externalSupplicant) {
		IOLockLock(evLock);
		eapolLen = payload < sizeof eapolFrame ? payload : (uint32_t)sizeof eapolFrame;
		memcpy(eapolFrame, eth + 14, eapolLen);
		events |= EV_EAPOL;
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
		return;
	}
	if (linkState != kLinkUp && !eapol)
		return;
	stats.rxPackets++;
	(f[4] & 1 ? rxAll : rxOurs)++;
	stats.rxBytes += 14 + payload;
	client->wifiRxPacket(eth, 14 + payload);
}

/* ---- sending -------------------------------------------------------------------------------------------- */

/* a management frame to the AP */
int QwxBackend::sendMgmt(uint16_t fc, const uint8_t *body, uint32_t len)
{
	uint8_t f[512 + ANX_CCMP_MORE];
	if (24 + len > 512)
		return kWiFiErrInval;
	wle16(f, fc);
	wle16(f + 2, 0);
	memcpy(f + 4, cur.r.bssid, 6);
	memcpy(f + 10, mac, 6);
	memcpy(f + 16, cur.r.bssid, 6);
	wle16(f + 22, (uint16_t)((mgmtSeq++ & 0xfff) << 4));
	memcpy(f + 24, body, len);
	len += 24;
	/* a protected one: the CCMP header is ours, the card encrypts what follows and fills in the MIC */
	uint64_t pn = 0;
	if (anx_pmf_is_robust(f, len)) {
		IOLockLock(evLock);
		if (pmf.on && pmf.keyed)
			pn = ++mgmtTxPn;
		IOLockUnlock(evLock);
	}
	if (pn) {
		const uint8_t h[ANX_CCMP_HDR] = { (uint8_t)pn, (uint8_t)(pn >> 8), 0, 0x20 /* key 0 */, (uint8_t)(pn >> 16), (uint8_t)(pn >> 24),
		    (uint8_t)(pn >> 32), (uint8_t)(pn >> 40) };
		memmove(f + 24 + ANX_CCMP_HDR, f + 24, len - 24);
		memcpy(f + 24, h, sizeof h);
		bzero(f + len + ANX_CCMP_HDR, ANX_CCMP_MIC);
		f[1] |= 0x40;
		len += ANX_CCMP_MORE;
	}
	lock();
	int r = qwx_card_tx_mgmt(card, f, len);
	unlock();
	return wifiErr(r);
}

int QwxBackend::sendAssoc(const WiFiJoinParams &p)
{
	uint8_t body[400];
	uint32_t o = 0;
	uint16_t cap = (uint16_t)(0x0001 | (cur.r.capability & 0x0420) | ((p.security != kWiFiSecOpen) ? 0x0010 : 0));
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
	if (!openNet && !externalSupplicant) {
		memcpy(body + o, wpa.ie, (size_t)wpa.ie_len); o += (uint32_t)wpa.ie_len;
	}
	if (p.extraIEs && p.extraIEsLen && o + p.extraIEsLen <= sizeof body) {
		memcpy(body + o, p.extraIEs, p.extraIEsLen); o += p.extraIEsLen;
	}
	return sendMgmt(0x0000, body, o);
}

/* TYPEANDPAYLOAD: the ethertype and what follows it. The chip encrypts by itself once the pairwise key is in */
int QwxBackend::sendData(const uint8_t *da, const uint8_t *typeAndPayload, size_t len)
{
	uint8_t hdr[24 + 6];
	/* data, ToDS; "protected" once the pairwise key is in, as Linux marks it. Its fourth message of the first key
	 * agreement leaves before that */
	wle16(hdr, keysSet ? 0x4108 : 0x0108);
	wle16(hdr + 2, 0);
	memcpy(hdr + 4, cur.r.bssid, 6);        /* RA = the AP */
	memcpy(hdr + 10, mac, 6);               /* TA = us (the frame's source must be us) */
	memcpy(hdr + 16, da, 6);                /* DA */
	wle16(hdr + 22, 0);
	memcpy(hdr + 24, llcSnap, 6);
	lock();
	int r = qwx_card_tx_data(card, hdr, sizeof hdr, typeAndPayload, len);
	if (r == ENOSPC)
		txFull = true;                  /* qwx_glue_tx_done() clears it and the client hears of it */
	unlock();
	return wifiErr(r);
}

int QwxBackend::tx(const void *frame, size_t len)
{
	const uint8_t *eth = (const uint8_t *)frame;
	if (len < 14 || len > 1600)
		return kWiFiErrInval;
	bool eapol = eth[12] == 0x88 && eth[13] == 0x8e;
	if (!up || (linkState != kLinkUp && !(eapol && linkState == kLinkKeying)))
		return kWiFiErrNotUp;
	if (txQuiet) {
		lock();
		txFull = true;                  /* channelSwitch() takes it back */
		unlock();
		return kWiFiErrBusy;
	}
	int r = sendData(eth, eth + 12, len - 12);
	if (r == kWiFiOK) {
		stats.txPackets++;
		stats.txBytes += len;
	} else if (r != kWiFiErrBusy) {
		stats.txErrors++;
	}
	return r;
}

int QwxBackend::sendEapol(const uint8_t *eapol, size_t len)
{
	uint8_t b[2 + 512];
	if (len > 512)
		return kWiFiErrInval;
	b[0] = 0x88; b[1] = 0x8e;
	memcpy(b + 2, eapol, len);
	return sendData(cur.r.bssid, b, 2 + len);
}

/* ---- power ----------------------------------------------------------------------------------------------- */

int QwxBackend::powerOn()
{
	return gate.run(asleep, slept, [this] { return back.start(pci, [this] { return start(); }); }, [this] { stopCard(); });
}

int QwxBackend::start()
{
	if (up)
		return kWiFiOK;
	if (!card)
		return kWiFiErrIO;
	IOLockLock(evLock);
	events = 0;
	req = REQ_NONE;
	dropSecret();
	IOLockUnlock(evLock);
	anaStormOver(&storm, pci, irq);
	lock();
	pollAt = nowMs() + 5;
	poller->setTimeoutMS(5);
	uint64_t t0 = nowMs();
	int r = qwx_card_up(card, userMacSet ? userMac : nullptr);
	if (!r && qwx_card_is_dead(card)) {     /* it failed after its last answer: ctlLoop() drops that news while the card is not up */
		LOG("the firmware failed while it was being started");
		qwx_card_down(card);
		r = EIO;
	}
	if (!r) {
		memcpy(permMac, qwx_card_mac(card), 6);
		memcpy(mac, userMacSet ? userMac : permMac, 6);
		macDirty = false;
		fiveGHz = qwx_card_has_5ghz(card);
		snprintf(fwName, sizeof fwName, "%s 0x%08x", qwx_card_name(card), qwx_card_fwver(card));
		txFull = txSpace = false;
		up = true;                      /* before the lock goes: the next interrupt may bring the news that it failed */
	}
	unlock();
	if (r) {
		anaPCIQuiet(pci);
		LOG("the Qualcomm card did not start (%d)", r);
		showNotes(pci);
		return r == EWOULDBLOCK ? kWiFiErrTimeout : kWiFiErrIO;
	}
	LOG("%s up in %llu ms, %s: %u interrupts, %u times work found by polling", fwName, nowMs() - t0,
	    irq ? "MSI" : "no MSI", irqs, pollFinds);
	return kWiFiOK;
}

void QwxBackend::powerOff()
{
	gate.off(asleep, [this] { stopCard(); }, [] {});
}

void QwxBackend::stopCard()
{
	if (!up)
		return;
	/* no new work for the control thread; let a scan or join in progress finish against a live device */
	up = false;
	__sync_synchronize();
	if (scanning) {
		lock();
		qwx_card_scan_abort(card);
		unlock();
	}
	for (int i = 0; i < 1500 && ctlBusy; i++)
		IOSleep(10);
	if (ctlBusy)
		LOG("power off: the control thread is still busy");
	if (linkState != kLinkDown)
		doDisconnect(3 /* leaving */, true);
	lock();
	qwx_card_down(card);
	unlock();
	anaPCIQuiet(pci);
	poller->cancelTimeout();
	LOG("off: %u interrupts, %u times work found by polling", irqs, pollFinds);
	scanning = keysSet = false;
}

void QwxBackend::getCapabilities(WiFiCapabilities *c) const
{
	bzero(c, sizeof *c);
	memcpy(c->mac, mac, 6);
	c->bands = (uint8_t)((1 << kWiFiBand2GHz) | (fiveGHz ? 1 << kWiFiBand5GHz : 0));
	c->securities = kWiFiSecOpen | kWiFiSecWPA2PSK | (w3.saeCan ? kWiFiSecWPA3SAE : 0);
	c->flags = kCapHardwareCrypto | kCapInternalSupplicant | kCapExternalSupplicant | (w3.pmfCan ? kCapProtectedMgmt : 0);
	c->maxScanSSIDs = 1;
	strlcpy(c->chip, pci->configRead16(kIOPCIConfigDeviceID) == 0x1101 ? "Qualcomm QCA6390 Wi-Fi 6" :
	    "Qualcomm WCN6855 Wi-Fi 6E", sizeof c->chip);
	strlcpy(c->firmware, fwName, sizeof c->firmware);
}

/* a changed station address needs a new virtual interface in the firmware, and qwx makes that at start only */
int QwxBackend::restartIfNeeded()
{
	if (!macDirty)
		return 0;
	LOG("restarting the firmware with the new station address");
	lock();
	qwx_card_down(card);
	int r = qwx_card_up(card, userMacSet ? userMac : nullptr);
	unlock();
	if (r)
		post(EV_FW_ERROR);
	else
		macDirty = false;
	return wifiErr(r);
}

/* ---- scan, join, leave (the control thread) -------------------------------------------------------------- */

/* one band at a time: the probe requests' rates are the band's */
int QwxBackend::doScan(const WiFiScanRequest &q)
{
	int r = restartIfNeeded();
	if (r)
		return r;
	scanStop = false;
	if (q.ssidLen)
		wanted = q;
	uint64_t from = nowMs();
	for (int band = 0; band < 2 && r == kWiFiOK && up && !scanStop; band++) {
		uint8_t chans[kWiFiMaxScanChannels];
		int n = 0;
		lock();
		if (q.nChannels) {
			for (int i = 0; i < q.nChannels && i < kWiFiMaxScanChannels; i++)
				if ((q.channels[i] > 14) == band && qwx_card_channel_ok(card, q.channels[i]))
					chans[n++] = q.channels[i];
		} else {
			for (int c = band ? 15 : 1; c <= (band ? 177 : 14) && n < kWiFiMaxScanChannels; c++)
				if (qwx_card_channel_ok(card, (uint8_t)c))
					chans[n++] = (uint8_t)c;
		}
		unlock();
		if (n)                                  /* (none: only channels that are not allowed here) */
			r = scanBand(q, chans, n);
	}
	if (scansShown < 12) {                          /* (for a tester's report: only the numbers) */
		int n[2] = {}, best[2] = { -128, -128 };
		for (int i = 0; i < kMaxScan; i++)
			if (bss[i].valid && bss[i].seenAt >= from) {
				int b = bss[i].r.band == kWiFiBand5GHz;
				n[b]++;
				if (bss[i].r.rssi > best[b])
					best[b] = bss[i].r.rssi;
			}
		scansShown++;
		LOG("scan (%d): %d networks on 2.4 GHz, strongest %d dBm, %d on 5 GHz, strongest %d dBm", r, n[0], best[0], n[1], best[1]);
	}
	return r;
}

/* The end of a scan. The access point's key messages are answered by this thread, and it gives up after some three seconds, sooner than
 * a scan of all channels ends: so a key message ends the scan (what was found counts), and the control loop answers it */
uint32_t QwxBackend::waitScan(uint32_t mask, uint32_t ms)
{
	bool keys = linkState == kLinkUp && keysSet && !externalSupplicant;
	const uint64_t end = nowMs() + ms;
	uint32_t got;
	for (;;) {
		const uint64_t now = nowMs();
		got = waitEvents(mask | EV_SA | (keys ? EV_EAPOL : 0), now < end ? (uint32_t)(end - now) : 0);
		if (!(got & EV_SA))
			break;
		saWork(true);                   /* its question whether we live has no time for the end of a scan */
		if ((got &= ~EV_SA))
			break;
	}
	if (!(got & EV_EAPOL))
		return got;
	if (!(got & mask)) {
		LOG("a key message from the access point: the scan ends early");
		abortScan();
		got |= waitEvents(mask, 1000);
	}
	post(EV_EAPOL);
	return got & mask;
}

int QwxBackend::scanBand(const WiFiScanRequest &q, const uint8_t *chans, int n)
{
	int r;
	clearEvents(EV_SCAN_DONE);
	scanning = true;
	lock();
	r = qwx_card_scan(card, q.ssid, q.ssidLen, chans, n, q.passive);
	unlock();
	if (r) {
		scanning = false;
		LOG("scan refused (%d)", r);
		return wifiErr(r);
	}
	uint32_t got = waitScan(EV_SCAN_DONE | EV_FW_ERROR | EV_QUIT, kScanMs);
	if (got & (EV_FW_ERROR | EV_QUIT))
		post(got & (EV_FW_ERROR | EV_QUIT));
	if (!(got & EV_SCAN_DONE)) {
		lock();
		qwx_card_scan_abort(card);
		unlock();
	}
	scanning = false;
	return got & EV_SCAN_DONE ? kWiFiOK : got ? kWiFiErrIO : kWiFiErrTimeout;
}

const Bss *QwxBackend::findBss(const WiFiJoinParams &p)
{
	const Bss *best = nullptr;
	for (const Bss &b : bss) {
		if (!b.valid || b.r.ssidLen != p.ssidLen || memcmp(b.r.ssid, p.ssid, p.ssidLen))
			continue;
		if (nowMs() - b.seenAt > kBssMaxAgeMs)
			continue;
		if (memcmp(p.bssid, zeroMac, 6) && memcmp(p.bssid, b.r.bssid, 6))
			continue;
		if (!best || b.r.rssi > best->r.rssi)
			best = &b;
	}
	return best;
}

void QwxBackend::setLink(uint32_t state, int reason)
{
	if (linkState == state)
		return;
	linkState = state;
	if (state == kLinkDown) {
		anxWipe(&wpa, sizeof wpa);      /* the network's key is not kept: a join brings its own */
		IOLockLock(evLock);
		anx_pmf_start(&pmf, zeroMac, zeroMac, 0);
		bzero(&sa, sizeof sa);
		IOLockUnlock(evLock);
	}
	if (state == kLinkKeying)
		keyingSince = nowMs();
	if (state == kLinkUp) {
		qwx_card_counts(card, nullptr, 1);
		statsUp = stats;
		rxOurs = rxAll = told = 0;
		upSince = nowMs();
	}
	txGateFor(state, openNet, keysSet);
	if (!w3.hold(state, reason))
		client->wifiLinkChanged(state, reason);
}

/* Twice after a join, what became of the frames: "it joins and then nothing works" has many causes that look the same
 * from outside. Numbers only, nothing about the network or who sent what */
void QwxBackend::sayCounts()
{
	static const uint32_t at[] = { 20000, 90000 };
	if (linkState != kLinkUp || told >= sizeof at / sizeof at[0] || nowMs() - upSince < at[told])
		return;
	struct qwx_counts c;
	qwx_card_counts(card, &c, 0);
	uint32_t lost = 0;
	for (unsigned i = 1; i < 8; i++)
		lost += c.tx[i];
	LOG("%u s after the join: sent %u, acknowledged %u, not acknowledged %u (%u/%u/%u/%u), firmware says %u good %u bad",
	    (unsigned)(at[told] / 1000), c.given, c.tx[0], lost, c.tx[1], c.tx[2], c.tx[3], c.tx[4] + c.tx[5] + c.tx[6] + c.tx[7],
	    c.fw_ok, c.fw_bad);
	LOG("received to us %u, to all %u, refused here %u, without a number %u, marked bad %u", rxOurs, rxAll,
	    (unsigned)(stats.rxDropped - statsUp.rxDropped), (unsigned)(stats.rxErrors - statsUp.rxErrors), c.reo_bad);
	for (unsigned i = 0; i < 16; i++) {
		if (c.reo_err[i])
			LOG("refused by the reorder unit, code %u: %u", i, c.reo_err[i]);
		if (c.dma_err[i])
			LOG("refused by the receiver, code %u: %u", i, c.dma_err[i]);
	}
	told++;
}

int QwxBackend::installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc)
{
	if (len != 16 || idx > 3)
		return kWiFiErrInval;
	/* the key in use, handed over again (a repeated message 3 and a supplicant that falls for it): installing it would
	 * start the packet numbers over, so it stays as it is */
	KeyInUse &have = inUse[pairwise ? 4 : idx];
	if (have.set && !memcmp(have.key, key, 16))
		return kWiFiOK;
	if (pairwise) {
		joinEpoch++;
	} else {
		gtkStart[idx] = rsc ? anx_ccmp_pn_le(rsc) : 0;
		__sync_synchronize();
		gtkEpoch[idx]++;
	}
	lock();
	int r = qwx_card_key(card, pairwise, idx, key, (uint8_t)len);
	unlock();
	if (r) {
		LOG("%s key %u not installed (%d)", pairwise ? "pairwise" : "group", idx, r);
		return kWiFiErrIO;
	}
	memcpy(have.key, key, 16);
	have.set = true;
	if (pairwise) {
		/* from here on farewells and action frames go out protected, and unprotected ones are not believed. (Our own numbers go on
		 * counting: no key ever sees one twice) */
		IOLockLock(evLock);
		anx_pmf_keyed(&pmf);
		mgmtRxPn = 0;
		IOLockUnlock(evLock);
	}
	return kWiFiOK;
}

/* a leave, another join or the end of the driver came while we ask */
bool QwxBackend::joinCancelled()
{
	IOLockLock(evLock);
	bool r = req == REQ_JOIN || req == REQ_DISCONNECT;
	IOLockUnlock(evLock);
	return r || !up;
}

int QwxBackend::doJoin(const WiFiJoinParams &p)
{
	struct {
		QwxBackend *b;
		const WiFiJoinParams &p;
		int once() { return b->joinOnce(p); }
		bool over()
		{
			IOLockLock(b->evLock);
			const bool ends = b->events & (EV_FW_ERROR | EV_QUIT);
			IOLockUnlock(b->evLock);
			return ends || b->joinCancelled();
		}
		void say(int reason) { b->client->wifiLinkChanged(kLinkDown, reason); }
		void keep()             /* its beacon was heard a moment ago: no new search */
		{
			for (auto &x : b->bss)
				if (x.r.ssidLen == p.ssidLen && !memcmp(x.r.bssid, b->cur.r.bssid, 6)) {
					x.seenAt = nowMs();
					x.valid = true;
				}
		}
	} io = { this, p };
	return w3.join(p, io);
}

int QwxBackend::joinOnce(const WiFiJoinParams &p)
{
	if (linkState != kLinkDown)
		doDisconnect(3 /* leaving */, true);
	if (!w3.takes(p))
		return kWiFiErrUnsupported;
	int r = restartIfNeeded();
	if (r)
		return r;
	const Bss *b = findBss(p);
	if (!b) {
		WiFiScanRequest q;
		bzero(&q, sizeof q);
		memcpy(q.ssid, p.ssid, p.ssidLen);
		q.ssidLen = p.ssidLen;
		if (p.channel) { q.nChannels = 1; q.channels[0] = p.channel; }
		client->wifiScanDone(doScan(q));
		b = findBss(p);
	}
	if (!b) {
		LOG("join: the network was not found");     /* (no names or addresses in the log: it goes into bug reports) */
		return kWiFiErrNotFound;
	}
	if ((r = w3.choose(p, b->ies, b->r.iesLen)))
		return r;
	cur = *b;
	externalSupplicant = (p.flags & kJoinExternalSupplicant) != 0;
	openNet = p.security == kWiFiSecOpen;
	keysSet = false;
	if (!openNet && !externalSupplicant) {
		memcpy(wpa.spa, mac, 6);
		if ((r = w3.prepare(&wpa, p, cur.r, cur.ies)))
			return r;
	}
	LOG("joining on channel %u, %d dBm (%s)", cur.r.channel, cur.r.rssi, w3.name(openNet));

	/* what the firmware wants to know of the AP: its legacy rates come from its two rates elements */
	struct qwx_join j;
	bzero(&j, sizeof j);
	memcpy(j.bssid, cur.r.bssid, 6);
	j.channel = cur.r.channel;
	j.beacon_interval = cur.r.beaconInterval;
	j.capinfo = cur.r.capability;
	j.rsn = p.security != kWiFiSecOpen;
	j.pmf = w3.protect;
	for (uint32_t i = 0; i + 2 <= cur.r.iesLen && i + 2 + cur.ies[i + 1] <= cur.r.iesLen; i += 2 + cur.ies[i + 1])
		if (cur.ies[i] == 1 || cur.ies[i] == 50)
			for (uint32_t k = 0; k < cur.ies[i + 1] && j.nrates < sizeof j.rates; k++) {
				uint8_t v = cur.ies[i + 2 + k] & 0x7f;
				/* (a membership selector, 122-127, is no rate) */
				if (v <= 108)
					j.rates[j.nrates++] = cur.ies[i + 2 + k];
			}
	struct anx_bss_params says;
	anx_bss_params_parse(&says, cur.ies, cur.r.iesLen, cur.r.capability, cur.r.channel);
	j.bss = bssWants(says);
	cur.r.ies = nullptr;

	assocDone = false;
	joinEpoch++;
	bzero(inUse, sizeof inUse);
	IOLockLock(evLock);
	events &= ~(EV_AUTH | EV_ASSOC | EV_EAPOL | EV_DEAUTH | EV_BEACON_MISS | EV_NUMBERS | EV_SA);
	earlyEapolLen = 0;
	w3.listen(w3.wpa3);
	anx_pmf_start(&pmf, mac, cur.r.bssid, w3.protect);
	mgmtTxPn = 0;
	bzero(&sa, sizeof sa);
	heard = says;
	csaAt = 0;
	IOLockUnlock(evLock);
	txQuiet = false;
	setLink(kLinkAssociating, 0);

	lock();
	qwx_card_reg_update(card);
	r = qwx_card_auth(card, &j);
	unlock();
	if (r) {
		LOG("join: the firmware refused the channel or the peer (%d)", r);
		doDisconnect(1, false);
		return wifiErr(r);
	}

	bool ok = false;
	if (w3.wpa3) {
		struct {
			QwxBackend *b;
			bool cancelled() { return b->joinCancelled(); }
			int send(const uint8_t *f, uint32_t n) { return b->sendMgmt(0x00b0, f, n); }
			Wpa3Join::Woken wait(uint32_t ms)
			{
				uint32_t e = b->waitEvents(EV_AUTH | EV_DEAUTH | EV_FW_ERROR | EV_QUIT, ms);
				if (e & (EV_FW_ERROR | EV_QUIT))
					b->post(e & (EV_FW_ERROR | EV_QUIT));   /* the control loop's */
				return e & (EV_FW_ERROR | EV_QUIT) ? Wpa3Join::kEnd : e & EV_DEAUTH ? Wpa3Join::kBye :
				    e & EV_AUTH ? Wpa3Join::kHeard : Wpa3Join::kNothing;
			}
		} io = { this };
		r = w3.authenticate(evLock, &wpa, io);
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
		static const uint8_t open[6] = { 0, 0, 1, 0, 0, 0 };    /* algorithm 0, transaction 1, status 0 */
		sendMgmt(0x00b0, open, sizeof open);
		if (waitEvents(EV_AUTH, kJoinAnswerMs) & EV_AUTH) {
			IOLockLock(evLock);
			uint16_t alg = mgmtLen >= 30 ? le16(mgmtFrame + 24) : 0xffff;
			uint16_t trans = mgmtLen >= 30 ? le16(mgmtFrame + 26) : 0;
			uint16_t st = mgmtLen >= 30 ? le16(mgmtFrame + 28) : 0xffff;
			IOLockUnlock(evLock);
			w3.answered = true;
			if (alg != 0 || trans != 2 || st != 0) {
				LOG("authentication refused (algorithm %u, status %u)", alg, st);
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
		LOG("authentication timed out");
		forgetBss(cur.r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	LOG("authenticated");
	lock();
	r = qwx_card_assoc(card);
	unlock();
	if (r) {
		doDisconnect(1, false);
		return wifiErr(r);
	}
	ok = false;
	int comebacks = 0;
	for (int attempt = 0; attempt < kJoinTries && !ok && !joinCancelled(); attempt++) {
		sendAssoc(p);
		if (waitEvents(EV_ASSOC, kJoinAnswerMs) & EV_ASSOC) {
			IOLockLock(evLock);
			uint16_t st = mgmtLen >= 30 ? le16(mgmtFrame + 26) : 0xffff;
			aid = mgmtLen >= 30 ? (le16(mgmtFrame + 28) & 0x3fff) : 0;
			uint32_t later = st == 30 && w3.protect && comebacks < 2 ? anx_pmf_comeback_ms(mgmtFrame + 30, mgmtLen - 30) : 0;
			IOLockUnlock(evLock);
			if (later) {
				/* it still has us from before (we slept, or went without a word) and asks that station first whether it
				 * lives; when no answer comes it takes us */
				if (later > 2000)
					later = 2000;
				LOG("the access point still holds our last association: again in %u ms", later);
				comebacks++;
				attempt = -1;
				if (waitEvents(EV_QUIT, later) & EV_QUIT)
					post(EV_QUIT);
				clearEvents(EV_ASSOC);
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
	assocDone = true;
	lock();
	r = qwx_card_run(card, aid);
	unlock();
	if (r) {
		LOG("join: the firmware did not take the association (%d)", r);
		doDisconnect(1, true);
		return wifiErr(r);
	}
	if (p.security == kWiFiSecOpen) {
		setLink(kLinkUp, 0);
		LOG("link up (open network), %u interrupts", irqs);
		return kWiFiOK;
	}
	setLink(kLinkKeying, 0);
	if (externalSupplicant) {
		/* the front end runs the handshake and calls setKey(); message 1 may be here already */
		uint8_t first[sizeof earlyEapol];
		IOLockLock(evLock);
		uint32_t n = earlyEapolLen;
		if (n)
			memcpy(first, earlyEapol, n);
		earlyEapolLen = 0;
		IOLockUnlock(evLock);
		if (n) {
			stats.rxPackets++;
			stats.rxBytes += n;
			client->wifiRxPacket(first, n);
		}
		return kWiFiOK;
	}

	/* the 4-way handshake */
	/* (as long as wpa_supplicant gives it: an AP says each of its messages again for three seconds or more) */
	uint64_t deadline = nowMs() + kKeyingMs;
	while (nowMs() < deadline && !wpa.done) {
		uint32_t got = waitEvents(EV_EAPOL | EV_DEAUTH | EV_FW_ERROR | EV_QUIT, 500);
		if (got & (EV_FW_ERROR | EV_QUIT)) {
			post(got & (EV_FW_ERROR | EV_QUIT));
			doDisconnect(1, false);
			return kWiFiErrIO;
		}
		if (!up) {      /* sleep: it waits for this join, and not the ten seconds an access point may be silent */
			doDisconnect(1, false);
			return kWiFiErrNotUp;
		}
		if (got & EV_DEAUTH) {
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
			sendEapol(out, outLen);
		/* (installing the pairwise key waits until message 4 has left) */
		if (((ev & ANX_WPA_EV_INSTALL_PTK) && installKey(true, 0, anx_wpa_tk(&wpa), 16, nullptr)) ||
		    ((ev & ANX_WPA_EV_INSTALL_GTK) &&
		    installKey(false, (uint8_t)wpa.gtk_idx, wpa.gtk, (uint32_t)wpa.gtk_len, wpa.gtk_rsc))) {
			doDisconnect(1, true);
			return kWiFiErrIO;
		}
		if (ev & ANX_WPA_EV_INSTALL_IGTK)
			installIgtk();
	}
	if (!wpa.done) {
		LOG("4-way handshake timed out");
		doDisconnect(15, true);
		return kWiFiErrTimeout;
	}
	keysSet = true;
	setLink(kLinkUp, 0);
	LOG("link up (%s, CCMP keys in the firmware%s), %u interrupts", w3.wpa3 ? "WPA3" : "WPA2-PSK",
	    w3.protect ? ", protected management frames" : "", irqs);
	return kWiFiOK;
}

/* the key for the access point's management frames to all, which came with its group key: the card isn't told, the check is ours. Without
 * a right one none of them is believed */
void QwxBackend::installIgtk()
{
	IOLockLock(evLock);
	int r = anx_pmf_set_igtk(&pmf, (unsigned)wpa.igtk_id, wpa.igtk_ipn, wpa.igtk, ANX_IGTK_LEN);
	IOLockUnlock(evLock);
	LOG("key %d for the access point's management frames: %s", wpa.igtk_id, r < 0 ? "not usable" : r ? "installed" : "in use already");
}

int QwxBackend::setKey(const WiFiKey &k)
{
	if (!up || linkState < kLinkKeying)
		return kWiFiErrNotUp;
	if (k.cipher != kCipherCCMP)
		return kWiFiErrUnsupported;
	if (k.pairwise && linkState == kLinkUp) {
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

/* The card has sent, or given up on, every frame it was given: every one was reported. The end of the wait is a third of a
 * second without a report, or MS in all */
bool QwxBackend::txDrained(uint32_t ms)
{
	uint64_t start = nowMs(), moved = start;
	for (int was = -1;;) {
		lock();
		int n = qwx_card_tx_waiting(card);
		bool doubt = qwx_card_tx_doubt(card, true);
		unlock();
		if (!n)
			return !doubt;
		uint64_t now = nowMs();
		if (n != was)
			moved = now;
		was = n;
		if (now - moved >= 300 || now - start >= ms)
			return false;
		uint64_t stood = napMs();
		start += stood;
		moved += stood;
	}
}

/* The card is told to throw away what it still has. Its firmware doesn't say when it has done so, but it takes commands in
 * their order, so the queue is empty before the next key comes or goes. The frames are reported as thrown away; one whose
 * report was lost never is. It is given up when a frame without data, sent after the command, was reported and then for a
 * tenth of a second nothing. That frame's report can get lost as well: then both once more, three times in all. Without that
 * proof this says no */
bool QwxBackend::txEmpty()
{
	for (int i = 0; i < 3; i++)
		if (txFlush())
			return true;
	return false;
}

bool QwxBackend::txFlush()
{
	lock();
	int r = qwx_card_tx_flush(card);
	unlock();
	if (r)
		return false;
	bool sent = false;
	uint32_t mark = 0;
	uint64_t start = nowMs(), moved = start, stood = 0;
	for (int was = -1; start + stood + 600 > nowMs(); stood += napMs()) {
		uint64_t now = nowMs() - stood;         /* (without the time the machine stood still) */
		lock();
		int all = qwx_card_tx_waiting(card), old = qwx_card_tx_before(card, mark);
		if (all != was)
			moved = now;
		was = all;
		if (!sent && now - start >= 10) {       /* (a full ring has room only now) */
			mark = qwx_card_tx_mark(card);
			sent = !qwx_card_tx_null(card);
			was = -1;
		} else if (sent && all == old && now - moved >= 100) {
			int lost = qwx_card_tx_take_back(card, mark, ~0ull);
			qwx_card_tx_doubt(card, false);
			unlock();
			if (lost)
				LOG("%d sent frames were never reported done", lost);
			return true;
		} else if (now - moved >= 200) {
			unlock();
			return false;                   /* nothing comes any more */
		}
		unlock();
	}
	return false;
}

/* a new pairwise key while the link is up: no frame is sent while a key is changed. On an error the gate stays shut and
 * the caller leaves */
int QwxBackend::changePairwise(const uint8_t *key, uint32_t len)
{
	int r = holdTx() ? installKey(true, 0, key, len, nullptr) : kWiFiErrTimeout;
	LOG("pairwise rekey: %s", r ? "failed, leaving" : "done");
	txOpen(r ? kGateShut : kGateKeyed);
	client->wifiTxSpace();
	return r;
}

void QwxBackend::doDisconnect(uint16_t reason, bool sendDeauth)
{
	assocDone = false;
	txStop(kGateShut, [] { IOSleep(1); });
	if (sendDeauth && linkState != kLinkDown) {
		uint8_t body[2];
		wle16(body, reason);
		sendMgmt(0x00c0, body, 2);
		IOSleep(20);
		/* the card encrypts a protected one when it sends it: that has to be before the key goes */
		for (int i = 0; pmf.on && i < 90; i++) {
			lock();
			int left = qwx_card_mgmt_waiting(card);
			unlock();
			if (!left)
				break;
			napMs();
		}
	}
	/* no frame may outlive the key it is to be sent under: a card that keeps some starts anew, which empties it */
	if (!txDrained(1000) && !txEmpty()) {
		LOG("frames left in the card on leaving");
		if (up)                         /* else powerOff() is about to stop it */
			post(EV_FW_ERROR);
	} else {
		lock();
		qwx_card_leave(card);
		unlock();
	}
	keysSet = txQuiet = false;
	csaAt = 0;
	bzero(inUse, sizeof inUse);
	setLink(kLinkDown, reason);
}

/* The announced channel switch is due: go along when the new channel is one we may use in the same band, else leave,
 * and the front end joins again */
void QwxBackend::channelSwitch()
{
	IOLockLock(evLock);
	uint8_t ch = csaChannel;
	csaAt = 0;
	IOLockUnlock(evLock);
	if (linkState == kLinkUp && ch != cur.r.channel) {
		int r = EINVAL;
		if ((ch <= 14) == (cur.r.channel <= 14)) {
			lock();
			r = qwx_card_switch(card, ch);
			unlock();
		}
		if (r == 0) {
			LOG("followed the AP from channel %u to %u", cur.r.channel, ch);
			cur.r.channel = ch;
			for (auto &b : bss)
				if (b.valid && !memcmp(b.r.bssid, cur.r.bssid, 6))
					b.r.channel = ch;
		} else {
			LOG("the AP goes to channel %u, where we cannot follow (%d): leaving", ch, r);
			forgetBss(cur.r.bssid);
			doDisconnect(4 /* inactivity */, !txQuiet);
		}
	}
	txQuiet = false;
	lock();
	bool space = txFull;
	txFull = false;
	unlock();
	if (space)
		client->wifiTxSpace();
}

/* The firmware has missed the AP's beacons (it does not hand them up while associated): ask the AP, as OpenBSD's and
 * Linux's drivers do, and leave when it does not answer */
void QwxBackend::checkAp()
{
	uint8_t body[2 + kWiFiMaxSSID + 10];
	uint32_t o = 0;
	body[o++] = 0; body[o++] = cur.r.ssidLen;
	memcpy(body + o, cur.r.ssid, cur.r.ssidLen); o += cur.r.ssidLen;
	static const uint8_t rates[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
	memcpy(body + o, rates, sizeof rates); o += sizeof rates;
	clearEvents(EV_AP_SEEN);
	for (int i = 0; i < 3; i++) {
		sendMgmt(0x0040, body, o);
		if (waitEvents(EV_AP_SEEN, 300) & EV_AP_SEEN)
			return;
	}
	LOG("the AP sends no beacons and does not answer: link lost");
	forgetBss(cur.r.bssid);
	doDisconnect(4 /* inactivity */, false);
}

/* EAPOL while the link is up: the AP's group key handshake, or a new 4-way handshake. The answers go out under the
 * pairwise key in place */
void QwxBackend::rekey()
{
	uint8_t in[512], out[256];
	size_t inLen, outLen = 0;
	IOLockLock(evLock);
	inLen = eapolLen;
	memcpy(in, eapolFrame, inLen);
	IOLockUnlock(evLock);
	/* message 1 of a pairwise rekey needs a fresh SNonce (IEEE 802.11 12.7.6.2), a repeat of it the same one */
	if (anx_wpa_wants_snonce(&wpa, in, inLen))
		read_random(wpa.snonce, sizeof wpa.snonce);
	int ev = anx_wpa_input(&wpa, in, inLen, out, &outLen);
	LOG("EAPOL-Key from the AP while up (%zu bytes): events 0x%x", inLen, ev);
	if (ev & ANX_WPA_EV_BAD_IE) {
		LOG("message 3 does not repeat the RSN element of the AP's beacon: leaving");
		doDisconnect(ANX_WPA_REASON_IE_DIFFERS, true);
		return;
	}
	/* message 4 goes out under the old key, behind the frames already queued; held first, so that it finds room */
	if ((ev & ANX_WPA_EV_INSTALL_PTK) && !holdTx()) {
		LOG("pairwise rekey: the card does not let go of its frames, leaving");
		doDisconnect(1, true);
		return;
	}
	if (ev & ANX_WPA_EV_SEND)
		sendEapol(out, outLen);
	if ((ev & ANX_WPA_EV_INSTALL_PTK) && changePairwise(anx_wpa_tk(&wpa), 16)) {
		doDisconnect(1, true);
		return;
	}
	if (ev & ANX_WPA_EV_INSTALL_GTK)
		LOG("group key %d from the AP: %s", wpa.gtk_idx, installKey(false, (uint8_t)wpa.gtk_idx, wpa.gtk,
		    (uint32_t)wpa.gtk_len, wpa.gtk_rsc) ? "not installed" : "installed");
	if (ev & ANX_WPA_EV_INSTALL_IGTK)
		installIgtk();
}

void QwxBackend::ctlLoop()
{
	while (!quitting) {
		uint64_t sw = csaAt, t = nowMs();
		const uint32_t most = pmf.query ? 50 : 1000;
		uint32_t got = waitEvents(EV_REQUEST | EV_DEAUTH | EV_NUMBERS | EV_FW_ERROR | EV_QUIT | EV_EAPOL | EV_BEACON_MISS | EV_REG |
		    EV_BSS | EV_WOKE | EV_SA, !sw || sw > t + most ? most : sw > t ? (uint32_t)(sw - t) : 1);
		showNotes(pci);
		if (quitting || (got & EV_QUIT))
			break;
		/* busy before looking at up, powerOff clears up before waiting for !busy: one of the two sees the other */
		ctlBusy = true;
		__sync_synchronize();
		if (!up) {
			ctlBusy = false;
			if (got & EV_WOKE) {
				LOG("awake again: starting the card");
				client->wifiFatalError(kWiFiErrSlept);
			}
			continue;
		}
		if (got & EV_FW_ERROR) {
			LOG("firmware error: the device is stopped");
			txStop(kGateShut, [] { IOSleep(1); });
			up = false;
			scanning = keysSet = assocDone = txQuiet = false;
			csaAt = 0;
			lock();
			qwx_card_dead(card);
			qwx_card_down(card);
			anaPCIQuiet(pci);
			unlock();
			if (linkState != kLinkDown)
				setLink(kLinkDown, kWiFiErrIO);
			ctlBusy = false;
			client->wifiFatalError(kWiFiErrIO);
			continue;
		}
		if ((got & EV_DEAUTH) && linkState != kLinkDown)
			doDisconnect(deauthReason, false);
		saWork(false);
		sayCounts();
		if ((got & EV_NUMBERS) && linkState == kLinkUp) {
			LOG("every frame from the access point counts as sent before: the link is made anew");
			doDisconnect(1 /* unspecified */, true);
		}
		if ((got & EV_EAPOL) && linkState == kLinkUp && keysSet && !externalSupplicant)
			rekey();
		if (csaAt && nowMs() >= csaAt)
			channelSwitch();
		if ((got & EV_BSS) && linkState == kLinkUp) {
			IOLockLock(evLock);
			struct qwx_bss_params want = bssWants(heard);
			IOLockUnlock(evLock);
			lock();
			qwx_card_bss(card, &want);
			unlock();
		}
		if (got & EV_REG) {
			lock();
			qwx_card_reg_update(card);
			bool ok = linkState == kLinkDown || qwx_card_channel_ok(card, cur.r.channel);
			unlock();
			if (!ok) {
				LOG("channel %u is not allowed in this country: leaving", cur.r.channel);
				doDisconnect(3 /* leaving */, true);
			}
		}
		if ((got & EV_BEACON_MISS) && linkState == kLinkUp)
			checkAp();
		if (linkState == kLinkKeying && externalSupplicant && nowMs() - keyingSince > kExtKeyingMs) {
			LOG("external supplicant: no pairwise key after %u ms", (unsigned)kExtKeyingMs);
			doDisconnect(15 /* 4-way handshake timeout */, true);
			client->wifiLinkChanged(kLinkDown, kWiFiErrTimeout);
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
			saWork(true);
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

/* ---- the front end's requests ---------------------------------------------------------------------------- */

int QwxBackend::startScan(const WiFiScanRequest &q)
{
	if (!up) return kWiFiErrNotUp;
	if (q.ssidLen > kWiFiMaxSSID) return kWiFiErrInval;
	IOLockLock(evLock);
	if (req != REQ_NONE || scanning) { IOLockUnlock(evLock); return kWiFiErrBusy; }
	scanReq = q;
	req = REQ_SCAN;
	events |= EV_REQUEST;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
	return kWiFiOK;
}

int QwxBackend::abortScan()
{
	scanStop = true;                                /* (nor the other band) */
	if (!up || !scanning) return kWiFiOK;
	lock();
	qwx_card_scan_abort(card);
	unlock();
	return kWiFiOK;
}

int QwxBackend::setCountry(const char cc[2])
{
	bool world = cc[0] == '0' && cc[1] == '0';
	if (!world && (cc[0] < 'A' || cc[0] > 'Z' || cc[1] < 'A' || cc[1] > 'Z'))
		return kWiFiErrInval;
	lock();
	qwx_card_set_country(card, cc);
	unlock();
	post(EV_REG);                                   /* (before power on: the start sends it) */
	return kWiFiOK;
}

int QwxBackend::setMacAddress(const uint8_t m[6])
{
	bool revert = !memcmp(m, zeroMac, 6);
	if (!revert && (m[0] & 1))
		return kWiFiErrInval;                   /* a group address */
	IOLockLock(evLock);
	if (req != REQ_NONE || ctlBusy || scanning || linkState != kLinkDown) {
		IOLockUnlock(evLock);
		return kWiFiErrBusy;
	}
	userMacSet = !revert;
	if (!revert)
		memcpy(userMac, m, 6);
	if (memcmp(mac, revert ? permMac : userMac, 6)) {
		memcpy(mac, revert ? permMac : userMac, 6);
		macDirty = up;                          /* the next scan or join restarts the firmware with it */
	}
	IOLockUnlock(evLock);
	LOG("station address set%s", revert ? " to the card's own" : "");
	return kWiFiOK;
}

int QwxBackend::join(const WiFiJoinParams &p)
{
	if (!up) return kWiFiErrNotUp;
	if (p.ssidLen == 0 || p.ssidLen > kWiFiMaxSSID) return kWiFiErrInval;
	IOLockLock(evLock);
	if (req != REQ_NONE) { IOLockUnlock(evLock); return kWiFiErrBusy; }
	joinReq = p;
	joinReq.extraIEs = nullptr;
	joinReq.extraIEsLen = 0;
	if (p.extraIEs && p.extraIEsLen) {
		uint16_t n = p.extraIEsLen < sizeof joinIEs ? p.extraIEsLen : (uint16_t)sizeof joinIEs;
		memcpy(joinIEs, p.extraIEs, n);
		joinReq.extraIEs = joinIEs;
		joinReq.extraIEsLen = n;
	}
	req = REQ_JOIN;
	events |= EV_REQUEST;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
	return kWiFiOK;
}

int QwxBackend::disconnect(uint16_t reason)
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

void QwxBackend::getLinkInfo(WiFiLinkInfo *i) const
{
	bzero(i, sizeof *i);
	i->state = linkState;
	if (linkState == kLinkDown)
		return;
	memcpy(i->bssid, cur.r.bssid, 6);
	memcpy(i->ssid, cur.r.ssid, cur.r.ssidLen);
	i->ssidLen = cur.r.ssidLen;
	i->security = w3.security(openNet);
	i->channel = cur.r.channel;
	i->band = cur.r.band;
	int rssi = qwx_card_rssi(card);         /* (of the last acknowledgement; 0: none yet) */
	i->rssi = rssi ? (int8_t)rssi : cur.r.rssi;
	i->noise = -95;
	i->aid = aid;
	i->txRateKbps = i->rxRateKbps = (uint32_t)qwx_card_tx_rate(card);
}

} /* namespace */

anxwifi::WiFiBackend *anxwifi_qwx_create(IOService *owner, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x17cb)
		return nullptr;
	uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
	if (dev == 0x1103 || dev == 0x1101)
		takeReserve();
	if (dev != 0x1103 && dev != 0x1101) {
		IOLog("AnathemaWiFi: 17cb:%04x is not supported (WCN6855 and QCA6390 only)\n", dev);
		return nullptr;
	}
	if (!qwx_fw_images[0].name) {
		/* a build without firmware: everything the chip loads has to be in memory before it is started */
		static const char *const wcn6855[] = { "wcn6855-amss.bin", "wcn6855-m3.bin", "wcn6855-board-2.bin", "wcn6855-regdb.bin" };
		static const char *const qca6390[] = { "qca6390-amss.bin", "qca6390-m3.bin", "qca6390-board-2.bin" };
		if (!(dev == 0x1103 ? anx_fw_need(wcn6855, 4) : anx_fw_need(qca6390, 3))) {
			IOLog("AnathemaWiFi: no Qualcomm firmware for 17cb:%04x in this build, nor read from the disk yet\n", dev);
			return nullptr;
		}
	}
	QwxBackend *b = new QwxBackend(owner, pci, client);
	if (b && !b->attach()) {
		delete b;
		b = nullptr;
	}
	return b;
}
