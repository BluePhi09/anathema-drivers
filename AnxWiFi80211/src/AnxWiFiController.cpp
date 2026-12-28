/*
 * AnxWiFiController: IO80211Controller subclass. Start sequence 05 §1, power 05 §2, scan 05 §3, joins 05 §4-5,
 * disconnect 05 §7. Requests 02, events 03. The chip work is done by the backend (wifi_backend.h): the Intel
 * AX200 backend, or the mock backend (boot-arg anx80211_backend=mock).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include "AnxWiFiController.h"
#include "anx_sleep_open.h"
#include "anx_offer_again.h"
#include "AnxStaInterface.h"
#include "join_key.h"
#include "../../shared/fw_file.h"
#include "../../shared/start_again.h"
#include "../../shared/anx_off.h"
#include "../../shared/pci_quiet.h"
#include "../../shared/pci_again.h"

using namespace anxwifi;

static uint64_t uptimeMs()
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000;
}

OSDefineMetaClassAndStructors(AnxWiFiBus, IOService)

bool AnxWiFiBus::start(IOService *provider)
{
	if (anxOff("io80211"))
		return false;
	pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci || !IOService::start(provider))
		return false;
	pci->retain();
	wq = anx_IO80211WorkQueue_workQueue();
	if (!wq) {
		ALOG("bus: IO80211WorkQueue::workQueue() failed");
		return false;
	}
	ALOG("bus: work queue %p, thread %p", wq, wq->getThread());
	anxKeepPersonalities(OSKextGetCurrentIdentifier());
	registerService();
	return true;
}

void AnxWiFiBus::stop(IOService *provider)
{
	anxFwGone(this);                        /* a thread waiting for our firmware holds us: the kext could not be unloaded */
	anxOfferAgain(provider);
	IOService::stop(provider);
}

/* IOKit calls these three with the arbitration lock held. Unlike the base class there may be two users, one per pipe. */
bool AnxWiFiBus::handleOpen(IOService *forClient, IOOptionBits, void *)
{
	for (auto &u : user)
		if (forClient && !u) {
			u = forClient;
			return true;
		}
	return false;
}

void AnxWiFiBus::handleClose(IOService *forClient, IOOptionBits)
{
	for (auto &u : user)
		if (u == forClient) {
			u = nullptr;
			return;
		}
}

bool AnxWiFiBus::handleIsOpen(const IOService *forClient) const
{
	return forClient ? user[0] == forClient || user[1] == forClient : user[0] || user[1];
}

/* unloaded by hand: the next load must find the card (shared/pci_again.h) */
void AnxWiFiBus::detach(IOService *provider)
{
	IOService::detach(provider);
	anaPCIAgain(this, provider);
}

void AnxWiFiBus::free()
{
	OSSafeReleaseNULL(wq);
	OSSafeReleaseNULL(pci);
	IOService::free();
}

#define super IO80211Controller
OSDefineMetaClassAndStructors(AnxWiFiController, IO80211Controller)

anxwifi::WiFiBackend *anxwifi_mock_create(IOService *owner, anxwifi::WiFiBackendClient *client);
void anxwifi_mock_set_mac(anxwifi::WiFiBackend *be, const uint8_t *mac);

/* ---------------------------------------------------------------------------------------------------------- */

bool AnxWiFiController::init(OSDictionary *dict)
{
	if (!super::init(dict))   /* base first: it allocates the family's private state (00 §3) */
		return false;
	evLock = IOLockAlloc();
	ring = (EvSlot *)IOMallocZero(sizeof(EvSlot) * kEvSlots);
	bss = (Bss *)IOMallocZero(sizeof(Bss) * kMaxBss);
	return evLock && ring && bss;
}

void AnxWiFiController::free()
{
	if (ring) IOFree(ring, sizeof(EvSlot) * kEvSlots);
	if (bss) IOFree(bss, sizeof(Bss) * kMaxBss);
	ring = nullptr;
	bss = nullptr;
	if (evLock) IOLockFree(evLock);
	evLock = nullptr;
	OSSafeReleaseNULL(pci);
	/* The base's free gives back the logger and the fault reporter, so ours go after it. */
	IO80211FaultReporter *wrapper = faultWrapper;
	CCFaultReporter *reporter = faultReporter;
	CCStream *ds = dataStream, *ls = logStream;
	CCPipe *dp = dataPipe, *lp = logPipe;
	IO80211WorkQueue *q = wq;
	faultWrapper = nullptr;
	faultReporter = nullptr;
	dataStream = logStream = nullptr;
	dataPipe = logPipe = nullptr;
	wq = nullptr;
	super::free();
	OSSafeReleaseNULL(wrapper);
	/* The family's wrapper keeps its reference to the reporter even when it is freed itself. Without this the reporter
	 * would hold data stream, data pipe and the pipe's owner for ever, and the kext could not be unloaded. */
	if (reporter)
		anx_CCFaultReporter_freeResources(reporter);
	OSSafeReleaseNULL(reporter);
	OSSafeReleaseNULL(ds);
	OSSafeReleaseNULL(dp);
	OSSafeReleaseNULL(ls);
	OSSafeReleaseNULL(lp);
	OSSafeReleaseNULL(q);
}

bool AnxWiFiController::createWorkQueue()
{
	/* the bus object made it (see AnxWiFiBus) */
	if (!wq && bus && bus->wq) {
		wq = bus->wq;
		wq->retain();
	}
	return wq != nullptr;
}

/*
 * CoreCapture objects (06 §3.1): logger and fault reporter, both required by the base start.
 * The pipes belong to the bus, not to the controller. A pipe holds its owner until it is freed, and the family holds our
 * log stream, and with it the pipe, until the controller is freed: owned by the controller, neither would ever go.
 *
 * As the bus's clients they are stopped by IOKit as soon as the card is gone, before our stop() runs, and a stopped pipe
 * has no notify timer any more. The family still logs then, and it reports the lost network as a fault: the report's
 * timer wrote into the stopped data pipe (page fault in CCDataPipe::enqueueBlob). So each pipe opens the bus. IOKit leaves
 * a client that has its provider open alone until it closes it, and stopCoreCapture() does that when all is quiet.
 */
enum { kPipeNotifyMs = 1000 };          /* 06 §3.2, +0x20 */

static void holdPipe(IOService *bus, CCPipe *pipe)
{
	IOService *s = OSDynamicCast(IOService, pipe);
	if (!s || !bus->open(s))
		ALOG("a CoreCapture pipe could not be kept open");
}

static void letPipeGo(IOService *bus, CCPipe *pipe)
{
	if (IOService *s = OSDynamicCast(IOService, pipe)) {
		bus->close(s);
		s->terminate();
	}
}

bool AnxWiFiController::createCoreCapture()
{
	static const char *owner = "net.summyt.anathema.io80211";
	CCPipeOptions po;
	bzero(&po, sizeof po);
	*(uint32_t *)(po.b + 0x00) = 0;          /* log pipe */
	*(uint32_t *)(po.b + 0x04) = 0;
	*(uint32_t *)(po.b + 0x08) = 1;
	*(uint64_t *)(po.b + 0x10) = 0x40000;    /* ring size: smaller than Apple's, allowed (06 §3.2) */
	*(uint64_t *)(po.b + 0x18) = 0x20000;
	*(uint32_t *)(po.b + 0x20) = kPipeNotifyMs;
	strlcpy((char *)po.b + 0x24, "AnxWiFi_Logs", 0x100);
	strlcpy((char *)po.b + 0x124, "wlan0", 0x100);
	*(uint32_t *)(po.b + 0x224) = 0x100000;
	*(uint32_t *)(po.b + 0x228) = 2;
	strlcpy((char *)po.b + 0x244, "WiFi", 0x100);
	logPipe = anx_CCPipe_withOwnerNameCapacity(bus, owner, "DriverLogs", &po);
	if (!logPipe) { ALOG("CoreCapture log pipe failed"); return false; }

	CCStreamOptions so;
	bzero(&so, sizeof so);
	*(uint32_t *)(so.b + 0x00) = 0;
	*(uint32_t *)(so.b + 0x08) = 5;
	*(uint32_t *)(so.b + 0x0c) = 1;
	strlcpy((char *)so.b + 0x58, "wlan0", 0xf0);
	logStream = anx_CCStream_withPipeAndName(logPipe, "loggerstream", &so);
	/* started at once (06 §3.1 step 7; the bus already has the work loop for its timer): stopCoreCapture() can only take
	 * back a pipe that was started */
	logStarted = anx_CCPipe_startPipe(logPipe);
	if (logStarted)
		holdPipe(bus, logPipe);
	if (!logStream || !logStarted) { ALOG("CoreCapture log stream failed"); return false; }

	bzero(&po, sizeof po);
	*(uint32_t *)(po.b + 0x00) = 1;          /* data pipe */
	*(uint32_t *)(po.b + 0x04) = 2;
	*(uint32_t *)(po.b + 0x08) = 2;
	*(uint64_t *)(po.b + 0x10) = 0x80;
	strlcpy((char *)po.b + 0x124, "wlan0", 0x100);
	strlcpy((char *)po.b + 0x244, "WiFi", 0x100);
	dataPipe = anx_CCPipe_withOwnerNameCapacity(bus, owner, "StateSnapshots", &po);
	if (!dataPipe) { ALOG("CoreCapture data pipe failed"); return false; }
	bzero(&so, sizeof so);
	*(uint32_t *)(so.b + 0x00) = 1;
	*(uint64_t *)(so.b + 0x08) = ~0ull;
	dataStream = anx_CCStream_withPipeAndName(dataPipe, "FaultReporter", &so);
	/* an unstarted data pipe page-faulted at corecapture + 0x8aaf on the first fault report (runs clean-r2/r3) */
	dataStarted = anx_CCPipe_startPipe(dataPipe);
	if (dataStarted)
		holdPipe(bus, dataPipe);
	if (!dataStream || !dataStarted) { ALOG("CoreCapture data stream failed"); return false; }
	return true;
}

