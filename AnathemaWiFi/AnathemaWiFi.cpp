/*
 * AnathemaWiFi: the Ethernet-style front end of the Anathema Wi-Fi driver. It presents the Wi-Fi card as an
 * IOEthernetController (en1), so DHCP and traffic work without IO80211Family, and drives the chip backend through
 * include/wifi_backend.h. The network to join comes from the boot-args:
 *     anxwifi_ssid=NAME   [anxwifi_psk=PASSPHRASE]     (no psk: an open network)
 *     anxwifi_extsup=1    the front end runs the WPA2 key agreement itself, through the backend's external
 *                         supplicant interface (EAPOL up through wifiRxPacket, replies down through tx(), keys
 *                         through setKey()), as an IO80211 front end with a userspace supplicant would
 * Link status follows the backend's link state.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLocks.h>
#include "include/wifi_backend.h"
#include "include/anx_restart.h"
#include "src/wpa/wpa.h"
#include "../shared/fw_file.h"
#include "../shared/start_again.h"
#include "../shared/pci_again.h"
#include <sys/random.h>

extern "C" {
int anx_sysctl_register(const char *ssid, int anybody);
extern int anx_ctl_wpa3;
void anx_sysctl_unregister(void);
int anx_ctl_status(char *buf, size_t len);
int anx_ctl_scan_results(char *buf, size_t len);
int anx_ctl_scan_start(void);
int anx_ctl_join(const char *ssid, const char *psk);
int anx_ctl_power(int on);
int anx_ctl_powered(void);
int anx_ctl_mac(char *buf, size_t len);
int anx_ctl_set_mac(const char *text);
int anx_ctl_country(char *buf, size_t len);
int anx_ctl_set_country(const char *text);
}

#define LOG(fmt, ...) IOLog("AnathemaWiFi: " fmt "\n", ##__VA_ARGS__)

static bool parseMac(const char *t, uint8_t m[6]);
using namespace anxwifi;

class AnathemaWiFi;

/* the backend's callbacks land here and are passed to the controller */
class AnxWiFiClient : public WiFiBackendClient {
public:
	AnathemaWiFi *ctl = nullptr;
	void wifiScanResult(const WiFiScanResult &r) override;
	void wifiScanDone(int status) override;
	void wifiLinkChanged(uint32_t state, int reason) override;
	void wifiRxPacket(const uint8_t *frame, size_t len) override;
	void wifiFatalError(int code) override;
	void wifiRadioBlocked(int why) override;
	void wifiTxSpace() override;
};

class AnathemaWiFi : public IOEthernetController {
	OSDeclareDefaultStructors(AnathemaWiFi)
public:
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {     // the card is gone: IOKit calls stop() only once nobody holds the device open any more
		if (provider == pci && provider->isOpen(this)) provider->close(this);
		return IOEthernetController::didTerminate(provider, options, defer);
	}
	void detach(IOService *provider) override {     // unloaded by hand: the next load must find the card (shared/pci_again.h)
		IOEthernetController::detach(provider);
		anaPCIAgain(this, provider);
	}
	void free() override;
	bool createWorkLoop() override;
	IOWorkLoop *getWorkLoop() const override;
	IOOutputQueue *createOutputQueue() override;
	bool configureInterface(IONetworkInterface *netif) override;
	IOReturn enable(IONetworkInterface *netif) override;
	IOReturn disable(IONetworkInterface *netif) override;
	UInt32 outputPacket(mbuf_t m, void *param) override;
	IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
	IOReturn setHardwareAddress(const IOEthernetAddress *addr) override;
	IOReturn applyMac(void *mac, void *setLladdr);
	int ctlSetMac(const char *text);
	int ctlSetCountry(const char *text);
	char country[3] = { '0', '0', 0 };   /* what the user said, "00": nobody did */
	IOReturn setPromiscuousMode(bool active) override { return kIOReturnSuccess; }
	IOReturn setMulticastMode(bool active) override { return kIOReturnSuccess; }
	IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override { return kIOReturnSuccess; }
	IOReturn selectMedium(const IONetworkMedium *medium) override { setSelectedMedium(medium); return kIOReturnSuccess; }
	/* the first word of the chip's name: "Intel", "MediaTek", ... */
	const OSString *newVendorString() const override
	{
		char s[sizeof caps.chip];
		strlcpy(s, caps.chip[0] ? caps.chip : "Wi-Fi", sizeof s);
		for (char *c = s; *c; c++)
			if (*c == ' ')
				*c = 0;
		return OSString::withCString(s);
	}
	/* the chip the backend found, e.g. "Wi-Fi 6 AX201 (Anathema)" (asked for in attachInterface, after caps) */
	const OSString *newModelString() const override
	{
		char s[sizeof caps.chip + 16];
		const char *c = caps.chip;
		if (!strncmp(c, "Intel ", 6))
			c += 6;
		snprintf(s, sizeof s, "%s (Anathema)", *c ? c : "Wi-Fi");
		return OSString::withCString(s);
	}

