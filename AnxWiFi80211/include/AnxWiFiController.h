/*
 * AnxWiFiController: the IO80211Controller subclass (07 §6). Owns the work queue, the CoreCapture objects, the
 * chip backend (wifi_backend.h) and the scan/join/link state machines; answers the controller-level requests and,
 * through AnxStaInterface's thunks, the interface-level ones; posts the events of 03.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "anx_abi_gen.h"
#include "wifi_backend.h"
#include "anx_scan_plan.h"
#include "anx_station_mac.h"
#include "anx_back_to_strong.h"
#include "anx_beacon.h"
#include "anx_restart.h"
#include "../../shared/start_again.h"

class AnxStaInterface;
class AnxWiFiController;

/*
 * AnxWiFiBus: our "bus object" (07 §1-2). It matches the PCI device, creates the IO80211WorkQueue and returns it
 * from getWorkLoop(); the controller matches on it. Needed because IONetworkController::start applies a thread
 * policy to the controller's work loop thread whenever that work loop differs from the provider's, and the
 * IO80211WorkQueue reports no thread (seen: panic in ml_thread_policy, run clean-m1; SPEC-QUESTIONS Q6).
 */
class AnxWiFiBus : public IOService {
	OSDeclareDefaultStructors(AnxWiFiBus)
public:
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void detach(IOService *provider) override;
	void free() override;
	IOWorkLoop *getWorkLoop() const override { return (IOWorkLoop *)wq; }
	/* The controller's CoreCapture pipes keep us open for as long as it needs them: see createCoreCapture() */
	bool handleOpen(IOService *forClient, IOOptionBits options, void *arg) override;
	void handleClose(IOService *forClient, IOOptionBits options) override;
	bool handleIsOpen(const IOService *forClient) const override;
	IOPCIDevice *pci = nullptr;
	IO80211WorkQueue *wq = nullptr;
private:
	IOService *user[2] = {};
};

#define ALOG(fmt, ...) IOLog("AnxWiFi80211: " fmt "\n", ##__VA_ARGS__)

/* backend callbacks arrive on the backend's threads: queue them for the work loop */
class AnxBackendClient : public anxwifi::WiFiBackendClient {
public:
	AnxWiFiController *ctl = nullptr;
	void wifiScanResult(const anxwifi::WiFiScanResult &r) override;
	void wifiScanDone(int status) override;
	void wifiLinkChanged(uint32_t state, int reason) override;
	void wifiRxPacket(const uint8_t *frame, size_t len) override;
	void wifiFatalError(int code) override;
	void wifiRadioBlocked(int why) override;
	void wifiBeacon(const uint8_t *frame, size_t len) override;
};

class AnxWiFiController : public IO80211Controller {
	OSDeclareDefaultStructors(AnxWiFiController)
	friend class AnxBackendClient;
public:
	/* IOService / IONetworkController */
	bool init(OSDictionary *dict) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;
	const OSString *newVendorString() const override { return OSString::withCString("Anathema"); }
	const OSString *newModelString() const override { return OSString::withCString("Wi-Fi (IO80211 clean front end)"); }

	/* IO80211Controller (01 §4) */
	int isCommandProhibited(int request) override { return 0; }
	bool createWorkQueue() override;
	IO80211WorkQueue *getWorkQueue() const override { return wq; }
	IOReturn handleCardSpecific(IO80211SkywalkInterface *, unsigned long, void *, bool) override { return kAnxUnsupported; }
	IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *iface, apple80211_version_data *d) override;
	IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *iface, apple80211_version_data *d) override;
	IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *iface, apple80211_capability_data *d) override;
	IOReturn getPOWER(IO80211SkywalkInterface *iface, apple80211_power_data *d) override;
	IOReturn setPOWER(IO80211SkywalkInterface *iface, apple80211_power_data *d) override;
	IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *iface, apple80211_country_code_data *d) override;
	IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *iface, apple80211_country_code_data *d) override;
	IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *) override { return kAnxUnsupported; }
	CCLogStream *getLogger() const override { return (CCLogStream *)logStream; }
	IO80211FaultReporter *getFaultReporterFromDriver() override;

	/* from AnxStaInterface */
	IOReturn infraRequest(bool isSet, int request, void *data);
	IOReturn setStationMac(const uint8_t *mac);
	int giveStationMac();
	void linkStateUpdate(const apple80211_wcl_update_link_state *d);
	int backendTx(const void *frame, size_t len) { return be ? be->send(frame, len) : -1; }
	bool testLinkHeld() const { return testJoined && phase == kConnected; }
	IOWorkLoop *workQueue() const { return (IOWorkLoop *)wq; }
	bool radioIsOn() const { return radioOn; }
	bool portOpenFor(const uint8_t *frame, size_t len) const;
	/* 49 {1} is handled synchronously by WCL: post it in the gate, off the work-loop thread (03 §1.0) */
	void postResetInterface();
	IOReturn postResetGated();
	IOReturn testLinkUpGated();
	IOReturn reqChannelsInfo207(uint8_t *b);
	static void testLinkUpCall(void *self, void *);