/*
 * Pipes and streams are registered services. IOKit forgets one only when it is detached after its termination, and
 * stopPipe() detaches only: without terminate() every failed start would leave a set behind. After an unload or an
 * unplugged card they are terminated already (as clients of the bus), and terminate() does nothing.
 */
static void terminatePipes(IOService *owner)
{
	OSIterator *it = owner->getClientIterator();
	if (!it)
		return;
	while (OSObject *o = it->getNextObject()) {
		IOService *s = OSDynamicCast(IOService, o);
		if (s && s->metaCast("CCPipe"))
			s->terminate();
	}
	it->release();
}

void AnxWiFiController::stopCoreCapture()
{
	if (logStarted)                          /* its notify timer must not find it taken apart, see teardown() */
		anxSleepOpen(wq, kPipeNotifyMs + 200);
	if (dataStarted) {
		letPipeGo(bus, dataPipe);
		anx_CCPipe_stopPipe(dataPipe);
		dataStarted = false;
	}
	if (logStarted) {
		letPipeGo(bus, logPipe);
		anx_CCPipe_stopPipe(logPipe);
		logStarted = false;
	}
}

IO80211FaultReporter *AnxWiFiController::getFaultReporterFromDriver()
{
	if (!faultReporter && dataStream && wq)
		faultReporter = anx_CCFaultReporter_withStreamWorkloop((CCDataStream *)dataStream, wq);
	/* the family calls IO80211FaultReporter virtuals on this; a bare CCFaultReporter crashes interface start */
	if (!faultWrapper && faultReporter)
		faultWrapper = anx_IO80211FaultReporter_allocWithParams(faultReporter);
	return faultWrapper;
}

/* A source is kept only once it is on the queue: teardown() takes a non-null pointer to mean "added". */
template <class T> static bool addSource(IO80211WorkQueue *wq, T *&src)
{
	if (src && wq->addEventSource(src) == kIOReturnSuccess)
		return true;
	OSSafeReleaseNULL(src);
	return false;
}

/*
 * IOKit does not call stop() when start() returns false, so every failure below undoes what start() did so far.
 * Up to and including a failed base start that is the CoreCapture pipes (stopCoreCapture()); the rest are references
 * (the PCI device, the work queue, the CoreCapture objects), and free() drops those. After the base start it is teardown(), which stop()
 * runs too and which goes by what is actually set up.
 */
bool AnxWiFiController::start(IOService *provider)
{
	ALOG("start (clean-room IO80211 front end)");
	bus = OSDynamicCast(AnxWiFiBus, provider);
	if (!bus || !bus->pci)
		return false;
	pci = bus->pci;
	pci->retain();
	char bk[16] = {};
	if (PE_parse_boot_argn("anx80211_backend", bk, sizeof bk - 1) && !strncmp(bk, "mock", 4))
		useMock = true;
	int roam = 1;
	if (PE_parse_boot_argn("anroam", &roam, sizeof roam) && !roam) {
		back.off = true;
		ALOG("anroam=0: stays with its access point for as long as it is heard");
	}

	/* the work queue first, so the fault reporter can be made before the base start asks for it (06 §3.1) */
	if (!createWorkQueue() || !createCoreCapture() || !getFaultReporterFromDriver()) {
		ALOG("work queue / CoreCapture setup failed");
		stopCoreCapture();
		return false;
	}
	if (!super::start(provider)) {                                 /* 05 §1 step 5 */
		ALOG("IO80211Controller::start failed");
		stopCoreCapture();
		return false;
	}
	baseStarted = true;
	ALOG("IO80211Controller::start ok");

	evSource = IOInterruptEventSource::interruptEventSource(this,
	    OSMemberFunctionCast(IOInterruptEventSource::Action, this, &AnxWiFiController::drain));
	joinTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnxWiFiController::joinTimeout));
	/* IO80211WorkQueue hides its thread but runs event sources normally (01 §1.4) */
	nameTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnxWiFiController::waitForInterfaceName));
	repostTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnxWiFiController::repostPowerState));
	testTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnxWiFiController::testJoin));
	lqmTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnxWiFiController::lqmTick));
	restartTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnxWiFiController::restartTick));
	{
		/* every one is tried, so that none is left created but not added */
		bool ok = addSource(wq, evSource);
		ok = addSource(wq, joinTimer) && ok;
		ok = addSource(wq, repostTimer) && ok;
		ok = addSource(wq, nameTimer) && ok;
		ok = addSource(wq, testTimer) && ok;
		ok = addSource(wq, lqmTimer) && ok;
		ok = addSource(wq, restartTimer) && ok;
		if (!ok) {
			ALOG("event source setup failed");
			goto fail;
		}
	}
	evSource->enable();

	/* hardware: boot the firmware now, for the permanent MAC (05 §1 step 8) */
	client.ctl = this;
	mockBackend = useMock;
	if (useMock) {
		be = anxwifi_mock_create(this, &client);
	} else {
		pci->setMemoryEnable(true);
		anaPCIQuiet(pci);               /* the back end switches it on, once the card has our addresses only */
		be = anxwifi_backend_create(this, pci, &client);
	}
	if (!be) {
		ALOG("no backend");
		startAgain = !useMock;          /* a card that answers only ones has not even a chip number */
		goto fail;
	}
	{
		/* the country, if the user gave it (anxwifi_country=XX, as AnathemaWiFi): else the backend's strictest rules
		 * until macOS says (setCOUNTRY_CODE) */
		char cc[8] = {};
		if (!useMock && PE_parse_boot_argn("anxwifi_country", cc, sizeof cc - 1) && cc[0]) {
			int r = be->setCountry(cc);
			ALOG("anxwifi_country=%s: backend %d", cc, r);
			if (!r && cc[0] != '0')
				memcpy(country, cc, 2);
		}
	}
	{
		int r = be->powerOn();
		if (r == kWiFiErrRadioOff) {
			/* the machine's radio switch is off: the interface exists, and wifiRadioBlocked(0) starts the card */
			ALOG("the radio is switched off");
		} else if (r) {
			ALOG("backend power on failed (%d)", r);
			startAgain = !useMock;
			goto fail;
		}
	}
	be->getCapabilities(&caps);
	stationMac.begin(caps.mac);
	ALOG("backend %s: %s, firmware %s, MAC %02x:%02x:%02x:%02x:%02x:%02x", useMock ? "mock" : "intel", caps.chip,
	    caps.firmware, caps.mac[0], caps.mac[1], caps.mac[2], caps.mac[3], caps.mac[4], caps.mac[5]);
	setProperty("IOVendor", "Anathema");
	setProperty("IOModel", caps.chip);

	/* the station interface (05 §1 steps 9-11) */
	iface = OSTypeAlloc(AnxStaInterface);
	if (!iface || !iface->init()) {
		ALOG("interface init failed");
		goto fail;
	}
	anx_setInterfaceRole(iface, 1);
	anx_setInterfaceId(iface, 0);
	if (!iface->attach(this)) {
		ALOG("interface attach failed");
		goto fail;
	}
	ifaceAttached = true;
	ifaceInFamily = attachInterface(iface, this);
	ALOG("attachInterface -> %d", ifaceInFamily);
	if (!iface->startWith(this, caps.mac)) {
		ALOG("interface start failed");                            /* it has undone its own part */
		goto fail;
	}
	ifaceStarted = true;
	registerService();                                             /* step 12: airportd launches */
	{
		postResetInterface();                                      /* step 13: 49 {1} */
	}
	{
		/* experiment (runs clean-i3/i4): not what Apple's driver does, and it didn't change CoreWiFi's adoption */
		uint32_t rereg = 0;
		PE_parse_boot_argn("anx80211_rereg", &rereg, sizeof rereg);
		if (rereg)
			nameTimer->setTimeoutMS(250);
		else
			reregistered = true;
	}
	if (!useMock)
		anxStarted(provider);
	ALOG("started; radio off until userspace turns it on");
	return true;

fail:
	ALOG("start failed: undoing the setup");
	teardown(provider);
	/* if only its firmware was missing, it is matched again with it; a card that did not start, after a pause */
	if (!anxFwAwait(provider, "AnxWiFi80211") && startAgain)
		anxStartAgain(provider, "AnxWiFi80211");
	return false;
}