	void linkChanged(uint32_t state, int reason);
	void rxPacket(const uint8_t *frame, size_t len);
	void joinTick(IOTimerEventSource *t);
	void eapolTick(IOTimerEventSource *t);
	void setupExtSup();
	void scanResult(const WiFiScanResult &r);
	void fatalError(int code);
	void radioBlocked(int why);
	void txSpace()
	{
		txWakes++;
		if (queue)
			queue->service(IOBasicOutputQueue::kServiceAsync);
	}
	void scanDone(int status);
	/* the sysctl hooks (anx_sysctl.c) */
	int ctlStatus(char *buf, size_t len);
	int ctlScanResults(char *buf, size_t len);
	int ctlScanStart();
	int ctlJoin(const char *ssid, const char *psk);
	IOReturn applyJoin(const char *ssid, const char *psk);
	IOReturn applyPower(void *on);
	int ctlPower(int on);
	bool ctlPowered() const { return be && be->isPoweredOn(); }
	const uint8_t *currentMac() const { return caps.mac; }

private:
	IOPCIDevice *pci = nullptr;
	IOWorkLoop *workLoop = nullptr;
	IOEthernetInterface *netif = nullptr;
	IOOutputQueue *queue = nullptr;
	IONetworkStats *netStats = nullptr;
	OSDictionary *media = nullptr;
	const IONetworkMedium *medium = nullptr;
	IOTimerEventSource *joinTimer = nullptr;
	/* external supplicant test mode (anxwifi_extsup=1): EAPOL frames queued by rxPacket, run by eapolTick on our
	 * work loop (setKey blocks, so it cannot run in the backend's callback) */
	bool extSup = false;
	struct anx_wpa sup = {};
	IOTimerEventSource *eapolTimer = nullptr;
	IOLock *eapolLock = nullptr;
	struct EapolFrame { uint16_t len; uint8_t data[512]; };
	EapolFrame eapolQ[4] = {};
	uint32_t eapolHead = 0, eapolTail = 0;
	volatile bool supReset = false;
	uint8_t supAA[6] = {};
	uint8_t supRsn[2 + 255];              /* that AP's RSN element, from the scan */
	uint16_t supRsnLen = 0;
	WiFiBackend *be = nullptr;
	AnxWiFiClient client;
	WiFiCapabilities caps{};
	WiFiJoinParams joinParams{};
	bool haveJoin = false, enabled = false;
	volatile bool linkUp = false;
	volatile bool joining = false;
	uint32_t joinAttempts = 0;
	bool startAgain = false;              /* start() failed for the card's sake */
	/* what the backend's control thread reports, for joinTick: the running card failed / the card may run again */
	volatile bool cardFailed = false, cardMayRun = false;
	bool powerWanted = true;              /* off: switched off by the user */
	uint64_t restartAt = 0;               /* when the stopped card is started again, uptime in ms; 0 = it is not */
	AnxShortRuns shortRuns;
	int restartFails = 0;
	void startFailed();
	uint32_t recoveries = 0;
	volatile uint32_t txStalls = 0, txWakes = 0;   /* TX ring full (output queue stalled), restarts */
	uint64_t joinStarted = 0;
	uint8_t txBuf[2048];
	/* the networks seen (every scan result and beacon the backend reports), for net.anxwifi.scan */
	struct Seen { WiFiScanResult r; uint64_t at; bool valid; uint8_t rsn[2 + 255]; uint16_t rsnLen; };
	static constexpr int kMaxSeen = 128;
	Seen seen[kMaxSeen] = {};
	IOLock *seenLock = nullptr;
	uint32_t scansDone = 0;
	bool sysctlUp = false;
};

static AnathemaWiFi *gAnxCtl;

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaWiFi, IOEthernetController)

void AnxWiFiClient::wifiScanResult(const WiFiScanResult &r) { ctl->scanResult(r); }
void AnxWiFiClient::wifiScanDone(int status) { ctl->scanDone(status); }
void AnxWiFiClient::wifiLinkChanged(uint32_t state, int reason) { ctl->linkChanged(state, reason); }
void AnxWiFiClient::wifiRxPacket(const uint8_t *frame, size_t len) { ctl->rxPacket(frame, len); }
void AnxWiFiClient::wifiFatalError(int code) { ctl->fatalError(code); }
void AnxWiFiClient::wifiRadioBlocked(int why) { ctl->radioBlocked(why); }
void AnxWiFiClient::wifiTxSpace() { ctl->txSpace(); }

bool AnathemaWiFi::createWorkLoop()
{
	if (!workLoop)
		workLoop = IOWorkLoop::workLoop();
	return workLoop != nullptr;
}

IOWorkLoop *AnathemaWiFi::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaWiFi::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 512); }