private:
	/* events from the backend threads */
	enum EvKind : uint8_t { kEvqScanResult, kEvqScanDone, kEvqLink, kEvqRx, kEvqFatal, kEvqBlocked, kEvqBeacon };
	struct EvSlot {
		uint8_t kind;
		int32_t a;
		uint32_t b;
		uint16_t len;
		anxwifi::WiFiScanResult sr;
		uint8_t data[2304];
	};
	static constexpr uint32_t kEvSlots = 256;
	bool evPush(uint8_t kind, int32_t a, uint32_t b, const void *data, size_t len, const anxwifi::WiFiScanResult *sr);
	void drain(IOInterruptEventSource *, int);
	IOReturn drainGated();
	IOReturn joinTimeoutGated();
	void repostPowerState(IOTimerEventSource *);
	void waitForInterfaceName(IOTimerEventSource *);
	void onScanResult(const anxwifi::WiFiScanResult &r, const uint8_t *ies, size_t iesLen);
	void onScanDone(int status);
	void onLink(uint32_t state, int reason);
	void joinBegins();
	void backLook();
	void backMove();
	void joinTimeout(IOTimerEventSource *);
	void testJoin(IOTimerEventSource *);
	void lqmTick(IOTimerEventSource *);
	void lqmStart();

	IOReturn reqChannelsInfo(apple80211ChannelInfo *d);
	IOReturn reqScan(const uint8_t *d);
	IOReturn reqScanAbort();
	IOReturn reqAssociate(const uint8_t *d);
	IOReturn reqLeave(const uint8_t *d, bool abort);
	IOReturn reqBssInfo(uint8_t *d);
	IOReturn reqSupportedChannels(apple80211_sup_channel_data *d);
	void postJoinFailure(uint16_t status, int linkDownReason);
	void postDriverAvailable(bool up);
	bool createCoreCapture();
	void stopCoreCapture();
	void channelList(uint8_t *out, int *n) const;

	AnxWiFiBus *bus = nullptr;
	IOTimerEventSource *repostTimer = nullptr;
	IOTimerEventSource *nameTimer = nullptr;
	uint32_t nameWaits = 0;
	bool reregistered = false;
	bool mockBackend = false;
	AnxStationMac stationMac;
	IOPCIDevice *pci = nullptr;
	IO80211WorkQueue *wq = nullptr;
	CCPipe *logPipe = nullptr, *dataPipe = nullptr;
	CCStream *logStream = nullptr, *dataStream = nullptr;
	CCFaultReporter *faultReporter = nullptr;
	IO80211FaultReporter *faultWrapper = nullptr;
	IOInterruptEventSource *evSource = nullptr;
	IOTimerEventSource *joinTimer = nullptr;
	/* event 39 every 5 s while connected (03 §3.15, 05 §4.2): without it WCL declares missed beacons after 60 s */
	IOTimerEventSource *lqmTimer = nullptr;
	IOTimerEventSource *restartTimer = nullptr;
	int restartFails = 0;
	AnxShortRuns shortRuns;
	bool startAgain = false;                /* start() failed for the card's sake */
	IOReturn quietGated();
	bool going = false;                     /* teardown() began: no handler starts anything any more */
	void restartLater(bool failed);
	void startFailed();
	void restartTick(IOTimerEventSource *t);
	void stopScan();
	void radioIsUp();
	anxwifi::WiFiStats lqmPrev{};
	uint32_t lqmCount = 0;
	bool logStarted = false, dataStarted = false;   /* the CoreCapture pipes */
	/* how far start() got, for teardown() */
	bool baseStarted = false, ifaceAttached = false, ifaceInFamily = false, ifaceStarted = false;
	void teardown(IOService *provider);
	IOTimerEventSource *testTimer = nullptr;   /* boot-arg anx80211_testjoin only */
	char testJoinArg[100] = {};
	void *testCall = nullptr;                  /* thread_call_t for the test hook's link-up */
	bool testJoined = false;                   /* the test hook's link: WCL did not ask for it */
	AnxStaInterface *iface = nullptr;
	anxwifi::WiFiBackend *be = nullptr;
	AnxBackendClient client;
	anxwifi::WiFiCapabilities caps{};
	bool useMock = false;

	IOLock *evLock = nullptr;
	EvSlot *ring = nullptr;
	uint32_t ringHead = 0, ringTail = 0, ringDropped = 0;

	/* state (work loop only) */
	bool radioOn = false;
	bool scanActive = false;
	AnxScanPlan scanPlan{};              /* the names macOS asked for, and which scan of the card comes next */
	anxwifi::WiFiScanRequest scanReq{};
	bool scanWaits = false;              /* with scanActive: it starts when our own look has ended */
	/* back to the stronger access point (anx_back_to_strong.h): our own scan runs; the link is being given up for it */
	AnxBackToStrong back;
	bool looking = false, moving = false;
	uint64_t lookingMs = 0, movingMs = 0;
	enum JoinPhase { kIdle, kJoining, kAssociated, kConnected } phase = kIdle;
	bool joinSecured = false, joinSAE = false, sent211 = false, leaving = false;
	uint32_t backendLink = 0;       /* what the card's driver said last (kLinkDown: 0) */
	bool oldLink = false;           /* it has not yet said that the link before this join is down */
	uint8_t joinBssid[6] = {}, joinName[32] = {}, joinNameLen = 0;
	AnxBeacon beacon{};                  /* the last one of the network we are in, for request 346 */
	uint8_t curChannel = 0, lastChannel = 6;
	char country[3] = { 'Z', 'Z', 0 };   /* what macOS set; until then the world (02 §3, request 51): never a guess */
	uint32_t powersave = 0;

	struct Bss {
		bool valid;
		anxwifi::WiFiScanResult r;
		uint16_t iesLen;
		uint32_t seen;
		uint8_t ies[0x800];
	};
	static constexpr int kMaxBss = 128;	/* a block of flats shows dozens: the one being joined must stay */
	uint32_t bssSeen = 0;	/* counts scan results, for the age of an entry */
	Bss *bss = nullptr;
	Bss *findBss(const uint8_t *bssid);
};