void AnxWiFiController::stop(IOService *provider)
{
	teardown(provider);
}

IOReturn AnxWiFiController::quietGated()
{
	going = true;
	IOTimerEventSource *t[] = { nameTimer, repostTimer, joinTimer, testTimer, restartTimer, lqmTimer };
	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
		if (t[i])
			t[i]->disable();
	return kIOReturnSuccess;
}

/*
 * Undo start(), whole (from stop()) or partial (from a failure inside start()): each step looks at what exists.
 * The order is stop()'s as it has always run: the backend goes quiet first so that no callback reaches an
 * interface that is going away, then the interface, the backend itself, the event sources its callbacks signal,
 * the base class, the pipes.
 */
void AnxWiFiController::teardown(IOService *provider)
{
	/* their handlers use the interface and the backend, which go below: one that runs ends first (a restart of the card takes
	 * seconds), none begins after. They are released further down, as the backend signals evSource until it is deleted */
	if (wq)
		wq->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnxWiFiController::quietGated), this);
	if (be) {
		be->disconnect(3);
		be->powerOff();
	}
	if (iface) {
		if (ifaceStarted)
			iface->stop(this);
		if (ifaceInFamily || ifaceStarted)
			detachInterface(iface, true);
		/* attached to us but never started (its start failed, or start() failed before it): only the attach
		 * is left to undo */
		if (ifaceAttached && !ifaceStarted)
			iface->detach(this);
		ifaceAttached = ifaceInFamily = ifaceStarted = false;
		OSSafeReleaseNULL(iface);
	}
	if (be) {
		delete be;
		be = nullptr;
	}
	if (nameTimer) {
		nameTimer->cancelTimeout();
		wq->removeEventSource(nameTimer);
		OSSafeReleaseNULL(nameTimer);
	}
	if (repostTimer) {
		repostTimer->cancelTimeout();
		wq->removeEventSource(repostTimer);
		OSSafeReleaseNULL(repostTimer);
	}
	if (joinTimer) {
		joinTimer->cancelTimeout();
		wq->removeEventSource(joinTimer);
		OSSafeReleaseNULL(joinTimer);
	}
	if (testCall) {
		thread_call_cancel_wait((thread_call_t)testCall);
		thread_call_free((thread_call_t)testCall);
		testCall = nullptr;
	}
	if (testTimer) {
		testTimer->cancelTimeout();
		wq->removeEventSource(testTimer);
		OSSafeReleaseNULL(testTimer);
	}
	if (restartTimer) {
		restartTimer->cancelTimeout();
		wq->removeEventSource(restartTimer);
		OSSafeReleaseNULL(restartTimer);
	}
	if (lqmTimer) {
		lqmTimer->cancelTimeout();
		wq->removeEventSource(lqmTimer);
		OSSafeReleaseNULL(lqmTimer);
	}
	if (evSource) {
		wq->removeEventSource(evSource);
		OSSafeReleaseNULL(evSource);
	}
	if (baseStarted) {
		OSObject *rng = anx_IO80211Controller_getRNGAgent(this);
		if (rng) {
			rng->retain();
			anx_IO80211RNGAgent_stop(rng);
		}
		/* A log pipe written to within the last second has its notify timer (1000 ms) running, and CoreCapture
		 * does not end that timer when the pipe is terminated: it then fired on the dismantled pipe (page fault in
		 * CCLogPipe::notifyTimeout after a start that failed quickly). Let it run out; nobody logs any more. */
		anxSleepOpen(wq, kPipeNotifyMs + 200);
		terminatePipes(this);           /* the family's own: its stop() only stops them */
		super::stop(provider);
		if (rng) {                      /* the family forgets this object; it must not keep our log stream */
			anx_IO80211RNGAgent_freeResources(rng);
			rng->release();
		}
		baseStarted = false;
	}
	stopCoreCapture();                       /* 06 §3.1: stop before release (free) */
}

/* ---- backend callbacks: any thread -> ring -> work loop ----------------------------------------------------- */

void AnxWiFiController::postResetInterface()
{
	if (wq->onThread()) {
		/* would deadlock/panic; callers on the work loop must use a thread call (03 §1.0) */
		ALOG("BUG: 49 {1} requested on the work-loop thread");
		return;
	}
	ALOG("posting 49 {1}");
	wq->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnxWiFiController::postResetGated), this);
	ALOG("49 {1} done");
}

IOReturn AnxWiFiController::postResetGated()
{
	uint32_t one = 1;
	if (iface)
		iface->postNow(kEvResetInterface, &one, sizeof one);
	return kIOReturnSuccess;
}

bool AnxWiFiController::evPush(uint8_t kind, int32_t a, uint32_t b, const void *data, size_t len,
    const WiFiScanResult *sr)
{
	if (!ring || len > sizeof ring[0].data)
		return false;
	IOLockLock(evLock);
	uint32_t next = (ringHead + 1) % kEvSlots;
	if (next == ringTail) {
		ringDropped++;
		IOLockUnlock(evLock);
		return false;
	}
	EvSlot &s = ring[ringHead];
	s.kind = kind;
	s.a = a;
	s.b = b;
	s.len = (uint16_t)len;
	if (len)
		memcpy(s.data, data, len);
	if (sr)
		s.sr = *sr;
	ringHead = next;
	IOLockUnlock(evLock);
	if (evSource)
		evSource->interruptOccurred(nullptr, nullptr, 0);
	return true;
}

void AnxBackendClient::wifiScanResult(const WiFiScanResult &r) { ctl->evPush(AnxWiFiController::kEvqScanResult, 0, 0, r.ies, r.iesLen > 2304 ? 2304 : r.iesLen, &r); }
void AnxBackendClient::wifiScanDone(int status) { ctl->evPush(AnxWiFiController::kEvqScanDone, status, 0, nullptr, 0, nullptr); }
void AnxBackendClient::wifiLinkChanged(uint32_t state, int reason) { ctl->evPush(AnxWiFiController::kEvqLink, reason, state, nullptr, 0, nullptr); }
void AnxBackendClient::wifiRxPacket(const uint8_t *frame, size_t len) { ctl->evPush(AnxWiFiController::kEvqRx, 0, 0, frame, len, nullptr); }
void AnxBackendClient::wifiFatalError(int code) { ctl->evPush(AnxWiFiController::kEvqFatal, code, 0, nullptr, 0, nullptr); }
void AnxBackendClient::wifiRadioBlocked(int why) { ctl->evPush(AnxWiFiController::kEvqBlocked, why, 0, nullptr, 0, nullptr); }
void AnxBackendClient::wifiBeacon(const uint8_t *frame, size_t len) { ctl->evPush(AnxWiFiController::kEvqBeacon, 0, 0, frame, len, nullptr); }

void AnxWiFiController::drain(IOInterruptEventSource *, int)
{
	/* run the handlers under the family's gate, serialised with the requests (02 §1.3) */
	wq->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnxWiFiController::drainGated), this);
}

/*
 * The backend stopped (a firmware error): start it again and say the radio is back, so that airportd and WCL scan and
 * join as after a power-on (05 §7, "hardware lost / fatal error"; AnathemaWiFi::joinTick does the same). Tries for ten
 * minutes (anx_restart.h); a switch off and on by the user begins anew. failed: the running card failed, else it may
 * run again (radio switch, heat, the machine slept).
 */
void AnxWiFiController::restartLater(bool failed)
{
	stopScan();
	if (!failed)
		restartFails = 0;
	/* restartFails: the start itself failed, and said so here too */
	unsigned wait = failed && !restartFails ? shortRuns.failed(uptimeMs()) : anxRestartWait(restartFails);
	if (!radioOn || !wait)
		return;
	if (failed && !restartFails && shortRuns.count)
		ALOG("the card failed again soon after its restart (%d in a row): next start in %u s", shortRuns.count, wait / 1000);
	postDriverAvailable(false);
	restartTimer->setTimeoutMS(wait);
}

/* a start failed: the next one after a longer pause */
void AnxWiFiController::startFailed()
{
	if (unsigned wait = anxRestartWait(++restartFails))
		restartTimer->setTimeoutMS(wait);
	else
		ALOG("the card does not restart: giving up until Wi-Fi is switched off and on");
}

void AnxWiFiController::restartTick(IOTimerEventSource *)
{
	if (!radioOn || !iface || be->isPoweredOn())
		return;
	int r = be->powerOn();
	ALOG("restart of the backend: %d", r);
	if (r == kWiFiErrRadioOff)
		return;                                 /* wifiRadioBlocked(0) comes when it may */
	if (r) {
		startFailed();
		return;
	}
	restartFails = 0;
	shortRuns.startedWell(uptimeMs());
	radioIsUp();
	iface->post(kEvPowerChanged, nullptr, 0);
}

/* a scan that the stopped backend will not finish */
void AnxWiFiController::stopScan()
{
	if (!scanActive)
		return;
	uint32_t st = (uint32_t)kAnxAborted;
	scanActive = false;
	iface->post(kEvScanDone, &st, sizeof st);
}