bool AnathemaWiFi::start(IOService *provider)
{
	pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci)
		return false;
	pci->retain();
	if (!super::start(provider))
		return false;
	if (!pci->open(this)) {
		LOG("cannot open the PCI device");
		goto fail;
	}
	if (pci->hasPCIPowerManagement(kPCIPMCD3Support))
		pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
	client.ctl = this;
	seenLock = IOLockAlloc();
	if (!seenLock)
		goto fail;
	be = anxwifi_backend_create(this, pci, &client);
	if (!be) {
		LOG("no backend for this device");
		startAgain = true;              /* a card that answers only ones has not even a chip number */
		goto fail;
	}
	/* the firmware is booted here so the MAC address is known before the interface is attached */
	{
		/* the country, if the user gave it: the card starts with its radio rules (else the strictest, the world's) */
		char cc[8] = {};
		if (PE_parse_boot_argn("anxwifi_country", cc, sizeof cc - 1) && cc[0] && ctlSetCountry(cc))
			LOG("anxwifi_country=%s: not two letters (\"00\" for none)", cc);
	}
	{
		int r = be->powerOn();
		if (r == kWiFiErrRadioOff) {
			/* the machine's radio switch is off: come up without a link; radioBlocked(0) starts the card */
			LOG("the radio is switched off");
		} else if (r) {
			LOG("power on failed (%d)", r);
			startAgain = true;
			goto fail;
		}
	}
	{
		/* a station address of our own choosing (e.g. random, as macOS does for privacy) before the interface
		 * exists, so it attaches with that address */
		char text[32] = {};
		uint8_t m[6];
		if (PE_parse_boot_argn("anxwifi_mac", text, sizeof text - 1) && text[0]) {
			if (!parseMac(text, m))
				LOG("anxwifi_mac=%s: not an address or \"random\"", text);
			else
				LOG("anxwifi_mac: %d", be->setMacAddress(m));
		}
	}
	be->getCapabilities(&caps);
	LOG("%s, firmware %s, MAC %02x:%02x:%02x:%02x:%02x:%02x", caps.chip, caps.firmware, caps.mac[0], caps.mac[1],
	    caps.mac[2], caps.mac[3], caps.mac[4], caps.mac[5]);

	{
		char ssid[64] = {}, psk[80] = {};
		if (PE_parse_boot_argn("anxwifi_ssid", ssid, sizeof ssid - 1) && ssid[0]) {
			bzero(&joinParams, sizeof joinParams);
			size_t n = strnlen(ssid, kWiFiMaxSSID);
			memcpy(joinParams.ssid, ssid, n);
			joinParams.ssidLen = (uint8_t)n;
			if (PE_parse_boot_argn("anxwifi_psk", psk, sizeof psk - 1) && psk[0]) {
				joinParams.security = kWiFiSecWPA2PSK;
				strlcpy(joinParams.passphrase, psk, sizeof joinParams.passphrase);
				/* the person chose this; say what it costs, never what it is */
				LOG("warning: the Wi-Fi password came from the anxwifi_psk boot-arg, which is stored in plain text "
				    "on the stick and readable by every local user (sysctl kern.bootargs); "
				    "sudo sysctl -w net.anxwifi.psk=... after boot does not leave it there");
			} else {
				joinParams.security = kWiFiSecOpen;
			}
			haveJoin = true;
			int es = 0;
			extSup = PE_parse_boot_argn("anxwifi_extsup", &es, sizeof es) && es;
			setupExtSup();
			LOG("will join the network of the boot-arg (%s%s)", joinParams.security == kWiFiSecOpen ? "open" : "WPA2-PSK",
			    (joinParams.flags & kJoinExternalSupplicant) ? ", external supplicant" : "");
		} else {
			LOG("no anxwifi_ssid boot-arg: not joining any network");
		}
		bzero(psk, sizeof psk);
	}

	media = OSDictionary::withCapacity(1);
	if (!media)
		goto fail;
	{
		IONetworkMedium *m = IONetworkMedium::medium(kIOMediumEthernetAuto, 54000000);
		IONetworkMedium::addMedium(media, m);
		medium = m;
		m->release();
	}
	if (!publishMediumDictionary(media))
		goto fail;
	setSelectedMedium(medium);
	setCurrentMedium(medium);

	joinTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaWiFi::joinTick));
	if (!joinTimer || workLoop->addEventSource(joinTimer) != kIOReturnSuccess)
		goto fail;
	eapolLock = IOLockAlloc();
	eapolTimer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaWiFi::eapolTick));
	if (!eapolLock || !eapolTimer || workLoop->addEventSource(eapolTimer) != kIOReturnSuccess)
		goto fail;

	queue = getOutputQueue();
	if (!attachInterface((IONetworkInterface **)&netif, false))
		goto fail;
	setLinkStatus(kIONetworkLinkValid);
	netif->registerService();
	registerService();
	if (!gAnxCtl) {
		gAnxCtl = this;
		int anybody = 0;
		if (!PE_parse_boot_argn("anxwifi_ctl_anybody", &anybody, sizeof anybody))
			anybody = 0;
		if (anybody)
			LOG("warning: anxwifi_ctl_anybody boot-arg: any local user can join and leave networks, power the card "
			    "and change its MAC through net.anxwifi.*");
		if (anx_sysctl_register(haveJoin ? (const char *)joinParams.ssid : nullptr, anybody) == 0) {
			sysctlUp = true;
		} else {
			/* the interface still works with the boot-arg network; only the run-time control is missing */
			LOG("net.anxwifi.* not registered (no memory for its lock)");
			gAnxCtl = nullptr;
		}
	}
	/* join right away (configd brings the interface up later; DHCP starts once the link is active); without a network
	 * too: the card may have failed while there was no timer yet */
	joinTimer->setTimeoutMS(100);
	anxStarted(provider);
	return true;

fail:
	/* IOKit calls no stop() after a failed start(), so run ours: each of its steps looks at what exists (it is
	 * reached only after the base start, which is all its last step needs) */
	stop(provider);
	/* if only its firmware was missing, the card is matched again with it; a card that did not start, after a pause */
	if (!anxFwAwait(provider, "AnathemaWiFi") && startAgain)
		anxStartAgain(provider, "AnathemaWiFi");
	return false;
}

void AnathemaWiFi::stop(IOService *provider)
{
	if (sysctlUp) {
		anx_sysctl_unregister();
		sysctlUp = false;
		gAnxCtl = nullptr;
	}
	/* first off the work loop: a try under way would switch the card on again behind us. The backend's own threads may
	 * still set them until it is gone, so they are released after it */
	if (joinTimer) {
		joinTimer->cancelTimeout();
		workLoop->removeEventSource(joinTimer);
	}
	if (eapolTimer) {
		eapolTimer->cancelTimeout();
		workLoop->removeEventSource(eapolTimer);
	}
	if (be)
		be->powerOff();                 /* no more packets for the interface */
	if (netif) {
		detachInterface(netif, true);
		OSSafeReleaseNULL(netif);
	}
	if (be) {
		delete be;                      /* only now: until here the interface may still send */
		be = nullptr;
	}
	OSSafeReleaseNULL(joinTimer);
	OSSafeReleaseNULL(eapolTimer);
	if (pci)
		pci->close(this);
	super::stop(provider);
}

void AnathemaWiFi::free()
{
	OSSafeReleaseNULL(media);
	if (seenLock) {
		IOLockFree(seenLock);
		seenLock = nullptr;
	}
	if (eapolLock) {
		IOLockFree(eapolLock);
		eapolLock = nullptr;
	}
	bzero(&sup, sizeof sup);
	OSSafeReleaseNULL(workLoop);
	OSSafeReleaseNULL(pci);
	super::free();
}

static uint64_t uptimeMs()
{
	uint64_t now, ns;
	clock_get_uptime(&now);
	absolutetime_to_nanoseconds(now, &ns);
	return ns / 1000000;
}

/* a start failed: the next one after a longer pause */
void AnathemaWiFi::startFailed()
{
	if (unsigned wait = anxRestartWait(++restartFails)) {
		restartAt = uptimeMs() + wait;
		joinTimer->setTimeoutMS(wait);
	} else {
		LOG("the firmware does not restart: giving up (net.anxwifi.power=1 tries again)");
	}
}

/* (re)join when the link is down: at start, after a deauthentication, after a failed attempt */
void AnathemaWiFi::joinTick(IOTimerEventSource *t)
{
	if (!be)
		return;
	uint64_t ms = uptimeMs();
	if (cardFailed) {
		cardFailed = false;
		/* restartFails: a start that failed says so here too */
		if (powerWanted && !restartFails) {
			unsigned wait = shortRuns.failed(ms);
			if (shortRuns.count)
				LOG("the card failed again soon after its restart (%d in a row): next start in %u s", shortRuns.count, wait / 1000);
			restartAt = ms + wait;
		}
	}
	if (cardMayRun) {
		cardMayRun = false;
		restartFails = 0;
		if (powerWanted)
			restartAt = ms + 500;
	}
	if (restartAt > ms) {                           /* also when a join asked for the timer meanwhile */
		t->setTimeoutMS((uint32_t)(restartAt - ms));
		return;
	}
	if (restartAt) {
		/* a firmware error stopped the backend: boot it again (as iwlmvm restarts the firmware) and rejoin */
		restartAt = 0;
		recoveries++;
		int r = be->powerOn();
		LOG("restart of the card: power on %d (restart %u)", r, recoveries);
		if (r == kWiFiErrRadioOff)
			return;                         /* radioBlocked(0) comes when it may */
		if (r) {
			startFailed();
			return;
		}
		restartFails = 0;
		shortRuns.startedWell(uptimeMs());
		joinAttempts = 0;
	}
	if (!haveJoin || !be->isPoweredOn())
		return;
	uint64_t now;
	clock_get_uptime(&now);
	/* a join that never reported back (it should: up, or down with an error) is given up after 60 s */
	if (joining && joinStarted) {
		uint64_t ns;
		absolutetime_to_nanoseconds(now - joinStarted, &ns);
		if (ns > 60ull * 1000000000ull) {
			LOG("join timed out");
			joining = false;
		}
	}
	if (!linkUp && !joining) {
		joinAttempts++;
		LOG("join attempt %u", joinAttempts);
		joining = true;
		joinStarted = now;
		if (be->join(joinParams) != kWiFiOK)
			joining = false;
	}
	t->setTimeoutMS(linkUp ? 10000 : 5000);
}

void AnathemaWiFi::linkChanged(uint32_t state, int reason)
{
	LOG("link state %u (reason %d)", state, reason);
	if (state == kLinkUp) {
		WiFiLinkInfo li;
		be->getLinkInfo(&li);
		linkUp = true;
		joining = false;
		setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, 54000000);
		LOG("en link up: channel %u, %d dBm", li.channel, li.rssi);
		if (queue)
			queue->service(IOBasicOutputQueue::kServiceAsync);
	} else if (state == kLinkKeying && (joinParams.flags & kJoinExternalSupplicant)) {
		/* a new key agreement with this AP: the supplicant starts over (on our work loop, before the next frame) */
		WiFiLinkInfo li;
		be->getLinkInfo(&li);
		uint8_t rsn[sizeof supRsn];
		uint16_t rsnLen = 0;
		IOLockLock(seenLock);
		for (int i = 0; i < kMaxSeen; i++)
			if (seen[i].valid && !memcmp(seen[i].r.bssid, li.bssid, 6)) {
				rsnLen = seen[i].rsnLen;
				memcpy(rsn, seen[i].rsn, rsnLen);
			}
		IOLockUnlock(seenLock);
		IOLockLock(eapolLock);
		memcpy(supAA, li.bssid, 6);
		memcpy(supRsn, rsn, rsnLen);
		supRsnLen = rsnLen;
		eapolHead = eapolTail = 0;
		supReset = true;
		IOLockUnlock(eapolLock);
	} else if (state == kLinkDown) {
		if (linkUp)
			setLinkStatus(kIONetworkLinkValid);
		linkUp = false;
		/* a join in progress takes the old link down first (reason >= 0); only an error (< 0) ends it */
		if (reason < 0 || !haveJoin)
			joining = false;
	}
}