void AnxWiFiController::radioIsUp()
{
	iface->enableDatapath();   /* 04 §3.6 step 4: no-op unless en0 is already up */
	postDriverAvailable(true);
	if (PE_parse_boot_argn("anx80211_testjoin", testJoinArg, sizeof testJoinArg - 1)) {
		if (strchr(testJoinArg, ':'))
			ALOG("warning: the Wi-Fi password came from the anx80211_testjoin boot-arg, which is stored in plain "
			     "text on the stick and readable by every local user; join from the Wi-Fi menu or networksetup "
			     "instead");
		testTimer->setTimeoutMS(5000);
	}
}

IOReturn AnxWiFiController::drainGated()
{
	if (going)
		return kIOReturnSuccess;
	for (;;) {
		IOLockLock(evLock);
		if (ringTail == ringHead) {
			IOLockUnlock(evLock);
			break;
		}
		EvSlot *s = &ring[ringTail];
		IOLockUnlock(evLock);
		/* the slot stays ours until ringTail moves */
		switch (s->kind) {
		case kEvqScanResult: onScanResult(s->sr, s->data, s->len); break;
		case kEvqScanDone: onScanDone(s->a); break;
		case kEvqLink: onLink(s->b, s->a); break;
		case kEvqRx: if (iface) iface->deliverRx(s->data, s->len); break;
		case kEvqBeacon: if (phase != kIdle) beacon.heard(s->data, s->len, joinBssid); break;
		case kEvqFatal: looking = false; back.left(); ALOG("backend fatal error %d", s->a); onLink(kLinkDown, s->a); restartLater(s->a != kWiFiErrSlept); break;
		case kEvqBlocked:
			/* the radio switch, or the heat: the backend is stopped, and says when it may start again */
			ALOG("radio %s", s->a == kRadioFree ? "free again" : s->a == kRadioTooHot ? "off: the card is too hot" :
			    "switched off");
			if (s->a != kRadioFree) {
				looking = false;
				back.left();
				onLink(kLinkDown, kWiFiErrRadioOff);
				stopScan();
				if (radioOn)
					postDriverAvailable(false);
			} else {
				restartLater(false);
			}
			break;
		}
		IOLockLock(evLock);
		ringTail = (ringTail + 1) % kEvSlots;
		IOLockUnlock(evLock);
	}
	if (iface)
		iface->rxFlush();
	return kIOReturnSuccess;
}

/* ---- BSS cache ---------------------------------------------------------------------------------------------- */

AnxWiFiController::Bss *AnxWiFiController::findBss(const uint8_t *bssid)
{
	for (int i = 0; i < kMaxBss; i++)
		if (bss[i].valid && !memcmp(bss[i].r.bssid, bssid, 6))
			return &bss[i];
	return nullptr;
}

static void fillBeaconMeta(BeaconMetaData *m, const WiFiScanResult &r, size_t iesLen)
{
	bzero(m, sizeof *m);
	m->ie_len = (uint32_t)iesLen;
	m->chanspec = anx_chanspec20(r.channel);
	memcpy(m->ssid, r.ssid, r.ssidLen > 32 ? 32 : r.ssidLen);
	m->ssid_len = r.ssidLen;
	m->primary_channel = r.channel;
	memcpy(m->bssid, r.bssid, 6);
	m->rssi = r.rssi;
	m->noise = r.noise ? r.noise : -95;
	m->snr = (int16_t)(r.rssi - m->noise);
	m->beacon_interval = r.beaconInterval ? r.beaconInterval : 100;
	m->capability = r.capability;
	m->flags = kBMD_SSIDValid | kBMD_RSSIOnChannel | kBMD_RSSIValid | kBMD_NoiseValid | 0x2000;
}

void AnxWiFiController::onScanResult(const WiFiScanResult &r, const uint8_t *ies, size_t iesLen)
{
	if (iesLen > 0x800)
		iesLen = 0x800;
	Bss *b = findBss(r.bssid);
	if (!b) {
		for (int i = 0; i < kMaxBss && !b; i++)
			if (!bss[i].valid) b = &bss[i];
		if (!b) {	/* full: the one longest unseen goes, never the one being joined or connected to */
			for (int i = 0; i < kMaxBss; i++)
				if (memcmp(bss[i].r.bssid, joinBssid, 6) && (!b || bss[i].seen < b->seen))
					b = &bss[i];
		}
	}
	b->seen = ++bssSeen;
	b->valid = true;
	b->r = r;
	b->r.ies = nullptr;
	b->iesLen = (uint16_t)iesLen;
	memcpy(b->ies, ies, iesLen);
	back.heard(r, uptimeMs());
	if (!scanActive || !iface)
		return;
	scanPlan.result(r.ssid, r.ssidLen);
	static uint8_t buf[sizeof(BeaconMetaData) + 0x800];   /* work loop only */
	fillBeaconMeta((BeaconMetaData *)buf, r, iesLen);
	memcpy(buf + sizeof(BeaconMetaData), ies, iesLen);
	iface->post(kEvScanResult, buf, sizeof(BeaconMetaData) + iesLen);
}

void AnxWiFiController::onScanDone(int status)
{
	if (looking) {
		looking = false;
		if (status)
			back.cut();
		bool move = back.ended(true, uptimeMs());
		ALOG("look for a stronger access point: ours %d dBm, the best other one %d dBm (0: none)", back.signal(), back.best);
		if (move)
			backMove();
		if (scanActive && scanWaits) {
			scanWaits = false;
			back.begin();
			if (move || be->startScan(scanReq))
				stopScan();
		}
		return;
	}
	if (!scanActive)
		return;   /* e.g. the backend's own scan inside a join */
	const uint8_t *name;
	uint8_t l = status ? 0 : scanPlan.following(uptimeMs(), &name);
	if (l) {
		bzero(scanReq.ssid, sizeof scanReq.ssid);
		memcpy(scanReq.ssid, name, l);
		scanReq.ssidLen = l;
		int r = be->startScan(scanReq);
		ALOG("scan goes on for a name of %u bytes -> %d", l, r);
		if (!r)
			return;
		/* what was heard so far is an answer too */
	}
	scanActive = false;
	uint32_t st = status ? (uint32_t)kAnxAborted : 0;
	ALOG("scan done (%d)", status);
	if (iface)
		iface->post(kEvScanDone, &st, sizeof st);
	if (status)
		back.cut();
	if (back.ended(false, uptimeMs()))
		backMove();
}

/* ---- back to the stronger access point (anx_back_to_strong.h) ------------------------------------------------ */

/* a scan of our own: macOS hears nothing of it, and one it asks for meanwhile waits for the end (reqScan) */
void AnxWiFiController::backLook()
{
	WiFiScanRequest q;
	back.request(&q);
	if (be->startScan(q))
		return;         /* busy: the next tick asks again */
	back.begin();
	looking = true;
	lookingMs = uptimeMs();
}

/* Give the link up over the air. macOS hears of it when the card has done so (onLink), as of lost beacons, and joins the
 * strongest again by itself; told earlier, the end of the old link would look like the failure of its new join. */
void AnxWiFiController::backMove()
{
	ALOG("moving to an access point with %d dBm, ours has %d", back.best, back.signal());
	moving = true;
	movingMs = uptimeMs();
	be->disconnect(3);
}

/* ---- link state from the backend (03 §4.3-4.7) ------------------------------------------------------------- */

void AnxWiFiController::postJoinFailure(uint16_t status, int linkDownReason)
{
	if (!sent211) {
		anx_ev_auth_assoc e;
		bzero(&e, sizeof e);
		e.status = status ? status : 1;
		e.ext_status = 0xffff;
		memcpy(e.bssid, joinBssid, 6);
		e.assoc_status = anx_wrap_status(e.status);
		iface->post(kEvAuthAssocComplete, &e, sizeof e);
	} else {
		anx_ev_link_status l;
		bzero(&l, sizeof l);
		memcpy(l.bssid, joinBssid, 6);
		l.reason = (uint32_t)linkDownReason;
		iface->post(kEvLinkStatus, &l, sizeof l);
	}
	anx_ev_connect_complete c;
	bzero(&c, sizeof c);
	c.status = status ? status : 1;
	c.ext_status = 0xffff;
	memcpy(c.cand[0].bssid, joinBssid, 6);
	c.cand[0].assoc_status = anx_wrap_status(c.status);
	iface->post(kEvConnectComplete, &c, sizeof c);
}

/* The card's driver leaves a network in its own thread: what it says about that can come after macOS has asked for the next
 * one, and is no answer to it. (It was taken for one: macOS heard "failed" while the card joined, and so with every join after.) */
void AnxWiFiController::joinBegins()
{
	oldLink = backendLink != kLinkDown;
	sent211 = false;
	leaving = false;
	phase = kJoining;
	joinTimer->setTimeoutMS(15000);   /* WCL gives us 17 s (03 §3.10) */
}