void AnathemaWiFi::rxPacket(const uint8_t *frame, size_t len)
{
	if (len >= 14 && frame[12] == 0x88 && frame[13] == 0x8e && (joinParams.flags & kJoinExternalSupplicant)) {
		if (len > sizeof eapolQ[0].data)
			return;
		IOLockLock(eapolLock);
		if (eapolHead - eapolTail < 4) {
			EapolFrame &e = eapolQ[eapolHead++ % 4];
			e.len = (uint16_t)len;
			memcpy(e.data, frame, len);
		}
		IOLockUnlock(eapolLock);
		eapolTimer->setTimeoutUS(1);
		return;
	}
	if (!enabled || !netif)
		return;
	mbuf_t m = allocatePacket((UInt32)len);
	if (!m) {
		if (netStats) netStats->inputErrors++;
		return;
	}
	if (mbuf_copyback(m, 0, len, frame, MBUF_DONTWAIT) != 0) {
		freePacket(m);
		return;
	}
	netif->inputPacket(m, (UInt32)len);
	if (netStats) netStats->inputPackets++;
	/* IONetworkStats is not what netstat/if_data report, and the direct inputPacket path does not count the
	 * packet on the ifnet (seen: Ipkts 0 after a 10 MiB download), so count it there */
	if (ifnet_t ifp = netif->getIfnet())
		ifnet_stat_increment_in(ifp, 1, (u_int32_t)len, 0);
}

UInt32 AnathemaWiFi::outputPacket(mbuf_t m, void *)
{
	size_t len = mbuf_pkthdr_len(m);
	if (!enabled || !linkUp || len < 14 || len > sizeof txBuf) {
		freePacket(m);
		if (netStats) netStats->outputErrors++;
		return kIOReturnOutputDropped;
	}
	if (mbuf_copydata(m, 0, len, txBuf) != 0) {
		freePacket(m);
		return kIOReturnOutputDropped;
	}
	int r = be->send(txBuf, len);
	if (r == kWiFiErrBusy) {
		txStalls++;
		return kIOReturnOutputStall;     /* the queue keeps the packet; wifiTxSpace() restarts it */
	}
	freePacket(m);
	if (r != kWiFiOK) {
		if (netStats) netStats->outputErrors++;
		return kIOReturnOutputDropped;
	}
	if (netStats) netStats->outputPackets++;
	return kIOReturnOutputSuccess;
}

bool AnathemaWiFi::configureInterface(IONetworkInterface *interface)
{
	if (!super::configureInterface(interface))
		return false;
	IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
	if (!data || !(netStats = (IONetworkStats *)data->getBuffer()))
		return false;
	return true;
}

IOReturn AnathemaWiFi::enable(IONetworkInterface *)
{
	if (enabled)
		return kIOReturnSuccess;
	enabled = true;
	queue->setCapacity(512);
	queue->start();
	LOG("interface enabled");
	if (linkUp)
		setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, 54000000);
	return kIOReturnSuccess;
}

IOReturn AnathemaWiFi::disable(IONetworkInterface *)
{
	if (!enabled)
		return kIOReturnSuccess;
	enabled = false;
	queue->stop();
	queue->flush();
	queue->setCapacity(0);
	return kIOReturnSuccess;
}

/* "random" (a random locally administered unicast address), "perm" or "0" (back to the device's own), or
 * xx:xx:xx:xx:xx:xx */
static bool parseMac(const char *t, uint8_t m[6])
{
	if (!strcmp(t, "random")) {
		read_random(m, 6);
		m[0] = (uint8_t)((m[0] & 0xfc) | 0x02);
		return true;
	}
	if (!strcmp(t, "perm") || !strcmp(t, "0")) {
		bzero(m, 6);
		return true;
	}
	for (int i = 0; i < 6; i++) {
		int v = 0;
		for (int j = 0; j < 2; j++) {
			char c = *t++;
			int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
			    c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
			if (d < 0)
				return false;
			v = v * 16 + d;
		}
		m[i] = (uint8_t)v;
		if (i < 5 && *t++ != ':')
			return false;
	}
	return *t == 0 || *t == '\n';
}

/* on the work loop: the backend takes the address while idle; then the interface's own address follows (the
 * stack's SIOCSIFLLADDR path has set it already, so not then) */
IOReturn AnathemaWiFi::applyMac(void *mp, void *setLladdr)
{
	if (joining || linkUp)
		return kIOReturnBusy;
	int r = be->setMacAddress((const uint8_t *)mp);
	if (r)
		return r == kWiFiErrBusy ? kIOReturnBusy : r == kWiFiErrInval ? kIOReturnBadArgument : kIOReturnError;
	be->getCapabilities(&caps);
	memcpy(sup.spa, caps.mac, 6);
	if (setLladdr && netif && netif->getIfnet()) {
		errno_t e = ifnet_set_lladdr(netif->getIfnet(), caps.mac, 6);
		if (e)
			LOG("ifnet_set_lladdr: %d", e);
	}
	LOG("station address now %02x:%02x:%02x:%02x:%02x:%02x", caps.mac[0], caps.mac[1], caps.mac[2], caps.mac[3],
	    caps.mac[4], caps.mac[5]);
	return kIOReturnSuccess;
}

/* ifconfig en1 ether xx:...: the stack has the new address; the device gets it too */
IOReturn AnathemaWiFi::setHardwareAddress(const IOEthernetAddress *addr)
{
	uint8_t m[6];
	memcpy(m, addr->bytes, 6);
	return applyMac(m, nullptr);
}

int AnathemaWiFi::ctlSetMac(const char *text)
{
	uint8_t m[6];
	if (!parseMac(text, m))
		return 22;      /* EINVAL */
	IOReturn r = workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaWiFi::applyMac),
	    this, m, (void *)1);
	return r == kIOReturnSuccess ? 0 : r == kIOReturnBadArgument ? 22 : 16 /* EBUSY */;
}

extern "C" int anx_ctl_set_mac(const char *text) { return gAnxCtl ? gAnxCtl->ctlSetMac(text) : 6; }

/* two letters (any case), or "00": the world domain. A backend without countries takes it as nothing */
int AnathemaWiFi::ctlSetCountry(const char *text)
{
	char cc[2] = { text[0], text[0] ? text[1] : (char)0 };
	for (char &c : cc)
		if (c >= 'a' && c <= 'z')
			c = (char)(c - 32);
	bool world = cc[0] == '0' && cc[1] == '0';
	if ((!world && (cc[0] < 'A' || cc[0] > 'Z' || cc[1] < 'A' || cc[1] > 'Z')) || (text[2] && text[2] != '\n'))
		return 22;
	int r = be ? be->setCountry(cc) : kWiFiOK;
	if (r && r != kWiFiErrUnsupported)
		return 22;
	country[0] = cc[0];
	country[1] = cc[1];
	LOG("country %c%c%s", cc[0], cc[1], r == kWiFiErrUnsupported ? " (this card's driver has no country rules)" : "");
	return 0;
}

extern "C" int anx_ctl_set_country(const char *text) { return gAnxCtl ? gAnxCtl->ctlSetCountry(text) : 6; }
extern "C" int anx_ctl_country(char *buf, size_t len) { return snprintf(buf, len, "%s", gAnxCtl ? gAnxCtl->country : "00"); }

extern "C" int anx_ctl_mac(char *buf, size_t len)
{
	if (!gAnxCtl)
		return snprintf(buf, len, "-");
	const uint8_t *m = gAnxCtl->currentMac();
	return snprintf(buf, len, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

IOReturn AnathemaWiFi::getHardwareAddress(IOEthernetAddress *addr)
{
	memcpy(addr->bytes, caps.mac, 6);
	return kIOReturnSuccess;
}

/* ---- runtime control (net.anxwifi.*) --------------------------------------------------------------------- */

void AnathemaWiFi::scanResult(const WiFiScanResult &r)
{
	if (!seenLock)
		return;
	uint64_t now;
	clock_get_uptime(&now);
	IOLockLock(seenLock);
	int slot = -1, oldest = 0;
	for (int i = 0; i < kMaxSeen; i++) {
		if (seen[i].valid && !memcmp(seen[i].r.bssid, r.bssid, 6)) { slot = i; break; }
		if (!seen[i].valid) { if (slot < 0) slot = i; }
		else if (seen[i].at < seen[oldest].at) oldest = i;
	}
	if (slot < 0)
		slot = oldest;
	seen[slot].r = r;
	seen[slot].r.ies = nullptr;
	seen[slot].r.iesLen = 0;
	seen[slot].rsnLen = 0;
	for (uint32_t i = 0; r.ies && i + 2 <= r.iesLen && i + 2 + r.ies[i + 1] <= r.iesLen; i += 2 + r.ies[i + 1])
		if (r.ies[i] == 48) {
			seen[slot].rsnLen = (uint16_t)(2 + r.ies[i + 1]);
			memcpy(seen[slot].rsn, r.ies + i, seen[slot].rsnLen);
			break;
		}
	seen[slot].at = now;
	seen[slot].valid = true;
	IOLockUnlock(seenLock);
}

void AnathemaWiFi::scanDone(int status)
{
	scansDone++;
	LOG("scan done (%d)", status);
}

static const char *secName(uint32_t s)
{
	if (s & kWiFiSecWPA3SAE) return "wpa3-sae";
	if (s & kWiFiSecWPA2Enterprise) return "wpa2-eap";
	if (s & kWiFiSecWPA2PSK) return "wpa2-psk";
	if (s & kWiFiSecWPAPSK) return "wpa-psk";
	if (s & kWiFiSecWEP) return "wep";
	return "open";
}

int AnathemaWiFi::ctlStatus(char *buf, size_t len)
{
	static const char *names[] = { "down", "associating", "keying", "up" };
	WiFiLinkInfo li;
	WiFiStats st;
	be->getLinkInfo(&li);
	be->getStats(&st);
	char kinds[96] = {};
	if (st.dropTwice | st.dropReplayed | st.dropClear | st.dropPieces)
		snprintf(kinds, sizeof kinds, " (%u sent twice, %u replayed, %u unencrypted, %u in pieces)", st.dropTwice,
		    st.dropReplayed, st.dropClear, st.dropPieces);
	snprintf(buf, len,
	    "state %s, target \"%.*s\" (%s)%s\n"
	    "bssid %02x:%02x:%02x:%02x:%02x:%02x, ssid \"%.*s\", channel %u, rssi %d dBm, aid %u\n"
	    "tx %llu packets %llu bytes %llu errors, rx %llu packets %llu bytes %llu errors %llu dropped%s, beacons %llu\n"
	    "join attempts %u, scans %u, tx ring full %u (restarted %u), mac %02x:%02x:%02x:%02x:%02x:%02x, firmware %s",
	    li.state < 4 ? names[li.state] : "?", haveJoin ? joinParams.ssidLen : 0, (const char *)joinParams.ssid,
	    haveJoin ? secName(joinParams.security) : "none", joining ? ", joining" : "",
	    li.bssid[0], li.bssid[1], li.bssid[2], li.bssid[3], li.bssid[4], li.bssid[5], li.ssidLen,
	    (const char *)li.ssid, li.channel, li.rssi, li.aid,
	    st.txPackets, st.txBytes, st.txErrors, st.rxPackets, st.rxBytes, st.rxErrors, st.rxDropped, kinds, st.beacons,
	    joinAttempts, scansDone, txStalls, txWakes, caps.mac[0], caps.mac[1], caps.mac[2], caps.mac[3], caps.mac[4], caps.mac[5],
	    caps.firmware);
	return 0;
}

int AnathemaWiFi::ctlScanResults(char *buf, size_t len)
{
	uint64_t now;
	clock_get_uptime(&now);
	size_t o = 0;
	buf[0] = 0;
	o += snprintf(buf + o, len - o, "%-17s %3s %4s %-8s %6s  %s", "bssid", "ch", "rssi", "security", "age", "ssid");
	IOLockLock(seenLock);
	for (int i = 0; i < kMaxSeen && o < len - 1; i++) {
		if (!seen[i].valid)
			continue;
		const WiFiScanResult &r = seen[i].r;
		uint64_t ns;
		absolutetime_to_nanoseconds(now - seen[i].at, &ns);
		o += snprintf(buf + o, len - o, "\n%02x:%02x:%02x:%02x:%02x:%02x %3u %4d %-8s %5llus  %.*s",
		    r.bssid[0], r.bssid[1], r.bssid[2], r.bssid[3], r.bssid[4], r.bssid[5], r.channel, r.rssi,
		    secName(r.security), ns / 1000000000ull, r.ssidLen, (const char *)r.ssid);
	}
	IOLockUnlock(seenLock);
	return 0;
}

int AnathemaWiFi::ctlScanStart()
{
	WiFiScanRequest q;
	bzero(&q, sizeof q);
	int r = be->startScan(q);
	LOG("scan requested (%d)", r);
	return r == kWiFiOK ? 0 : -1;
}

IOReturn AnathemaWiFi::applyJoin(const char *ssid, const char *psk)
{
	size_t n = strnlen(ssid, kWiFiMaxSSID + 1);
	if (n == 0 || (n == 1 && ssid[0] == '-')) {
		LOG("leaving the network (sysctl)");
		haveJoin = false;
		joining = false;
		be->disconnect(3 /* leaving */);
		return kIOReturnSuccess;
	}
	if (n > kWiFiMaxSSID)
		return kIOReturnBadArgument;
	bzero(&joinParams, sizeof joinParams);
	memcpy(joinParams.ssid, ssid, n);
	joinParams.ssidLen = (uint8_t)n;
	if (psk && psk[0]) {
		joinParams.security = anx_ctl_wpa3 ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK;
		strlcpy(joinParams.passphrase, psk, sizeof joinParams.passphrase);
	} else {
		joinParams.security = kWiFiSecOpen;
	}
	setupExtSup();
	haveJoin = true;
	joinAttempts = 0;
	LOG("will join a network (%s, sysctl)", joinParams.security == kWiFiSecOpen ? "open" :
	    joinParams.security == kWiFiSecWPA3SAE ? "WPA3" : "WPA2-PSK");
	/* join now; if the backend is busy, the join timer retries */
	joining = true;
	clock_get_uptime(&joinStarted);
	joinAttempts++;
	if (be->join(joinParams) != kWiFiOK)
		joining = false;
	joinTimer->setTimeoutMS(joining ? 5000 : 500);
	return kIOReturnSuccess;
}

int AnathemaWiFi::ctlJoin(const char *ssid, const char *psk)
{
	IOReturn r = workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaWiFi::applyJoin),
	    this, (void *)ssid, (void *)psk);
	return r == kIOReturnSuccess ? 0 : -1;
}