void AnxWiFiController::onLink(uint32_t state, int reason)
{
	ALOG("backend link state %u reason %d (phase %d)", state, reason, phase);
	const bool old = oldLink;
	backendLink = state;
	oldLink = false;
	if (!iface)
		return;
	if (state == kLinkDown && old) {
		ALOG("that was the link before this join: the join goes on");
		return;
	}
	if (state == kLinkDown) {
		if (moving && phase == kConnected)
			reason = 4;     /* 802.11: inactivity, what the card reports for lost beacons */
		moving = false;
		back.gone();
		if (looking)
			be->abortScan();        /* macOS looks for the network itself now */
	}
	if (state == kLinkKeying || (state == kLinkUp && !sent211 && phase == kJoining)) {
		if (phase != kJoining || sent211)
			return;
		/* associated: 211 {0} then 216 up (03 §4.3-4.4) */
		WiFiLinkInfo li;
		be->getLinkInfo(&li);
		curChannel = lastChannel = li.channel;
		static const uint8_t zero6[6] = {};
		if (!memcmp(joinBssid, zero6, 6))   /* the test hook joined without a BSSID */
			memcpy(joinBssid, li.bssid, 6);
		anx_ev_auth_assoc e;
		bzero(&e, sizeof e);
		e.ext_status = 0xffff;
		e.auth_valid = 1;
		memcpy(e.bssid, joinBssid, 6);
		iface->post(kEvAuthAssocComplete, &e, sizeof e);
		sent211 = true;
		phase = kAssociated;
		anx_ev_link_status l;
		bzero(&l, sizeof l);
		memcpy(l.bssid, joinBssid, 6);
		l.link_up = 1;
		iface->post(kEvLinkStatus, &l, sizeof l);
		if (state == kLinkKeying)
			return;
	}
	if (state == kLinkUp && phase == kAssociated) {
		if (joinSecured) {
			anx_ev_supplicant s;                   /* keys installed by the backend's supplicant (05 §5.2) */
			bzero(&s, sizeof s);
			s.transition_disable = 0x80000000u;
			iface->post(kEvSupplicant, &s, sizeof s);
		}
		anx_ev_connect_complete c;
		bzero(&c, sizeof c);
		c.ext_status = 0xffff;
		memcpy(c.cand[0].bssid, joinBssid, 6);
		iface->post(kEvConnectComplete, &c, sizeof c);
		phase = kConnected;
		joinTimer->cancelTimeout();
		WiFiLinkInfo link;
		bzero(&link, sizeof link);
		be->getLinkInfo(&link);                 /* a driver may take WPA2 where macOS asked for WPA3 */
		const bool wpa3 = joinSecured && joinSAE && link.security != kWiFiSecWPA2PSK;
		ALOG("joined (%s)", !joinSecured ? "open" : wpa3 ? "WPA3" : "WPA2-PSK");
		lqmStart();
		moving = false;
		back.joined(joinName, testJoined ? 0 : joinNameLen, !joinSecured, joinBssid, uptimeMs());
		back.wpa3 = wpa3;
		if (testJoined) {
			/* the base 454 handler sends synchronously, which panics on the work loop thread (IO80211Glue, like
			 * 49 in run clean-m5); run it in the gate from a thread call instead (run clean-t3) */
			if (!testCall)
				testCall = thread_call_allocate(&AnxWiFiController::testLinkUpCall, this);
			if (testCall)
				thread_call_enter((thread_call_t)testCall);
		}
		return;
	}
	if (state == kLinkDown) {
		if (leaving) {
			/* a leave WCL asked for: it does its own link-down (02 §4.6) */
			return;
		}
		if (phase == kJoining || phase == kAssociated) {
			ALOG("join failed (reason %d)", reason);
			postJoinFailure(reason > 0 ? (uint16_t)reason : 1, 4);
			joinTimer->cancelTimeout();
		} else if (phase == kConnected) {
			if (reason > 0) {
				anx_ev_deauth d;
				bzero(&d, sizeof d);
				d.reason = anx_wrap_deauth((uint32_t)reason);
				d.ieee_reason = (uint16_t)reason;
				memcpy(d.bssid, joinBssid, 6);
				d.is_deauth = 1;
				iface->post(kEvDeauthReceived, &d, sizeof d);
			}
			anx_ev_link_status l;
			bzero(&l, sizeof l);
			memcpy(l.bssid, joinBssid, 6);
			l.reason = reason > 0 ? 1 : 0;
			iface->post(kEvLinkStatus, &l, sizeof l);
		}
		phase = kIdle;
		curChannel = 0;
	}
}

void AnxWiFiController::joinTimeout(IOTimerEventSource *)
{
	wq->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnxWiFiController::joinTimeoutGated), this);
}

IOReturn AnxWiFiController::joinTimeoutGated()
{
	if (phase == kJoining || phase == kAssociated) {
		ALOG("join timed out");
		leaving = true;
		be->disconnect(15);
		postJoinFailure(1, 4);
		phase = kIdle;
	}
	return kIOReturnSuccess;
}

/*
 * 03 §3.15 / 05 §4.2: WCL resets its missed-beacon clocks only from event 39, so post it every 5 s while connected,
 * with the beacons and frames of the last interval (differences of the backend's running totals). With no 39 the
 * link was reported as "missed beacons" 60-65 s after every join (runs clean-r2/r3).
 */
void AnxWiFiController::lqmStart()
{
	be->getStats(&lqmPrev);
	lqmCount = 0;
	lqmTimer->setTimeoutMS(5000);
}

void AnxWiFiController::lqmTick(IOTimerEventSource *)
{
	if (iface && looking && uptimeMs() - lookingMs > AnxBackToStrong::kLookLostMs) {
		looking = false;        /* the card never said that our look has ended */
		back.cut();
		if (scanActive && scanWaits)
			stopScan();
	}
	if (phase != kConnected && looking)
		lqmTimer->setTimeoutMS(5000);
	if (phase != kConnected || !iface)
		return;   /* link down or leaving: stop posting (03 §3.15) */
	anxwifi::WiFiStats st;
	WiFiLinkInfo li;
	if (moving && uptimeMs() - movingMs > 8000) {   /* the card never said that it left */
		onLink(kLinkDown, 4);
		return;
	}
	be->getStats(&st);
	be->getLinkInfo(&li);
	uint32_t bcn = (uint32_t)(st.beacons - lqmPrev.beacons);
	uint32_t rx = (uint32_t)(st.rxPackets - lqmPrev.rxPackets);
	uint32_t tx = (uint32_t)(st.txPackets - lqmPrev.txPackets);
	uint32_t txFail = (uint32_t)(st.txErrors - lqmPrev.txErrors);
	uint32_t rxDrop = (uint32_t)(st.rxDropped - lqmPrev.rxDropped);
	lqmPrev = st;

	static uint8_t e[kLQM_Size];   /* work loop only */
	bzero(e, sizeof e);
	int32_t rssi = li.rssi ? li.rssi : st.rssi;
	e[kLQM_RSSIValid] = 1;
	*(int32_t *)(e + kLQM_RSSI) = rssi;
	int8_t noise = st.noise;
	if (noise) {
		e[kLQM_NoiseValid] = 1;
		*(int16_t *)(e + kLQM_Noise) = noise;
		e[kLQM_SNRValid] = 1;
		*(int16_t *)(e + kLQM_SNR) = (int16_t)(rssi - noise);
	}
	*(uint32_t *)(e + kLQM_TxFailed) = txFail;
	*(uint32_t *)(e + kLQM_TxFrames) = tx;
	*(uint32_t *)(e + kLQM_RxFrames) = rx;
	*(uint32_t *)(e + kLQM_Beacons) = bcn;
	e[kLQM_CountersValid] = 1;
	*(uint32_t *)(e + kLQM_TxRate) = li.txRateKbps / 1000;
	*(uint32_t *)(e + kLQM_RxRate) = li.rxRateKbps / 1000;
	*(uint32_t *)(e + kLQM_RxDropped) = rxDrop;
	e[kLQM_ReportValid] = 1;
	e[kLQM_CountersNew] = 1;
	iface->post(kEvLinkQuality, e, kLQM_Size);
	lqmCount++;
	if (back.tick(rssi, uptimeMs()) && !looking && !scanActive && !moving && be->isPoweredOn())
		backLook();
	ALOG("LQM 39 #%u: rssi %d bcn %u rx %u tx %u txfail %u rxdrop %u", lqmCount, rssi, bcn, rx, tx, txFail, rxDrop);
	lqmTimer->setTimeoutMS(5000);
}

/*
 * Test hook, not product behaviour: boot-arg anx80211_testjoin=<ssid>[:<passphrase>] makes the driver join by itself
 * after the first power-on, as if WCL had sent WCL_ASSOCIATE. It exists to exercise the data path (Skywalk tx/rx,
 * DHCP, traffic) while userspace cannot drive the interface (STATUS.md, runs clean-i5..i7). The events it posts are
 * the normal join events.
 */