extern "C" int anx_ctl_status(char *buf, size_t len)
{
	if (!gAnxCtl) { strlcpy(buf, "no device", len); return 0; }
	return gAnxCtl->ctlStatus(buf, len);
}

extern "C" int anx_ctl_scan_results(char *buf, size_t len)
{
	if (!gAnxCtl) { strlcpy(buf, "no device", len); return 0; }
	return gAnxCtl->ctlScanResults(buf, len);
}

extern "C" int anx_ctl_scan_start(void) { return gAnxCtl ? gAnxCtl->ctlScanStart() : -1; }

extern "C" int anx_ctl_join(const char *ssid, const char *psk) { return gAnxCtl ? gAnxCtl->ctlJoin(ssid, psk) : -1; }

/* ---- external supplicant test mode -------------------------------------------------------------------------- */

void AnathemaWiFi::setupExtSup()
{
	joinParams.flags &= ~kJoinExternalSupplicant;
	joinParams.extraIEs = nullptr;
	joinParams.extraIEsLen = 0;
	if (!extSup || joinParams.security != kWiFiSecWPA2PSK)
		return;
	bzero(&sup, sizeof sup);
	if (anx_wpa_pmk_from_passphrase(sup.pmk, joinParams.passphrase, joinParams.ssid, joinParams.ssidLen)) {
		LOG("external supplicant: the passphrase must be 8 to 63 characters");
		return;
	}
	memcpy(sup.spa, caps.mac, 6);
	anx_wpa_default_ie(&sup);
	/* the backend gets the RSN element to send, and no passphrase: the keys come from us */
	joinParams.flags |= kJoinExternalSupplicant;
	joinParams.extraIEs = sup.ie;
	joinParams.extraIEsLen = (uint16_t)sup.ie_len;
	bzero(joinParams.passphrase, sizeof joinParams.passphrase);
}