void AnxWiFiController::testJoin(IOTimerEventSource *)
{
	if (!radioOn || phase != kIdle || !testJoinArg[0])
		return;
	WiFiJoinParams p;
	bzero(&p, sizeof p);
	char *colon = strchr(testJoinArg, ':');
	size_t sl = colon ? (size_t)(colon - testJoinArg) : strlen(testJoinArg);
	if (sl == 0 || sl > 32)
		return;
	memcpy(p.ssid, testJoinArg, sl);
	p.ssidLen = (uint8_t)sl;
	if (colon) {
		p.security = kWiFiSecWPA2PSK;
		strlcpy(p.passphrase, colon + 1, sizeof p.passphrase);
	} else {
		p.security = kWiFiSecOpen;
	}
	giveStationMac();
	int r = be->join(p);
	ALOG("test hook: join \"%.*s\" (%s) -> %d", (int)sl, testJoinArg, colon ? "WPA2-PSK" : "open", r);
	/* the backend has its own copy: drop the passphrase from the boot-arg buffer and this frame */
	anxWipe(testJoinArg, sizeof testJoinArg);
	anxWipe(p.passphrase, sizeof p.passphrase);
	if (r)
		return;
	bzero(joinBssid, 6);
	joinSecured = p.security != kWiFiSecOpen;
	joinSAE = p.security == kWiFiSecWPA3SAE;
	testJoined = true;
	joinBegins();
}

void AnxWiFiController::testLinkUpCall(void *self, void *)
{
	AnxWiFiController *c = (AnxWiFiController *)self;
	c->wq->runAction(OSMemberFunctionCast(IOWorkLoop::Action, c, &AnxWiFiController::testLinkUpGated), c);
}

IOReturn AnxWiFiController::testLinkUpGated()
{
	if (!testLinkHeld() || !iface)
		return kIOReturnSuccess;
	/* test hook: WCL won't accept a link it didn't ask for, so do what its 454 {link up} would (02 §4.8) */
	apple80211_wcl_update_link_state u;
	bzero(&u, sizeof u);
	memcpy(u.bssid, joinBssid, 6);
	u.link_up = 1;
	u.set_link_up = 1;
	u.set_bssid = 1;
	ALOG("test hook: marking the link up ourselves");
	iface->setWCL_LINK_STATE_UPDATE(&u);
	return kIOReturnSuccess;
}

bool AnxWiFiController::portOpenFor(const uint8_t *frame, size_t len) const
{
	if (phase == kConnected)
		return true;
	/* EAPOL may flow as soon as we are associated (04 §7) */
	return phase == kAssociated && len >= 14 && frame[12] == 0x88 && frame[13] == 0x8e;
}

void AnxWiFiController::linkStateUpdate(const apple80211_wcl_update_link_state *d)
{
	(void)d;
}

IOReturn AnxWiFiController::setStationMac(const uint8_t *m)
{
	ALOG("SET_MAC_ADDRESS %02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
	/* 06 §8.3: the family owns the station address and the driver must apply it */
	if (mockBackend) {
		anxwifi_mock_set_mac(be, m);
		return kIOReturnSuccess;
	}
	/* BACKEND-REQUESTS R1 */
	int r = stationMac.ask(be, m);
	if (r == kWiFiErrBusy) {
		ALOG("the card is busy: it takes the address before the next scan or join");
		if (phase == kConnected && !moving) {
			/* macOS sends from the new address now, the access point knows the old one: end the link, macOS joins again */
			moving = true;
			movingMs = uptimeMs();
			be->disconnect(3);
		}
		return kIOReturnSuccess;
	}
	if (r) {
		ALOG("the card does not take the address (%d)", r);
		stationMac.refused();
		return r == kWiFiErrInval ? kAnxBadArgument : r == kWiFiErrUnsupported ? kAnxUnsupported : kAnxError;
	}
	return kIOReturnSuccess;
}

/* before a join: a scan just called off, or a link just given up, ends within a moment */
int AnxWiFiController::giveStationMac()
{
	int r = stationMac.give(be);
	for (int i = 0; i < 60 && r == kWiFiErrBusy; i++) {
		IOSleep(5);
		r = stationMac.give(be);
	}
	return r;
}

/* ---- controller-level requests (02 §3.1) ---------------------------------------------------------------- */

IOReturn AnxWiFiController::getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *d)
{
	/* these come through dedicated controller slots, not the interface thunk that logs requests */
	static bool seen; if (!seen) { seen = true; ALOG("request get 43 DRIVER_VERSION (first)"); }
	bzero(d, sizeof *d);
	d->version = 1;
	d->string_len = (uint16_t)strlcpy(d->string, "AnxWiFi80211 0.1 (clean room)", sizeof d->string);
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *d)
{
	/* these come through dedicated controller slots, not the interface thunk that logs requests */
	static bool seen; if (!seen) { seen = true; ALOG("request get 44 HARDWARE_VERSION (first)"); }
	bzero(d, sizeof *d);
	d->version = 1;
	snprintf(d->string, sizeof d->string, "%s, firmware %s", caps.chip, caps.firmware);
	d->string_len = (uint16_t)strlen(d->string);
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *d)
{
	/* these come through dedicated controller slots, not the interface thunk that logs requests */
	static bool seen; if (!seen) { seen = true; ALOG("request get 12 CARD_CAPABILITIES (first)"); }
	bzero(d, sizeof *d);
	d->version = 1;
	/* 02 §3.3: WEP, AES, AES-CCM, PM, WPA2, WPA, WME, TSN, (dual band), scan-done event, HE.
	 * 73: one scan for a list of names (AnxScanPlan). Found by trying: without it Apple80211 refuses every such scan
	 * with -3903 and never asks us. Auto-join scans that way for the known networks, so after the access point had
	 * been away macOS came back late or not at all. */
	static const int bits[] = { 0, 2, 3, 6, 14, 15, 17, 21, 46, 73, 143 };
	for (int b : bits)
		d->caps[b / 8] |= (uint8_t)(1 << (b % 8));
	if (caps.bands & (1 << kWiFiBand5GHz))
		d->caps[29 / 8] |= 1 << (29 % 8);
	/* protected management frames (802.11w). Never announced for a card whose driver does not check them */
	if (caps.flags & kCapProtectedMgmt)
		d->caps[52 / 8] |= 1 << (52 % 8);
	/* WPA3-Personal: only a driver that does the authentication itself, so far Intel's (off with anxwifi_sae=0) */
	if ((caps.securities & kWiFiSecWPA3SAE) && (caps.flags & kCapProtectedMgmt))
		d->caps[75 / 8] |= 1 << (75 % 8);
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::getPOWER(IO80211SkywalkInterface *, apple80211_power_data *d)
{
	/* these come through dedicated controller slots, not the interface thunk that logs requests */
	static bool seen; if (!seen) { seen = true; ALOG("request get 19 POWER (first)"); }
	bzero(d, sizeof *d);
	d->version = 1;
	d->num_radios = 1;
	d->power_state[0] = radioOn ? 1 : 0;
	return kIOReturnSuccess;
}

void AnxWiFiController::postDriverAvailable(bool up)
{
	anx_ev_driver_available e;
	bzero(&e, sizeof e);
	e.kind = 3;
	e.available = up ? 1 : 0;
	e.reason = up ? 0xe0821803u : 0xe0821804u;
	iface->post(kEvDriverAvailable, &e, sizeof e);
}

IOReturn AnxWiFiController::setPOWER(IO80211SkywalkInterface *, apple80211_power_data *d)
{
	bool on = d->power_state[0] != 0;
	ALOG("setPOWER %d (was %d)", on, radioOn);
	if (going || !be)
		return kAnxError;
	waitForInterfaceName(nullptr);
	if (on == radioOn) {
		/* 06 §8.5: airportd publishes its interface state only on 55/1, so answer every set POWER with them */
		postDriverAvailable(radioOn);
		iface->post(kEvPowerChanged, nullptr, 0);
		return kIOReturnSuccess;
	}
	if (!on) {
		/* 05 §2 mirror / 03 §4.8: leave, radio off, 55 {0}, 1 */
		if (scanActive) {
			be->abortScan();
			uint32_t st = (uint32_t)kAnxAborted;
			scanActive = false;
			iface->post(kEvScanDone, &st, sizeof st);
		}
		if (looking)
			be->abortScan();
		back.left();
		if (phase != kIdle) {
			leaving = true;
			be->disconnect(3);
			if (phase == kConnected) {
				anx_ev_link_status l;
				bzero(&l, sizeof l);
				memcpy(l.bssid, joinBssid, 6);
				l.reason = 9;
				iface->post(kEvLinkStatus, &l, sizeof l);
			}
			phase = kIdle;
		}
		iface->disableDatapath();   /* 04 §3.6 step 7: before the radio goes down */
		radioOn = false;
		postDriverAvailable(false);
	} else {
		/* the firmware stays loaded while "off" (07 §5); on = accept scans and joins again */
		restartFails = 0;
		shortRuns.anew();
		if (!be->isPoweredOn()) {
			int r = be->powerOn();
			if (r) {
				radioOn = true;         /* wanted: wifiRadioBlocked(0) starts it, or the next try */
				if (r != kWiFiErrRadioOff) {
					ALOG("the card did not start (%d)", r);
					startFailed();
				}
				return kIOReturnSuccess;
			}
		}
		radioOn = true;
		radioIsUp();
	}
	iface->post(kEvPowerChanged, nullptr, 0);
	/* 03 §1.0a: these are dropped silently if airportd's event pipe isn't open yet; say it again shortly */
	repostTimer->setTimeoutMS(3000);
	return kIOReturnSuccess;
}

/*
 * 06 §8.5 step 1: CoreWiFi adopts the interface when a matching pass of it ends with both IO80211InterfaceRole and
 * IOInterfaceName present. IOInterfaceName is written by Skywalk's BSD client after the last pass we saw (runs
 * clean-m8/i2: wdutil showed no interface), so run one more pass once the name is there.
 */
void AnxWiFiController::waitForInterfaceName(IOTimerEventSource *)
{
	if (!iface || reregistered)
		return;
	if (iface->getProperty("IOInterfaceName")) {
		ALOG("interface named after %u s; registering it again for a final matching pass", nameWaits);
		reregistered = true;
		iface->registerService();
		return;
	}
	if (++nameWaits < 600)
		nameTimer->setTimeoutMS(1000);
	else
		ALOG("IOInterfaceName never appeared on the interface");
}

void AnxWiFiController::repostPowerState(IOTimerEventSource *)
{
	/* queued events may be posted from the work loop (03 §1.0) */
	ALOG("re-posting 55 {%d} and 1", radioOn);
	postDriverAvailable(radioOn);
	iface->post(kEvPowerChanged, nullptr, 0);
}

IOReturn AnxWiFiController::getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *d)
{
	bzero(d, sizeof *d);
	d->version = 1;
	memcpy(d->cc, country, 2);
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *d)
{
	if (d->cc[0] >= 'A' && d->cc[0] <= 'Z' && d->cc[1] >= 'A' && d->cc[1] <= 'Z') {
		country[0] = d->cc[0];
		country[1] = d->cc[1];
		/* macOS knows where it is: the backend applies that country's radio rules (wifi_backend.h 1.5). "ZZ" and "XZ"
		 * are no countries but the world: what we said ourselves comes back here too */
		bool world = (country[0] == 'Z' && country[1] == 'Z') || country[0] == 'X';
		if (be && !mockBackend)
			ALOG("country %c%c from macOS: backend %d", country[0], country[1], be->setCountry(world ? "00" : country));
	}
	return kIOReturnSuccess;
}