void AnathemaWiFi::eapolTick(IOTimerEventSource *)
{
	for (;;) {
		EapolFrame f;
		bool reset;
		IOLockLock(eapolLock);
		reset = supReset;
		supReset = false;
		bool have = eapolTail != eapolHead;
		if (have)
			f = eapolQ[eapolTail++ % 4];
		IOLockUnlock(eapolLock);
		if (reset) {
			read_random(sup.snonce, sizeof sup.snonce);
			IOLockLock(eapolLock);
			anx_wpa_reset(&sup, supAA, supRsn, supRsnLen);
			IOLockUnlock(eapolLock);
		}
		if (!have)
			return;
		uint8_t out[256 + 14];
		size_t outLen = 0;
		int ev = anx_wpa_input(&sup, f.data + 14, f.len - 14, out + 14, &outLen);
		LOG("external supplicant: EAPOL-Key in (%u bytes), events 0x%x", f.len - 14, ev);
		if (ev & ANX_WPA_EV_BAD_MIC)
			LOG("external supplicant: bad MIC (wrong passphrase?)");
		if (ev & ANX_WPA_EV_BAD_IE) {
			LOG("external supplicant: message 3 does not repeat the RSN element of the AP's beacon: leaving");
			be->disconnect(ANX_WPA_REASON_IE_DIFFERS);
		}
		if (ev & ANX_WPA_EV_SEND) {
			memcpy(out, sup.aa, 6);
			memcpy(out + 6, sup.spa, 6);
			out[12] = 0x88;
			out[13] = 0x8e;
			int r = be->send(out, outLen + 14);
			LOG("external supplicant: EAPOL-Key out (%u bytes) through tx(): %d", (unsigned)outLen, r);
		}
		if (ev & ANX_WPA_EV_INSTALL_PTK) {
			WiFiKey k;
			bzero(&k, sizeof k);
			k.pairwise = 1;
			k.index = 0;
			k.cipher = kCipherCCMP;
			k.keyLen = 16;
			memcpy(k.key, anx_wpa_tk(&sup), 16);
			memcpy(k.addr, sup.aa, 6);
			LOG("external supplicant: setKey(pairwise) = %d", be->setKey(k));
			bzero(&k, sizeof k);
		}
		if (ev & ANX_WPA_EV_INSTALL_GTK) {
			WiFiKey k;
			bzero(&k, sizeof k);
			k.pairwise = 0;
			k.index = (uint8_t)sup.gtk_idx;
			k.cipher = kCipherCCMP;
			k.keyLen = (uint8_t)sup.gtk_len;
			memcpy(k.key, sup.gtk, sup.gtk_len);
			memcpy(k.rsc, sup.gtk_rsc, 8);
			LOG("external supplicant: setKey(group %u) = %d", k.index, be->setKey(k));
			bzero(&k, sizeof k);
		}
		if (ev & ANX_WPA_EV_DONE)
			LOG("external supplicant: 4-way handshake done");
	}
}

/* Wi-Fi off/on (what a menu-bar toggle does): off leaves the network and stops the firmware; on boots it again and
 * rejoins the configured network */
IOReturn AnathemaWiFi::applyPower(void *onp)
{
	bool on = onp != nullptr;
	/* the user's word begins anew; a card switched off is not started again by us, one switched on is, if a start is due */
	powerWanted = on;
	restartFails = 0;
	shortRuns.anew();
	if (!on)
		restartAt = 0;
	if (on == be->isPoweredOn())
		return kIOReturnSuccess;
	if (!on) {
		LOG("power off (sysctl)");
		joinTimer->cancelTimeout();
		be->powerOff();
		joining = false;
		if (linkUp)
			setLinkStatus(kIONetworkLinkValid);
		linkUp = false;
		LOG("powered off");
		return kIOReturnSuccess;
	}
	LOG("power on (sysctl)");
	cardFailed = cardMayRun = false;        /* of the run before this one */
	int r = be->powerOn();
	LOG("power on: %d", r);
	if (r) {
		if (r != kWiFiErrRadioOff)
			startFailed();                  /* wanted all the same: tried again by itself */
		return kIOReturnIOError;
	}
	restartAt = 0;
	joinAttempts = 0;
	if (haveJoin)
		joinTimer->setTimeoutMS(100);
	return kIOReturnSuccess;
}

int AnathemaWiFi::ctlPower(int on)
{
	IOReturn r = workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaWiFi::applyPower),
	    this, on ? (void *)1 : nullptr);
	return r == kIOReturnSuccess ? 0 : -1;
}

extern "C" int anx_ctl_power(int on) { return gAnxCtl ? gAnxCtl->ctlPower(on) : -1; }

extern "C" int anx_ctl_powered(void) { return gAnxCtl && gAnxCtl->ctlPowered() ? 1 : 0; }

/* the radio switch, or a card that is too hot (from the backend's control thread): it is stopped and says when it may
 * start again; then as after a firmware error */
void AnathemaWiFi::radioBlocked(int why)
{
	LOG("radio %s", why == kRadioFree ? "free again" : why == kRadioTooHot ? "off: the card is too hot" : "switched off");
	if (why != kRadioFree) {
		linkChanged(kLinkDown, kWiFiErrRadioOff);
		return;
	}
	cardMayRun = true;
	if (joinTimer)                          /* start() is still at work: it sets the timer itself */
		joinTimer->setTimeoutMS(1);
}

/* the backend stopped after a firmware error (from its control thread): drop the link, restart from joinTick */
void AnathemaWiFi::fatalError(int code)
{
	LOG("backend stopped (%d): restarting the firmware", code);
	linkChanged(kLinkDown, code);
	(code == kWiFiErrSlept ? cardMayRun : cardFailed) = true;       /* slept: nothing failed */
	if (joinTimer)
		joinTimer->setTimeoutMS(1);
}