/* ---- channel lists ------------------------------------------------------------------------------------------ */

void AnxWiFiController::channelList(uint8_t *out, int *n) const
{
	int k = 0;
	for (uint8_t c = 1; c <= 13; c++) out[k++] = c;
	if (caps.bands & (1 << kWiFiBand5GHz)) {
		static const uint8_t ch5[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128,
		                               132, 136, 140, 144, 149, 153, 157, 161, 165 };
		for (uint8_t c : ch5) out[k++] = c;
	}
	*n = k;
}

IOReturn AnxWiFiController::reqChannelsInfo(apple80211ChannelInfo *d)
{
	bzero(d, sizeof *d);
	uint8_t ch[64];
	int n;
	channelList(ch, &n);
	for (int i = 0; i < n; i++)
		d->e[i].chanspec = anx_chanspec20(ch[i]);
	d->count = (uint16_t)n;
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::reqSupportedChannels(apple80211_sup_channel_data *d)
{
	uint8_t ch[64];
	int n;
	channelList(ch, &n);
	d->version = 1;
	d->count = (uint32_t)n;
	for (int i = 0; i < n; i++) {
		d->ch[i].version = 1;
		d->ch[i].channel = ch[i];
		d->ch[i].flags = kChan20MHz | (ch[i] > 14 ? kChan5GHz : kChan2GHz) |
		    ((ch[i] >= 52 && ch[i] <= 144) ? kChanDFS : 0);
	}
	return kIOReturnSuccess;
}

/* 02 §3.7: a header and parallel 400-element arrays (not a list of apple80211_channel entries). Only diagnostics
 * and airportd's per-scan usage report read it; the channel number and the 6 GHz byte must be right. */
IOReturn AnxWiFiController::reqChannelsInfo207(uint8_t *b)
{
	uint8_t ch[64];
	int n;
	channelList(ch, &n);
	bzero(b + 4, 0x2720 - 4);
	*(uint32_t *)b = 1;
	memcpy(b + 0x008, country, 2);
	*(uint16_t *)(b + 0x00c) = (uint16_t)n;
	for (int i = 0; i < n; i++) {
		uint8_t c = ch[i];
		bool dfs = c >= 52 && c <= 144;
		((uint16_t *)(b + 0x00e))[i] = anx_chanspec20(c);
		b[0x32e + i] = c;
		b[0x64e + i] = dfs ? 1 : 0;
		b[0x7de + i] = dfs ? 1 : 0;
		/* the backend only uses 20 MHz channels, so all width bytes stay 0 (02 §3.7 width rule) */
	}
	return kIOReturnSuccess;
}

/* ---- scan (02 §4.3, 05 §3) ---------------------------------------------------------------------------------- */

IOReturn AnxWiFiController::reqScan(const uint8_t *d)
{
	if (!radioOn)
		return kAnxNotReady;
	if (scanActive)
		return kAnxBusy;
	WiFiScanRequest &q = scanReq;
	bzero(&q, sizeof q);
	uint32_t nch = *(const uint32_t *)(d + kSR_ChanCount);
	if (nch && nch <= kWiFiMaxScanChannels) {
		const apple80211_channel *c = (const apple80211_channel *)(d + kSR_Channels);
		for (uint32_t i = 0; i < nch; i++)
			q.channels[i] = (uint8_t)c[i].channel;
		q.nChannels = (uint8_t)nch;
	}
	q.passive = *(const uint32_t *)(d + kSR_ScanType) == 2;
	const uint8_t *name;
	q.ssidLen = scanPlan.begin(d + kSR_SSID, *(const uint32_t *)(d + kSR_SSIDLen), d + kSR_SSIDList,
	    *(const uint32_t *)(d + kSR_SSIDCount), q.passive, uptimeMs(), &name);
	if (q.ssidLen)
		memcpy(q.ssid, name, q.ssidLen);
	back.lead(&q, uptimeMs());
	if (phase == kIdle)
		stationMac.give(be);
	int r = be->startScan(q);
	scanWaits = r == kWiFiErrBusy && looking;
	if (scanWaits)
		r = 0;          /* our own look: a fraction of a second, or a few for all channels */
	else if (!r) {
		looking = false;
		back.begin();
	}
	ALOG("WCL scan: %u channels (%u %u %u ...), name %u bytes, %u names, type %u -> %d", nch, q.channels[0],
	    q.channels[1], q.channels[2], q.ssidLen, scanPlan.n, *(const uint32_t *)(d + kSR_ScanType), r);
	if (r == kWiFiErrBusy)
		return kAnxBusy;
	if (r)
		return kAnxError;
	scanActive = true;
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::reqScanAbort()
{
	if (!scanActive)
		return kIOReturnSuccess;
	be->abortScan();
	back.cut();
	scanActive = false;
	uint32_t st = (uint32_t)kAnxAborted;
	iface->post(kEvScanDone, &st, sizeof st);
	return kIOReturnSuccess;
}

/* ---- join (02 §4.5, 05 §4-5) ---------------------------------------------------------------------------- */

IOReturn AnxWiFiController::reqAssociate(const uint8_t *d)
{
	if (!radioOn)
		return kAnxNotReady;
	uint32_t authUpper = *(const uint32_t *)(d + kAC_AuthUpper);
	uint32_t ssidLen = *(const uint32_t *)(d + kAC_SSIDLen);
	const apple80211_key *key = (const apple80211_key *)(d + kAC_Key);
	const uint8_t *cand = d + kAC_Cands;
	uint32_t ncand = *(const uint32_t *)(d + kAC_CandCount);
	if (ssidLen == 0 || ssidLen > 32 || ncand == 0)
		return kAnxBadArgument;
	WiFiJoinParams p;
	bzero(&p, sizeof p);
	memcpy(p.ssid, d + kAC_SSID, ssidLen);
	p.ssidLen = (uint8_t)ssidLen;
	memcpy(p.bssid, cand + 4, 6);
	p.channel = anx_chanspec_channel(*(const uint16_t *)(cand + 0x10));
	if (authUpper == kAuthUpperNone) {
		p.security = kWiFiSecOpen;
	} else if (authUpper == kAuthUpperWPA2PSK || authUpper == kAuthUpperWPAPSK) {
		/* 63 characters end before the RSN element (kAC_RSNIELen) */
		if (!anxJoinKeyPSK(p, key->cipher, key->key_len, key->key, *(const uint32_t *)(d + kAC_PMKLen), d + kAC_PMK)) {
			ALOG("WCL_ASSOCIATE: no usable key for a WPA2 network (cipher %u len %u)", key->cipher, key->key_len);
			return kAnxBadArgument;
		}
		p.security = kWiFiSecWPA2PSK;
	} else if (authUpper == kAuthUpperWPA3SAE && (caps.securities & kWiFiSecWPA3SAE)) {
		if (!anxJoinPasswordSAE(p, key->cipher, key->key_len, key->key)) {
			ALOG("WCL_ASSOCIATE: no usable password for a WPA3 network (cipher %u len %u)", key->cipher, key->key_len);
			return kAnxBadArgument;
		}
		p.security = kWiFiSecWPA3SAE;
	} else {
		ALOG("WCL_ASSOCIATE: auth_upper 0x%x not supported", authUpper);
		return kAnxUnsupported;
	}
	ALOG("WCL_ASSOCIATE name %u bytes, ch %u auth_upper 0x%x rsn_ie %u bytes", (unsigned)ssidLen, p.channel, authUpper, *(const uint16_t *)(d + kAC_RSNIELen));
	if (scanActive)
		reqScanAbort();
	else if (looking)
		be->abortScan();
	back.cut();
	leaving = false;
	if (int e = giveStationMac()) {
		ALOG("no join: the card does not take the station address (%d)", e);
		anxWipe(p.passphrase, sizeof p.passphrase);
		anxWipe(p.pmk, sizeof p.pmk);
		return e == kWiFiErrBusy ? kAnxBusy : kAnxError;
	}
	int r = be->join(p);
	for (int i = 0; i < 20 && r == kWiFiErrBusy && looking; i++) {  /* the card has not even begun our look yet */
		IOSleep(5);
		r = be->join(p);
	}
	anxWipe(p.passphrase, sizeof p.passphrase);     /* the backend has its own copy */
	anxWipe(p.pmk, sizeof p.pmk);
	if (r) {
		ALOG("backend join refused (%d)", r);
		return r == kWiFiErrBusy ? kAnxBusy : kAnxError;
	}
	memcpy(joinBssid, p.bssid, 6);
	memcpy(joinName, p.ssid, sizeof joinName);
	joinNameLen = p.ssidLen;
	joinSecured = p.security != kWiFiSecOpen;
	joinSAE = p.security == kWiFiSecWPA3SAE;
	joinBegins();
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::reqLeave(const uint8_t *d, bool abort)
{
	ALOG("%s (phase %d)", abort ? "WCL_JOIN_ABORT" : "WCL_LEAVE_NETWORK", phase);
	if (testJoined && !abort) {
		/* WCL leaves a link it didn't make (run clean-t1); keep the test hook's link so the data path can be tested */
		ALOG("test hook: keeping the link despite WCL_LEAVE_NETWORK");
		return kIOReturnSuccess;
	}
	if (phase == kConnected)
		back.left();
	if (phase != kIdle) {
		leaving = true;
		uint16_t reason = d && !abort ? *(const uint16_t *)(d + kLN_IEEEReason) : 3;
		be->disconnect(reason ? reason : 3);
		joinTimer->cancelTimeout();
		phase = kIdle;
		curChannel = 0;
	}
	if (abort)
		iface->post(kEvJoinAbortComplete, nullptr, 0);
	return kIOReturnSuccess;
}

IOReturn AnxWiFiController::reqBssInfo(uint8_t *d)
{
	Bss *b = phase != kIdle ? findBss(joinBssid) : nullptr;
	if (!b)
		return kAnxNotReady;
	WiFiLinkInfo li;
	be->getLinkInfo(&li);
	WiFiScanResult r = b->r;
	if (li.rssi)
		r.rssi = li.rssi;
	size_t n = b->iesLen > 0x800 ? 0x800 : b->iesLen;
	fillBeaconMeta((BeaconMetaData *)d, r, n);
	memcpy(d + sizeof(BeaconMetaData), b->ies, n);
	return kIOReturnSuccess;
}

/* ---- interface-level requests (02 §3.2, §4) -------------------------------------------------------------- */

IOReturn AnxWiFiController::infraRequest(bool isSet, int req, void *data)
{
	uint8_t *d = (uint8_t *)data;
	WiFiLinkInfo li;
	if (!isSet) {
		switch (req) {
		case 4: {     /* CHANNEL */
			apple80211_channel_data *c = (apple80211_channel_data *)d;
			uint8_t ch = curChannel ? curChannel : lastChannel;
			c->version = 1;
			c->channel.version = 1;
			c->channel.channel = ch;
			c->channel.flags = kChan20MHz | (ch > 14 ? kChan5GHz : kChan2GHz);
			return kIOReturnSuccess;
		}
		case 5: ((anx_u32_data *)d)->version = 1; ((anx_u32_data *)d)->value = powersave; return kIOReturnSuccess;
		case 7: {
			apple80211_txpower_data *t = (apple80211_txpower_data *)d;
			t->version = 1; t->unit = 1; t->value = 100;
			return kIOReturnSuccess;
		}
		case 8: {     /* RATE */
			if (phase != kConnected) return kAnxNotReady;
			apple80211_rate_data *r = (apple80211_rate_data *)d;
			be->getLinkInfo(&li);
			bzero(r, sizeof *r);
			r->version = 1; r->num_radios = 1;
			r->rate[0] = li.txRateKbps ? li.txRateKbps / 1000 : 54;
			return kIOReturnSuccess;
		}
		case 15: {    /* OP_MODE */
			anx_u32_data *o = (anx_u32_data *)d;
			o->version = 1;
			o->value = (phase == kConnected) ? 1 : 0;
			return kIOReturnSuccess;
		}
		case 16: {    /* RSSI */
			if (phase != kConnected) return (IOReturn)0xe0822403;
			apple80211_rssi_data *r = (apple80211_rssi_data *)d;
			be->getLinkInfo(&li);
			bzero(r, sizeof *r);
			r->version = 1; r->num_radios = 1;
			r->rssi[0] = r->aggregate = r->rssi_ext[0] = r->aggregate_ext = li.rssi;
			return kIOReturnSuccess;
		}
		case 27: case 254: return reqSupportedChannels((apple80211_sup_channel_data *)d);
		case 207: return reqChannelsInfo207((uint8_t *)d);
		case 353: {
			if (phase != kConnected) return kAnxNotReady;
			((anx_u32_data *)d)->version = 1; ((anx_u32_data *)d)->value = 1;
			return kIOReturnSuccess;
		}
		case 359: {   /* HW_ADDR */
			apple80211_hw_mac_address *h = (apple80211_hw_mac_address *)d;
			h->version = 1;
			memcpy(h->mac, caps.mac, 6);
			return kIOReturnSuccess;
		}
		case 449: return reqChannelsInfo((apple80211ChannelInfo *)d);
		case 433: return reqBssInfo(d);
		case 346:     /* 02 §4.11: macOS looks whether the network hides its name; asked three times after a join */
			if (phase == kIdle || !beacon.answer(d, joinBssid)) return kAnxUnsupported;
			ALOG("last beacon: %u bytes, name of %u bytes", beacon.len, d[4 + 36] ? 0 : d[4 + 37]);
			return kIOReturnSuccess;
		case 434: {   /* 02 §4.12: running totals of the station interface; we keep no per-AC split */
			if (phase == kIdle || !iface) return kAnxNotReady;
			anx_wcl_traffic_counters *t = (anx_wcl_traffic_counters *)d;
			bzero(t, sizeof *t);
			t->infra_tx = iface->txPkts;
			t->infra_rx = iface->rxPkts;
			uint64_t ns;
			absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
			t->timestamp_ns = ns;
			return kIOReturnSuccess;
		}
		case 460: {
			/* 02 §4.9: an error makes WCL leave at once; contents only feed reporting. Legacy rates of an
			 * open 2.4 GHz BSS, no HT/VHT/HE/EHT reported, no own RSN IE for open networks. */
			if (phase == kIdle) return kAnxNotReady;
			bzero(d, 0x224);
			static const uint32_t rates[] = { 1, 2, 5, 11, 6, 9, 12, 18, 24, 36, 48, 54 };
			*(uint16_t *)(d + 0x004) = (uint16_t)(sizeof rates / sizeof rates[0]);
			for (unsigned i = 0; i < sizeof rates / sizeof rates[0]; i++) {
				*(uint32_t *)(d + 0x008 + 12 * i + 4) = rates[i];
				*(uint32_t *)(d + 0x008 + 12 * i + 8) = i < 4 ? 1 : 0;
			}
			*(uint16_t *)(d + 0x0d0) = 0xffff;
			*(uint16_t *)(d + 0x0d8) = 0xffff;
			*(uint16_t *)(d + 0x0e0) = 0xffff;
			return kIOReturnSuccess;
		}
		default: return kAnxUnsupported;
		}
	}
	switch (req) {
	case 3:       /* CIPHER_KEY: PSK keys come in WCL_ASSOCIATE; 802.1X is not supported by the backend yet */
		return kIOReturnSuccess;
	case 5: powersave = ((anx_u32_data *)d)->value; return kIOReturnSuccess;
	case 441: return reqScan(d);
	case 435: return reqScanAbort();
	case 442: return reqAssociate(d);
	case 425: return reqLeave(d, false);
	case 438: return reqLeave(d, true);
	case 446: case 444: case 89: case 372: case 392: case 489: case 510: case 504: case 512:
	case 502:     /* WCL_UPDATE_FAST_LANE: must return 0 or WCL leaves (02 §4.10) */
		return kIOReturnSuccess;
	/* 02 §3.6: optional requests airportd and WCL send after power-on; accepting them is harmless */
	case 469: case 575: case 363: case 85: case 476: case 477: case 428: case 430:
		return kIOReturnSuccess;
	default:
		return kAnxUnsupported;
	}
}
