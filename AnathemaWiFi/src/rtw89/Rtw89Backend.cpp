/*
 * The Realtek backend of the Anathema Wi-Fi driver: RTL8852CE and RTL8852AE (rtw89_cards.h), behind
 *  include/wifi_backend.h.
 *
 *  - The chip code is Realtek's rtw89 (linux/), driven by rtw89_sta.c, which is the only thing this file talks to.
 *    rtw89_xnu.cpp has the IOKit side.
 *  - This file is the rest of a station: the scan cache, open-system authentication, association, the WPA2 key agreement
 *    with src/wpa, link supervision. It follows our Qualcomm backend (src/qwx/QwxBackend.cpp).
 *
 * Threads: the control thread does everything that takes time and is the only caller of the rtw_sta_* functions that change
 * something, except power on and off and setKey(). The interrupt thread hands received frames on and passes frames of the
 * system to the driver. rtw89_sta.c reports with the card lock held, so its events are only noted here (Notes) and looked at
 * by the interrupt thread once the lock is free.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
/* RootDomain.h uses these three, and 27's public headers define them nowhere */
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
typedef uint64_t IOPMDriverAssertionID;
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/random.h>
#include <libkern/OSAtomic.h>
#include <string.h>

#include "../../include/wifi_backend.h"
#include "rtw89_sta.h"
#include "rtw89_xnu.h"
#include "rtw89_cards.h"
#include "../wpa/wpa.h"
#include "../iwl/bss_params.h"
#include "../mlme/card_back.h"
#include "../mlme/join_tries.h"
#include "../mlme/start_gate.h"
#include "../../../shared/fw_file.h"
#include "../../../shared/pci_quiet.h"

#define LOG(fmt, ...) IOLog("AnathemaWiFi: " fmt "\n", ##__VA_ARGS__)

using namespace anxwifi;

namespace {

enum {
	kMaxScan = 256,           /* scan results kept: the one not heard for longest goes first */
	kMaxIes = 2048,           /* elements kept of each */
	kBssMaxAgeMs = 6000,      /* scan results older than this are not joined without a fresh scan */
	kKeyingMs = 10000,        /* time for the 4-way handshake */
	kScanMs = 40000,          /* 38 channels take about five seconds; joined eleven, in 33 pieces, and on a slow link each piece
	                           * first waits up to half a second for the frames the card still has */
	kScanHoldMs = 5000,       /* a scan keeps frames waiting this long at most */
	kTxSlots = 128,           /* frames of the system on their way to the driver, which queues 512 more */
	kTxFrame = 1600,
	kNotes = 1 << 20,         /* bytes of received frames between two looks of the interrupt thread */
};

enum : uint32_t {
	EV_SCAN_DONE = 1u << 0,
	EV_AUTH = 1u << 1,
	EV_ASSOC = 1u << 2,
	EV_EAPOL = 1u << 3,
	EV_DEAUTH = 1u << 4,
	EV_REQUEST = 1u << 5,
	EV_FW_ERROR = 1u << 6,
	EV_BEACON_MISS = 1u << 7,
	EV_AP_SEEN = 1u << 8,     /* a beacon or probe response from the AP we are with */
	EV_CSA = 1u << 9,         /* the AP goes to another channel */
	EV_RADIO = 1u << 10,      /* the machine's radio switch moved */
	EV_WOKE = 1u << 11,       /* the machine slept, and the card with it */
	EV_FORGOTTEN = 1u << 12,  /* protected management frames: the AP does not know us any more */
	EV_QUIT = 1u << 31,
};

enum Req { REQ_NONE, REQ_SCAN, REQ_JOIN, REQ_DISCONNECT };

struct Bss {
	bool valid;
	WiFiScanResult r;
	uint8_t ies[kMaxIes];
	uint64_t seenAt;
};

/* what came in, one after the other, each with this in front and filled up to a multiple of 8 */
struct Note { uint32_t len; uint8_t mgmt, channel; int8_t rssi; uint8_t reserved; };

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
const uint8_t zeroMac[6] = {};

uint64_t nowMs()
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000;
}

}
#include "../wpa/wpa3_join.h"
namespace {
/* Do protected management frames work with these cards? The other makers that compile this file say so in their *_names.h; who says nothing
 * there does not get past the compiler: nobody announces WPA3 unasked */
#ifndef ANX_RTW_PROTECTS
#ifdef RTW_OTHER_CARDS
#error "say in *_names.h whether these cards do protected management frames (ANX_RTW_PROTECTS)"
#endif
#define ANX_RTW_PROTECTS true
#endif

/* the driver's (Linux's) negative error numbers -> the interface's codes */
int wifiErr(int e)
{
	switch (e) {
	case 0: return kWiFiOK;
	case -12: case -105: return kWiFiErrNoMem;
	case -16: return kWiFiErrBusy;
	case -22: return kWiFiErrInval;
	case -100: case -107: return kWiFiErrNotUp;
	case -110: return kWiFiErrTimeout;
	case -95: return kWiFiErrUnsupported;
	default: return kWiFiErrIO;
	}
}

/* A card whose registers were damaged can go on answering, its firmware too, and hear nothing more: no error ever says so. So when
 * scans of channels where there were networks find none, kScans in a row and for kMs, it gets its reset. That can as well be
 * a PC that was carried away, so kRestarts times only, with a pause that doubles; hearing networks for kGoodMs forgives them.
 * A card whose own driver measured wrong answers, and then right ones, is no guess: its reset waits less and is not counted among
 * those, but its pause doubles too, up to kGoodMs, so a card that goes wrong again and again is never reset in a tight loop. */
struct DeafCard {
	enum { kScans = 4, kRestarts = 3 };
	static constexpr uint64_t kMs = 10000, kPauseMs = 60000, kGoodMs = 600000, kRightMs = 20000;
	uint64_t at[4] = {};                                    /* by channel: networks were heard there */
	uint64_t since = 0, restartAt = 0, rightAt = 0;
	unsigned scans = 0, restarts = 0, rights = 0;

	void heard(unsigned channel, uint64_t now)
	{
		at[channel >> 6 & 3] |= 1ull << (channel & 63);
		scans = 0;
		if (restarts && now - restartAt >= kGoodMs)
			restarts = 0;
	}
	/* a scan that began at T0 found no network. True: restart the card */
	bool nothing(const WiFiScanRequest &q, uint64_t t0, uint64_t now)
	{
		bool there = !q.nChannels && (at[0] | at[1] | at[2] | at[3]);
		for (int i = 0; i < q.nChannels && i < kWiFiMaxScanChannels; i++)
			there |= at[q.channels[i] >> 6 & 3] >> (q.channels[i] & 63) & 1;
		if (!there)
			return false;
		if (!scans++)
			since = t0;
		return scans >= kScans && now - since >= kMs && restart(now);
	}
	/* a restart is wanted. True: go ahead */
	bool restart(uint64_t now)
	{
		if (restarts >= kRestarts || (restarts && now - restartAt < kPauseMs << (restarts - 1)))
			return false;
		scans = 0;
		restarts++;
		restartAt = now;
		return true;
	}
	/* the card answered wrongly and is right again. True: go ahead */
	bool restartRight(uint64_t now)
	{
		uint64_t pause = rights ? kRightMs << (rights - 1) : 0;
		if (rights && now - rightAt < (pause < kGoodMs ? pause : kGoodMs))
			return false;
		if (now - rightAt >= 2 * kGoodMs)
			rights = 0;
		if (rights < 6)
			rights++;
		scans = 0;
		rightAt = now;
		return true;
	}
};

class Rtw89Backend : public WiFiBackend {
public:
	Rtw89Backend(IOPCIDevice *p, WiFiBackendClient *c, const struct rtw89_card *k = &rtw89_cards[0]) : pci(p), client(c), card(k) { bzero(&wpa, sizeof wpa); }
	~Rtw89Backend() override;
	bool attach();
	bool protects = ANX_RTW_PROTECTS;	/* before attach() */
	void allowWpa3(bool card) { w3.allow(card); }		/* the same later, for a card whose firmware says it */

	int powerOn() override;
	void powerOff() override;
	bool isPoweredOn() const override { return up; }
	void getCapabilities(WiFiCapabilities *caps) const override;
	int startScan(const WiFiScanRequest &req) override;
	int abortScan() override;
	int join(const WiFiJoinParams &p) override;
	int disconnect(uint16_t reason) override;
	int setKey(const WiFiKey &k) override;
	int setMacAddress(const uint8_t m[6]) override;
	int tx(const void *frame, size_t len) override;
	void getLinkInfo(WiFiLinkInfo *info) const override;
	void getStats(WiFiStats *s) const override;

	/* from rtw89_sta.c, card lock held */
	void note(bool mgmt, const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, int rssi, int channel);
	void post(uint32_t ev);
	volatile int scanError = 0;
	volatile bool txSpace = false;
	void service();

private:
	IOPCIDevice *pci;
	WiFiBackendClient *client;
	const struct rtw89_card *card;
	bool osUp = false, probed = false;
	volatile bool up = false, awaitRadio = false, startAnew = false;
	IONotifier *sleepWake = nullptr;
	DeafCard deaf;						/* the control thread's */
	uint64_t polledAt = 0, sayAt = 0;                       /* 30 s after the link came up: how it does */
	bool slept = false;                                     /* went to sleep with the card in use */
	volatile bool asleep = false;                           /* the machine sleeps or goes down: the card stays off */
	StartGate gate;                                         /* powerOn() or powerOff() runs: the driver may not be freed */
	CardBack back;						/* its configuration, for a slot that lost its power */

	/* under the card lock: the notes being written; the others are the interrupt thread's */
	uint8_t *notes[2] = {};
	uint32_t notesLen = 0, notesLost = 0;
	int notesIn = 0;

	/* frames of the system, under txLock; whoever hands them to the driver holds pushLock */
	IOLock *txLock = nullptr, *pushLock = nullptr;
	uint8_t *txBuf = nullptr;
	uint16_t txLen[kTxSlots];
	uint32_t txHead = 0, txTail = 0;
	bool txFull = false;

	IOLock *evLock = nullptr;
	/* under evLock */
	uint32_t events = 0;
	Req req = REQ_NONE;
	WiFiScanRequest scanReq{};
	WiFiJoinParams joinReq{};
	/* the password or key of a join is taken over by the worker, or never needed: evLock held */
	void dropSecret() { anxWipe(joinReq.passphrase, sizeof joinReq.passphrase); anxWipe(joinReq.pmk, sizeof joinReq.pmk); joinReq.hasPMK = 0; }
	uint8_t joinIEs[256];
	uint16_t discReason = 0;
	uint8_t mgmtFrame[1600];
	uint32_t mgmtLen = 0;
	uint8_t eapolFrame[512];
	uint32_t eapolLen = 0;
	uint8_t earlyEapol[14 + 512];
	uint32_t earlyEapolLen = 0;
	uint8_t csaChannel = 0;
	bool csaQuiet = false;

	thread_t ctlThread = nullptr;
	volatile bool ctlRunning = false, quitting = false, ctlBusy = false;

	Bss *bss = nullptr;
	Bss *cur = nullptr;
	volatile bool scanning = false;
	uint8_t mac[6] = {}, permMac[6] = {}, userMac[6] = {};
	bool userMacSet = false, macDirty = false;
	char fwName[64] = {};
	unsigned bands = 0;
	volatile uint32_t linkState = kLinkDown;
	uint16_t aid = 0;
	bool openNet = false;
	volatile bool keysSet = false, externalSupplicant = false;
	struct anx_wpa wpa;
	Wpa3Join w3;                                            /* its queue of frames under evLock */
	uint16_t deauthReason = 0;
	uint64_t keyingSince = 0;
	struct KeyInUse { bool set; uint8_t key[16]; } inUse[5] = {};  /* the group keys by number, then the pairwise one */
	WiFiStats stats{};

	uint32_t waitEvents(uint32_t mask, uint32_t ms);
	uint32_t waitScan(uint32_t mask, uint32_t ms);
	bool rightAgain();
	void clearEvents(uint32_t mask) { IOLockLock(evLock); events &= ~mask; IOLockUnlock(evLock); }
	void handleMgmt(const uint8_t *f, uint32_t len, int rssi, uint8_t channel);
	void handleData(const uint8_t *eth, uint32_t len);
	void apSays(const uint8_t *ies, uint32_t len);
	void pushTx();
	void dropTx();
	bool txDrained(uint32_t ms);
	bool holdTx() { return txStop(kGateHeld, [] { IOSleep(1); }) && (txDrained(2000) || (rtw_sta_drop(), txDrained(500))); }

	int start();
	void stopCard();
	int probe();
	void unprobe();
	int restartIfNeeded();
	int doScan(const WiFiScanRequest &q);
	bool joinCancelled();
	int doJoin(const WiFiJoinParams &p);
	int joinOnce(const WiFiJoinParams &p);
	void installIgtk();
	int shake();
	int installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc);
	int changePairwise(const uint8_t *key, uint32_t len);
	void doDisconnect(uint16_t reason, bool sendDeauth);
	void checkAp();
	void rekey();
	int sendEapol(const uint8_t *eapol, size_t len);
	void setLink(uint32_t state, int reason);
	const Bss *findBss(const WiFiJoinParams &p);
	void forgetBss(const uint8_t *bssid);
	void fatal();
	void radioMoved();
	void ctlLoop();
	static IOReturn onSleepWake(void *self, void *, UInt32 what, IOService *, void *arg, vm_size_t);
	static void ctlMain(void *arg, wait_result_t);
};

/* ---- events of rtw89_sta.c (card lock held) --------------------------------------------------------------- */

void evScanDone(void *c, int e) { ((Rtw89Backend *)c)->scanError = e; ((Rtw89Backend *)c)->post(EV_SCAN_DONE); }
void evMgmt(void *c, const uint8_t *f, size_t n, int rssi, int ch) { ((Rtw89Backend *)c)->note(true, f, n, nullptr, 0, rssi, ch); }
void evData(void *c, const uint8_t eth[14], const uint8_t *p, size_t n) { ((Rtw89Backend *)c)->note(false, eth, 14, p, n, 0, 0); }
void evBeaconLoss(void *c) { ((Rtw89Backend *)c)->post(EV_BEACON_MISS); }
void evFatal(void *c) { ((Rtw89Backend *)c)->post(EV_FW_ERROR); }
void evTxSpace(void *c) { ((Rtw89Backend *)c)->txSpace = true; rtw_xnu_kick(); }
void evRadio(void *c, int) { ((Rtw89Backend *)c)->post(EV_RADIO); }
const struct rtw_sta_events staEvents = { evScanDone, evMgmt, evData, evBeaconLoss, evFatal, evTxSpace, evRadio,
	[](void *c) { ((Rtw89Backend *)c)->post(EV_FORGOTTEN); } };

void Rtw89Backend::note(bool mgmt, const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, int rssi, int channel)
{
	size_t len = alen + blen, room = (sizeof(Note) + len + 7) & ~(size_t)7;
	if (notesLen + room > kNotes) {
		notesLost++;
		return;
	}
	uint8_t *p = notes[notesIn] + notesLen;
	Note n = { (uint32_t)len, mgmt, (uint8_t)channel, (int8_t)(rssi < -128 ? -128 : rssi > 0 ? 0 : rssi), 0 };
	memcpy(p, &n, sizeof n);
	memcpy(p + sizeof n, a, alen);
	if (blen)
		memcpy(p + sizeof n + alen, b, blen);
	if (!notesLen)
		rtw_xnu_kick();         /* (not needed when the interrupt thread is the one calling, and harmless) */
	notesLen += (uint32_t)room;
}

void Rtw89Backend::post(uint32_t ev)
{
	IOLockLock(evLock);
	events |= ev;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
}

uint32_t Rtw89Backend::waitEvents(uint32_t mask, uint32_t ms)
{
	uint64_t deadline;
	clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
	IOLockLock(evLock);
	while (!(events & mask))
		if (IOLockSleepDeadline(evLock, &events, deadline, THREAD_UNINT) == THREAD_TIMED_OUT)
			break;
	uint32_t got = events & mask;
	events &= ~got;
	IOLockUnlock(evLock);
	return got;
}

/* ---- the interrupt thread -------------------------------------------------------------------------------- */

extern "C" void rtw_os_lock(void);
extern "C" void rtw_os_unlock(void);

void Rtw89Backend::service()
{
	rtw_os_lock();
	const uint8_t *p = notes[notesIn];
	uint32_t n = notesLen;
	notesIn ^= 1;
	notesLen = 0;
	rtw_os_unlock();
	for (uint32_t o = 0; o < n; ) {
		Note h;
		memcpy(&h, p + o, sizeof h);
		if (h.mgmt)
			handleMgmt(p + o + sizeof h, h.len, h.rssi, h.channel);
		else
			handleData(p + o + sizeof h, h.len);
		o += (uint32_t)((sizeof h + h.len + 7) & ~(size_t)7);
	}
	if (txSpace || txHead != txTail) {
		txSpace = false;
		pushTx();
	}
}

/* how much of a list of LEN bytes are whole elements that fit in MAX */
uint32_t wholeElements(const uint8_t *ies, uint32_t len, uint32_t max)
{
	uint32_t n = 0;
	while (n + 2 <= len && n + 2 + ies[n + 1] <= len && n + 2 + ies[n + 1] <= max)
		n += 2 + ies[n + 1];
	return n;
}

uint32_t parseSecurity(const uint8_t *ies, uint32_t n, uint16_t cap)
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
			for (uint16_t k = 0; k < na && o + 4 <= l; k++, o += 4)
				if (e[o] == 0x00 && e[o + 1] == 0x0f && e[o + 2] == 0xac) {
					if (e[o + 3] == 2) sec |= kWiFiSecWPA2PSK;
					else if (e[o + 3] == 1) sec |= kWiFiSecWPA2Enterprise;
					else if (e[o + 3] == 8) sec |= kWiFiSecWPA3SAE;
				}
		} else if (e[0] == 221 && e[1] >= 4 && e[2] == 0x00 && e[3] == 0x50 && e[4] == 0xf2 && e[5] == 1) {
			sec |= kWiFiSecWPAPSK;
		}
	}
	if (!sec && (cap & 0x0010))
		sec = kWiFiSecWEP;
	return sec;
}

/* why a WPA2 password doesn't open this network, or null. Asked before anything is sent: the access point would
 * only say no, and that looks like a wrong password */
static const char *cantJoin(const uint8_t *ies, uint32_t n)
{
	for (uint32_t i = 0; i + 2 <= n && i + 2 + ies[i + 1] <= n; i += 2 + ies[i + 1]) {
		const uint8_t *e = ies + i;
		if (e[0] != 48)
			continue;
		uint32_t o = 2 + 2 + 4, l = e[1] + 2;
		bool psk = false, sae = false;
		for (int list = 0; list < 2; list++) {          /* the pairwise ciphers, then the kinds of key */
			if (o + 2 > l)
				return nullptr;         /* it ends early: what is missing is as usual */
			uint32_t k = le16(e + o);
			o += 2;
			if (4 * k > l - o)
				return nullptr;
			for (; k; k--, o += 4)
				if (list && e[o] == 0x00 && e[o + 1] == 0x0f && e[o + 2] == 0xac) {
					psk |= e[o + 3] == 2;
					sae |= e[o + 3] == 8;
				}
		}
		if (!psk)
			return sae ? "it takes WPA3 only, not a WPA2 password" : "its kind of login is not supported";
		return nullptr;
	}
	return nullptr;
}

void Rtw89Backend::handleMgmt(const uint8_t *f, uint32_t len, int rssi, uint8_t channel)
{
	uint8_t sub = f[0] & 0xf0;
	if (len < 24 || (f[0] & 0x0c) != 0)
		return;
	bool ours = linkState != kLinkDown && !memcmp(f + 16, cur->r.bssid, 6);
	if (sub == 0x80 || sub == 0x50) {          /* beacon, probe response */
		if (len < 36)
			return;
		if (ours) {
			stats.beacons++;
			cur->r.rssi = stats.rssi = (int8_t)rssi;
			apSays(f + 36, len - 36);
			post(EV_AP_SEEN);
			if (sub == 0x80)
				client->wifiBeacon(f, len);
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
		r.channel = channel;
		r.rssi = (int8_t)rssi;
		r.noise = -95;
		for (uint32_t i = 0; i + 2 <= n; i += 2 + ies[i + 1]) {
			if (ies[i] == 0 && ies[i + 1] <= kWiFiMaxSSID) {
				memcpy(r.ssid, ies + i + 2, ies[i + 1]);
				r.ssidLen = ies[i + 1];
			} else if (ies[i] == 3 && ies[i + 1] == 1) {
				r.channel = ies[i + 2];     /* (heard on a neighbouring channel) */
			}
		}
		if (r.channel == 0)
			return;
		r.band = r.channel <= 14 ? kWiFiBand2GHz : kWiFiBand5GHz;
		r.security = parseSecurity(ies, n, r.capability);
		int slot = 0;
		uint64_t oldest = ~0ull;
		for (int i = 0; i < kMaxScan; i++) {
			if (bss[i].valid && !memcmp(bss[i].r.bssid, r.bssid, 6)) { slot = i; break; }
			uint64_t at = bss[i].valid ? bss[i].seenAt : 0;
			if (at < oldest) { slot = i; oldest = at; }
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
	if (!ours || memcmp(f + 10, cur->r.bssid, 6))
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
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
	} else if ((sub == 0xc0 || sub == 0xa0) &&         /* deauthentication, disassociation: for us, or for all */
	    (!memcmp(f + 4, mac, 6) || (f[4] & 1))) {
		deauthReason = len >= 26 ? le16(f + 24) : 0;
		LOG("%s, reason %u", sub == 0xc0 ? "deauthenticated" : "disassociated", deauthReason);
		post(EV_DEAUTH);
	} else if (sub == 0xd0 && len >= 26) {
		/* action frames that announce a channel switch: spectrum management (its elements follow), and the public one
		 * without (mode, operating class, channel, count) */
		if (f[24] == 0 && f[25] == 4) {
			apSays(f + 26, len - 26);
		} else if (f[24] == 4 && f[25] == 4 && len >= 30) {
			uint8_t e[6] = { 60, 4, f[26], f[27], f[28], f[29] };
			apSays(e, sizeof e);
		}
	}
}

/* the AP we are with announces another channel: rtw89_sta.c cannot follow, so we leave at once (and never send where the AP
 * may have had to stop because of a radar); the front end joins again */
void Rtw89Backend::apSays(const uint8_t *ies, uint32_t len)
{
	struct anx_bss_params p;
	anx_bss_params_parse(&p, ies, len, cur->r.capability, cur->r.channel);
	if (!p.csa || p.csaChannel == cur->r.channel)
		return;
	IOLockLock(evLock);
	csaChannel = p.csaChannel;
	csaQuiet = p.csaQuiet;
	IOLockUnlock(evLock);
	post(EV_CSA);
}

/* an Ethernet frame from the AP, checked by rtw89_sta.c */
void Rtw89Backend::handleData(const uint8_t *eth, uint32_t len)
{
	uint32_t state = linkState;
	bool eapol = eth[12] == 0x88 && eth[13] == 0x8e;
	if (state == kLinkDown || (state != kLinkUp && !eapol))
		return;
	if (eapol && externalSupplicant && state < kLinkKeying) {
		/* the front end's supplicant starts on kLinkKeying: hand this over right after that (doJoin) */
		IOLockLock(evLock);
		earlyEapolLen = len <= sizeof earlyEapol ? len : 0;
		memcpy(earlyEapol, eth, earlyEapolLen);
		IOLockUnlock(evLock);
		return;
	}
	if (eapol && !externalSupplicant) {
		IOLockLock(evLock);
		eapolLen = len - 14 < sizeof eapolFrame ? len - 14 : (uint32_t)sizeof eapolFrame;
		memcpy(eapolFrame, eth + 14, eapolLen);
		events |= EV_EAPOL;
		IOLockWakeup(evLock, &events, false);
		IOLockUnlock(evLock);
		return;
	}
	stats.rxPackets++;
	stats.rxBytes += len;
	client->wifiRxPacket(eth, len);
}

/* ---- sending ---------------------------------------------------------------------------------------------- */

int Rtw89Backend::tx(const void *frame, size_t len)
{
	const uint8_t *eth = (const uint8_t *)frame;
	if (len < 14 || len > kTxFrame)
		return kWiFiErrInval;
	bool eapol = eth[12] == 0x88 && eth[13] == 0x8e;
	if (!up || (linkState != kLinkUp && !(eapol && linkState == kLinkKeying)))
		return kWiFiErrNotUp;
	IOLockLock(txLock);
	bool room = txHead - txTail < kTxSlots;
	if (room) {
		memcpy(txBuf + (txHead % kTxSlots) * kTxFrame, eth, len);
		txLen[txHead % kTxSlots] = (uint16_t)len;
		__sync_synchronize();
		txHead++;
	} else {
		txFull = true;
	}
	IOLockUnlock(txLock);
	if (!room)
		return kWiFiErrBusy;
	rtw_xnu_kick();
	return kWiFiOK;
}

/* the frames of the system to the driver, in order */
void Rtw89Backend::pushTx()
{
	bool space = false;
	IOLockLock(pushLock);
	while (txHead != txTail) {
		uint32_t i = txTail % kTxSlots;
		__sync_synchronize();
		int r = rtw_sta_tx(txBuf + i * kTxFrame, txLen[i]);
		if (r == -16)
			break;                  /* evTxSpace() comes */
		if (r) {
			stats.txErrors++;
		} else {
			stats.txPackets++;
			stats.txBytes += txLen[i];
		}
		__sync_synchronize();
		txTail++;
	}
	IOLockUnlock(pushLock);
	IOLockLock(txLock);
	if (txFull && txHead - txTail <= kTxSlots / 2) {
		txFull = false;
		space = true;
	}
	IOLockUnlock(txLock);
	if (space)
		client->wifiTxSpace();
}

void Rtw89Backend::dropTx()
{
	IOLockLock(pushLock);
	IOLockLock(txLock);
	txTail = txHead;
	txFull = false;
	IOLockUnlock(txLock);
	IOLockUnlock(pushLock);
}

/* all that macOS gave us is out of the card, or given up. MS: how long that may take, not counting a scan that holds frames back; a second in
 * which nothing goes is the end as well. A full queue takes longer than that at the lowest rates */
bool Rtw89Backend::txDrained(uint32_t ms)
{
	int was = 0;
	rtw_sta_wait_begin();
	for (uint64_t start = nowMs(), end = start + ms, moved = start;; IOSleep(1)) {
		pushTx();
		int n = rtw_sta_waiting();
		if (!n && txHead == txTail)
			return true;
		if (n < 0 && nowMs() < start + kScanHoldMs)
			end = nowMs() + ms;
		if (n < 0 || n != was)
			moved = nowMs();
		was = n;
		if (nowMs() >= end || nowMs() >= moved + 1000)
			return false;
	}
}

int Rtw89Backend::sendEapol(const uint8_t *eapol, size_t len)
{
	uint8_t b[14 + 512];
	if (len > 512)
		return kWiFiErrInval;
	memcpy(b, cur->r.bssid, 6);
	memcpy(b + 6, mac, 6);
	b[12] = 0x88;
	b[13] = 0x8e;
	memcpy(b + 14, eapol, len);
	return wifiErr(rtw_sta_tx(b, 14 + len));
}

/* ---- attach and power ------------------------------------------------------------------------------------- */

bool Rtw89Backend::attach()
{
	w3.allow(protects);
	evLock = IOLockAlloc();
	txLock = IOLockAlloc();
	pushLock = IOLockAlloc();
	txBuf = (uint8_t *)IOMalloc(kTxSlots * kTxFrame);
	notes[0] = (uint8_t *)IOMalloc(kNotes);
	notes[1] = (uint8_t *)IOMalloc(kNotes);
	bss = (Bss *)IOMalloc(kMaxScan * sizeof(Bss));
	cur = (Bss *)IOMalloc(sizeof(Bss));
	if (!evLock || !txLock || !pushLock || !txBuf || !notes[0] || !notes[1] || !bss || !cur)
		return false;
	bzero(bss, kMaxScan * sizeof(Bss));
	bzero(cur, sizeof *cur);
	osUp = rtw_xnu_attach(pci, [](void *c) { ((Rtw89Backend *)c)->service(); }, this);
	if (!osUp)
		return false;
	ctlRunning = true;
	if (kernel_thread_start(ctlMain, this, &ctlThread) != KERN_SUCCESS) {
		ctlRunning = false;
		return false;
	}
	thread_deallocate(ctlThread);
	sleepWake = registerPrioritySleepWakeInterest(onSleepWake, this);
	if (!sleepWake)
		LOG("no news of sleep and wake: the card will not work after a sleep");
	return true;
}

Rtw89Backend::~Rtw89Backend()
{
	if (sleepWake)
		sleepWake->remove();
	asleep = true;
	__sync_synchronize();
	gate.drain();
	if (ctlRunning) {
		quitting = true;
		post(EV_QUIT);
		while (ctlRunning)
			IOSleep(10);
	}
	stopCard();
	unprobe();
	if (osUp)
		rtw_xnu_detach();
	if (cur) IOFree(cur, sizeof(Bss));
	if (bss) IOFree(bss, kMaxScan * sizeof(Bss));
	for (uint8_t *n : notes)
		if (n) IOFree(n, kNotes);
	if (txBuf) IOFree(txBuf, kTxSlots * kTxFrame);
	if (pushLock) IOLockFree(pushLock);
	if (txLock) IOLockFree(txLock);
	if (evLock) IOLockFree(evLock);
}

/* lets the driver find its card: a first start of the firmware, which tells what it can do, and the efuse */
int Rtw89Backend::probe()
{
	if (probed)
		return 0;
	int r = rtw_sta_probe(nullptr, pci->configRead16(kIOPCIConfigVendorID), pci->configRead16(kIOPCIConfigDeviceID),
	    pci->configRead16(kIOPCIConfigSubSystemVendorID), pci->configRead16(kIOPCIConfigSubSystemID), &staEvents, this);
	if (r)
		return r;
	probed = true;
	char fw[33] = {};
	rtw_sta_info(permMac, fw, &bands);
	fw[32] = 0;
	const char *file = card->firmware;
	snprintf(fwName, sizeof fwName, "%.*s %s", (int)(strlen(file) - 4) /* without .bin */, file, fw);
	memcpy(mac, userMacSet ? userMac : permMac, 6);
	return 0;
}

void Rtw89Backend::unprobe()
{
	if (!probed)
		return;
	rtw_sta_remove();
	probed = false;
}

int Rtw89Backend::powerOn()
{
	return gate.run(asleep, slept, [this] { return back.start(pci, [this] { return start(); }); }, [this] { stopCard(); unprobe(); rtw_xnu_run(false); });
}

int Rtw89Backend::start()
{
	if (up)
		return kWiFiOK;
	IOLockLock(evLock);
	events = 0;
	req = REQ_NONE;
	dropSecret();
	IOLockUnlock(evLock);
	uint64_t t0 = nowMs();
	bool again = probed;
	rtw_xnu_run(true);
	int r = probe();
	if (!r) {
		if (again)
			rtw_sta_poll();                 /* the radio switch may have moved since */
		if (rtw_sta_radio_off()) {
			LOG("the radio is switched off");
			anaPCIQuiet(pci);
			awaitRadio = true;
			return kWiFiErrRadioOff;
		}
		r = rtw_sta_start(userMacSet ? userMac : nullptr);
		if (r && again && !asleep) {
			/* the card may have been without power, or its firmware dead: from the beginning, once */
			LOG("the card did not start (%d): once more from its reset", r);
			unprobe();
			r = probe();
			if (!r)
				r = rtw_sta_start(userMacSet ? userMac : nullptr);
		}
	}
	if (r) {
		LOG("the card did not start (%d)", r);
		unprobe();
		rtw_xnu_run(false);
		return wifiErr(r) == kWiFiErrTimeout ? kWiFiErrTimeout : kWiFiErrIO;
	}
	macDirty = false;
	awaitRadio = startAnew = false;
	dropTx();
	struct rtw_xnu_counts c;
	rtw_xnu_counts(&c);
	WiFiCapabilities who;			/* asked for, not fwName: the other chips on this code have files of their own, or none */
	getCapabilities(&who);
	LOG("%s up in %llu ms, %s: %u interrupts, %u times work found by polling", strcmp(who.firmware, "none") ? who.firmware : who.chip, nowMs() - t0,
	    c.msi ? "MSI" : "no MSI", c.irqs, c.polled);
	up = true;
	return kWiFiOK;
}

void Rtw89Backend::powerOff()
{
	gate.off(asleep, [this] { stopCard(); }, [this] { unprobe(); });
}

void Rtw89Backend::stopCard()
{
	awaitRadio = false;
	if (!up)
		return;
	/* no new work for the control thread; let a scan or join in progress finish against a live device */
	up = false;
	__sync_synchronize();
	if (scanning)
		rtw_sta_scan_abort();
	for (int i = 0; i < 1500 && ctlBusy; i++)
		IOSleep(10);
	if (ctlBusy)
		LOG("power off: the control thread is still busy");
	if (linkState != kLinkDown)
		doDisconnect(3 /* leaving */, true);
	rtw_sta_stop();
	rtw_xnu_run(false);
	struct rtw_xnu_counts c;
	rtw_xnu_counts(&c);
	LOG("off: %u interrupts, %u times work found by polling, %u received frames without room", c.irqs, c.polled, notesLost);
	scanning = keysSet = false;
}

void Rtw89Backend::getCapabilities(WiFiCapabilities *c) const
{
	bzero(c, sizeof *c);
	memcpy(c->mac, mac, 6);
	c->bands = (uint8_t)(bands & (1 << kWiFiBand2GHz | 1 << kWiFiBand5GHz));
	c->securities = kWiFiSecOpen | kWiFiSecWPA2PSK | (w3.saeCan ? kWiFiSecWPA3SAE : 0);
	c->flags = kCapHardwareCrypto | kCapInternalSupplicant | kCapExternalSupplicant | (w3.pmfCan ? kCapProtectedMgmt : 0);
	c->maxScanSSIDs = 1;
	strlcpy(c->chip, card->chip, sizeof c->chip);
	strlcpy(c->firmware, fwName, sizeof c->firmware);
}

/* a changed station address: the interface in the firmware is made at start */
int Rtw89Backend::restartIfNeeded()
{
	if (!macDirty)
		return 0;
	LOG("restarting the firmware with the new station address");
	rtw_sta_stop();
	int r = rtw_sta_start(userMacSet ? userMac : nullptr);
	if (r)
		post(EV_FW_ERROR);
	else
		macDirty = false;
	return wifiErr(r);
}

/* the driver measured wrong answers of the card, and right ones since: is it time for its new start? */
bool Rtw89Backend::rightAgain()
{
	if (!rtw_sta_start_anew() || !deaf.restartRight(nowMs()))
		return false;
	LOG("the card answered wrongly for a time and is right again: it starts anew (%u)", deaf.rights);
	return true;
}

/* The end of a scan. The access point's key messages are answered by this thread, and it gives up after some three seconds, sooner than
 * a scan of all channels ends: so a key message ends the scan (what was found counts), and the control loop answers it */
uint32_t Rtw89Backend::waitScan(uint32_t mask, uint32_t ms)
{
	bool keys = linkState == kLinkUp && keysSet && !externalSupplicant;
	uint32_t got = 0;
	/* (a deaf card's scans take all of kScanMs, one after the other for a join: its new start does not wait for them) */
	for (uint64_t end = nowMs() + ms; !got && nowMs() < end; ) {
		got = waitEvents(mask | (keys ? EV_EAPOL : 0), 1000);
		if (!got && rightAgain())
			got = mask & EV_FW_ERROR;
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

/* ---- scan, join, leave (the control thread) --------------------------------------------------------------- */

int Rtw89Backend::doScan(const WiFiScanRequest &q)
{
	int r = restartIfNeeded();
	if (r)
		return r;
	bool any = q.nChannels == 0;
	for (int i = 0; i < q.nChannels && i < kWiFiMaxScanChannels; i++)
		any |= rtw_sta_channel_rule(q.channels[i]) != 0;
	if (!any)
		return kWiFiOK;                 /* only channels that are not allowed */
	struct rtw_sta_scan s = { q.channels, q.nChannels, q.ssid, q.ssidLen, q.passive };
	clearEvents(EV_SCAN_DONE);
	uint64_t t0 = nowMs();
	scanning = true;
	r = rtw_sta_scan(&s);
	if (r) {
		scanning = false;
		LOG("scan refused (%d)", r);
		return wifiErr(r);
	}
	uint32_t got = waitScan(EV_SCAN_DONE | EV_FW_ERROR | EV_QUIT, kScanMs);
	if (got & (EV_FW_ERROR | EV_QUIT))
		post(got & (EV_FW_ERROR | EV_QUIT));
	if (!(got & EV_SCAN_DONE)) {
		rtw_sta_scan_abort();
		if (!got) {
			LOG("the scan did not end");
			waitEvents(EV_SCAN_DONE, 1000);
			if (linkState == kLinkUp)
				post(EV_BEACON_MISS);   /* is the card back on our channel? checkAp() asks the AP */
		}
	}
	scanning = false;
	/* (counts only: names and addresses of networks have no place in the log) */
	int seen = 0, five = 0, best = -128;
	for (int i = 0; i < kMaxScan; i++)
		if (bss[i].valid && bss[i].seenAt >= t0) {
			seen++;
			five += bss[i].r.band == kWiFiBand5GHz;
			best = bss[i].r.rssi > best ? bss[i].r.rssi : best;
		}
	if (seen)
		LOG("scan: %d networks, %d of them on 5 GHz, strongest %d dBm", seen, five, best);
	else
		LOG("scan: no network");
	if (seen) {
		for (int i = 0; i < kMaxScan; i++)
			if (bss[i].valid && bss[i].seenAt >= t0)
				deaf.heard(bss[i].r.channel, nowMs());
	} else if (up && linkState != kLinkUp && !(got & (EV_FW_ERROR | EV_QUIT)) && deaf.nothing(q, t0, nowMs())) {
		LOG("nothing heard any more where there were networks: the card starts anew (%u)", deaf.restarts);
		post(EV_FW_ERROR);
	}
	return got & EV_SCAN_DONE ? wifiErr(scanError == -125 ? 0 : scanError) : got ? kWiFiErrIO : kWiFiErrTimeout;
}

/* A network that can't be joined with WPA2 */
static bool onlyWPA3(uint32_t sec)
{
	return (sec & kWiFiSecWPA3SAE) && !(sec & kWiFiSecWPA2PSK);
}

const Bss *Rtw89Backend::findBss(const WiFiJoinParams &p)
{
	const Bss *best = nullptr;
	for (int i = 0; i < kMaxScan; i++) {
		const Bss &b = bss[i];
		if (!b.valid || b.r.ssidLen != p.ssidLen || memcmp(b.r.ssid, p.ssid, p.ssidLen) || nowMs() - b.seenAt > kBssMaxAgeMs)
			continue;
		if (memcmp(p.bssid, zeroMac, 6) && memcmp(p.bssid, b.r.bssid, 6))
			continue;
		/* (of several access points of one name one that takes WPA3 only is the last choice, unless WPA3 is what we join with) */
		const int less = !best || p.security == kWiFiSecWPA3SAE ? 0 : onlyWPA3(best->r.security) - onlyWPA3(b.r.security);
		if (!best || less > 0 || (!less && b.r.rssi > best->r.rssi))
			best = &b;
	}
	return best;
}

void Rtw89Backend::forgetBss(const uint8_t *bssid)
{
	for (int i = 0; i < kMaxScan; i++)
		if (bss[i].valid && !memcmp(bss[i].r.bssid, bssid, 6))
			bss[i].valid = false;
}

void Rtw89Backend::setLink(uint32_t state, int reason)
{
	if (linkState == state)
		return;
	linkState = state;
	if (state == kLinkDown)
		anxWipe(&wpa, sizeof wpa);      /* the network's key is not kept: a join brings its own */
	if (state == kLinkKeying)
		keyingSince = nowMs();
	sayAt = state == kLinkUp ? nowMs() + 30000 : 0;
	txGateFor(state, openNet, keysSet);
	if (!w3.hold(state, reason))
		client->wifiLinkChanged(state, reason);
}

/* the caller has sent what still goes out under the keys before */
int Rtw89Backend::installKey(bool pairwise, uint8_t idx, const uint8_t *key, uint32_t len, const uint8_t *rsc)
{
	if (len != 16 || idx > 3)
		return kWiFiErrInval;
	/* the key in use, handed over again (a repeated message 3 and a supplicant that falls for it): installing it would
	 * start the packet numbers over, so it stays as it is */
	KeyInUse &have = inUse[pairwise ? 4 : idx];
	if (have.set && !memcmp(have.key, key, 16))
		return kWiFiOK;
	if (pairwise && linkState != kLinkUp)
		txDrained(1000);                /* message 4 is still to go out in clear; when up, changePairwise() has waited */
	int r = rtw_sta_set_key(pairwise, idx, key, rsc);
	if (r) {
		LOG("%s key %u not installed (%d)", pairwise ? "pairwise" : "group", idx, r);
		return kWiFiErrIO;
	}
	memcpy(have.key, key, 16);
	have.set = true;
	return kWiFiOK;
}

/* a leave, another join or the end of the driver came while we ask */
bool Rtw89Backend::joinCancelled()
{
	IOLockLock(evLock);
	bool r = req == REQ_JOIN || req == REQ_DISCONNECT;
	IOLockUnlock(evLock);
	return r || !up;
}

int Rtw89Backend::doJoin(const WiFiJoinParams &p)
{
	struct {
		Rtw89Backend *b;
		const WiFiJoinParams &p;
		int once() { return b->joinOnce(p); }
		bool over() { return b->joinCancelled() || b->startAnew; }
		void say(int reason) { b->client->wifiLinkChanged(kLinkDown, reason); }
		void keep()             /* its beacon was heard a moment ago: no new search */
		{
			for (int i = 0; i < kMaxScan; i++)
				if (b->bss[i].r.ssidLen == p.ssidLen && !memcmp(b->bss[i].r.bssid, b->cur->r.bssid, 6)) {
					b->bss[i].seenAt = nowMs();
					b->bss[i].valid = true;
				}
		}
	} io = { this, p };
	return w3.join(p, io);
}

int Rtw89Backend::joinOnce(const WiFiJoinParams &p)
{
	if (linkState != kLinkDown)
		doDisconnect(3 /* leaving */, true);
	if (!w3.takes(p))
		return kWiFiErrUnsupported;
	const Bss *b = findBss(p);
	uint8_t ch = b ? b->r.channel : p.channel;
	if (macDirty) {
		/* a card that starts anew has heard nothing yet, and on most channels nothing may be sent before that */
		int r = restartIfNeeded();
		if (r)
			return r;
		for (int i = 0; i < kMaxScan; i++)
			bss[i].valid = false;
		b = nullptr;
	}
	/* (one channel takes a tenth of a second, and a beacon can be missed) */
	int scanned = -1;
	for (int i = 0; !b && i < (ch ? 3 : 1); i++) {
		WiFiScanRequest q;
		bzero(&q, sizeof q);
		memcpy(q.ssid, p.ssid, p.ssidLen);
		q.ssidLen = p.ssidLen;
		if (ch) { q.nChannels = 1; q.channels[0] = ch; }
		scanned = doScan(q);
		b = findBss(p);
	}
	if (scanned != -1)
		client->wifiScanDone(scanned);
	if (!b) {
		LOG("join: network not found");
		return kWiFiErrNotFound;
	}
	if (const char *why = p.security == kWiFiSecWPA2PSK ? cantJoin(b->ies, b->r.iesLen) : nullptr) {
		LOG("this network can't be joined: %s", why);
		return kWiFiErrUnsupported;
	}
	int r = w3.choose(p, b->ies, b->r.iesLen);      /* required protection of management frames is judged there: some of the cards have it */
	if (r)
		return r;
	*cur = *b;
	cur->r.ies = cur->ies;
	externalSupplicant = (p.flags & kJoinExternalSupplicant) != 0;
	openNet = p.security == kWiFiSecOpen;
	keysSet = false;
	bool own = !openNet && !externalSupplicant;
	if (own) {
		memcpy(wpa.spa, mac, 6);
		if ((r = w3.prepare(&wpa, p, cur->r, cur->ies)))
			return r;
	}
	/* (no names or addresses in the log: it goes into bug reports) */
	LOG("joining a network on channel %u (%s)", cur->r.channel, w3.name(openNet));
	bzero(inUse, sizeof inUse);
	dropTx();
	IOLockLock(evLock);
	events &= ~(EV_AUTH | EV_ASSOC | EV_EAPOL | EV_DEAUTH | EV_BEACON_MISS | EV_CSA | EV_FORGOTTEN);
	earlyEapolLen = 0;
	w3.listen(w3.wpa3);
	IOLockUnlock(evLock);
	setLink(kLinkAssociating, 0);

	struct rtw_sta_bss sb;
	bzero(&sb, sizeof sb);
	memcpy(sb.bssid, cur->r.bssid, 6);
	sb.channel = cur->r.channel;
	sb.beacon_int = cur->r.beaconInterval;
	sb.capability = cur->r.capability;
	sb.ies = cur->ies;
	sb.ies_len = cur->r.iesLen;
	r = rtw_sta_join(&sb);
	if (!r && w3.protect)
		r = rtw_sta_protect();
	if (r) {
		LOG("join: channel or network refused (%d)", r);
		doDisconnect(1, false);
		return wifiErr(r);
	}

	bool ok = false;
	if (w3.wpa3) {
		struct {
			Rtw89Backend *b;
			bool cancelled() { return b->joinCancelled(); }
			int send(const uint8_t *f, uint32_t n) { return rtw_sta_tx_mgmt(0x00b0, f, n); }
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
				forgetBss(cur->r.bssid);
			doDisconnect(r > 0 ? (uint16_t)r : 1, false);   /* this one the front end hears, not what we return */
			return r;
		}
		ok = true;
	}
	/* authentication: open system */
	for (int attempt = 0; attempt < kJoinTries && !ok && !joinCancelled(); attempt++) {
		static const uint8_t open[6] = { 0, 0, 1, 0, 0, 0 };    /* algorithm 0, transaction 1, status 0 */
		rtw_sta_tx_mgmt(0x00b0, open, sizeof open);
		if (!(waitEvents(EV_AUTH, kJoinAnswerMs) & EV_AUTH))
			continue;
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
	if (!ok && joinCancelled()) {
		LOG("join: called off");
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	if (!ok) {
		LOG("authentication timed out");
		forgetBss(cur->r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	LOG("authenticated");
	r = rtw_sta_authenticated();
	uint8_t body[700];
	int n = r ? r : rtw_sta_assoc_body(body, sizeof body, cur->r.ssid, cur->r.ssidLen, own ? wpa.ie : p.extraIEs,
	    own ? (size_t)wpa.ie_len : p.extraIEsLen);
	if (n < 0) {
		LOG("join: no association request (%d)", n);
		doDisconnect(1, false);
		return wifiErr(n);
	}
	ok = false;
	int comebacks = 0;
	for (int attempt = 0; attempt < kJoinTries && !ok && !joinCancelled(); attempt++) {
		rtw_sta_tx_mgmt(0x0000, body, (size_t)n);
		if (!(waitEvents(EV_ASSOC, kJoinAnswerMs) & EV_ASSOC))
			continue;
		uint8_t ies[sizeof mgmtFrame];
		IOLockLock(evLock);
		uint16_t st = mgmtLen >= 30 ? le16(mgmtFrame + 26) : 0xffff;
		aid = mgmtLen >= 30 ? (le16(mgmtFrame + 28) & 0x3fff) : 0;
		uint32_t iesLen = mgmtLen >= 30 ? mgmtLen - 30 : 0;
		memcpy(ies, mgmtFrame + 30, iesLen);
		IOLockUnlock(evLock);
		uint32_t later = st == 30 && w3.protect && comebacks < 2 ? anx_pmf_comeback_ms(ies, iesLen) : 0;
		if (later) {
			/* it still has us from before (we slept, or went without a word) and asks that station first whether it lives;
			 * when no answer comes it takes us */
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
		r = rtw_sta_associated(aid, ies, iesLen);
	}
	if (!ok && joinCancelled()) {
		LOG("join: called off");
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	if (!ok) {
		LOG("association timed out");
		forgetBss(cur->r.bssid);
		doDisconnect(1, false);
		return kWiFiErrTimeout;
	}
	if (r) {
		LOG("join: the driver did not take the association (%d)", r);
		doDisconnect(1, true);
		return wifiErr(r);
	}
	LOG("associated, AID %u", aid);
	if (p.security == kWiFiSecOpen) {
		if ((r = rtw_sta_authorize())) {
			doDisconnect(1, true);
			return wifiErr(r);
		}
		setLink(kLinkUp, 0);
		LOG("link up (open network)");
		return kWiFiOK;
	}
	setLink(kLinkKeying, 0);
	if (!externalSupplicant)
		return shake();
	/* the front end runs the handshake and calls setKey(); message 1 may be here already */
	uint8_t first[sizeof earlyEapol];
	IOLockLock(evLock);
	uint32_t early = earlyEapolLen;
	memcpy(first, earlyEapol, early);
	earlyEapolLen = 0;
	IOLockUnlock(evLock);
	if (early) {
		stats.rxPackets++;
		stats.rxBytes += early;
		client->wifiRxPacket(first, early);
	}
	return kWiFiOK;
}

/* the 4-way handshake: as long as wpa_supplicant gives it, since an AP says each of its messages again for seconds */
int Rtw89Backend::shake()
{
	uint64_t deadline = nowMs() + kKeyingMs;
	while (nowMs() < deadline && !wpa.done) {
		uint32_t got = waitEvents(EV_EAPOL | EV_DEAUTH | EV_FW_ERROR | EV_CSA | EV_QUIT, 500);
		if (got & (EV_FW_ERROR | EV_QUIT)) {
			post(got & (EV_FW_ERROR | EV_QUIT));
			doDisconnect(1, false);
			return kWiFiErrIO;
		}
		if (!up) {      /* sleep: it waits for this join, and not the ten seconds an access point may be silent */
			doDisconnect(1, false);
			return kWiFiErrNotUp;
		}
		if (got & (EV_DEAUTH | EV_CSA)) {
			doDisconnect(got & EV_DEAUTH ? deauthReason : 4, false);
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
	int r = rtw_sta_authorize();
	if (r) {
		doDisconnect(1, true);
		return wifiErr(r);
	}
	keysSet = true;
	setLink(kLinkUp, 0);
	LOG("link up (%s, CCMP keys in the card%s)", w3.wpa3 ? "WPA3" : "WPA2-PSK", w3.protect ? ", protected management frames" : "");
	return kWiFiOK;
}

/* the key for the access point's management frames to all, which came with its group key. Without a right one none of them is believed */
void Rtw89Backend::installIgtk()
{
	int r = rtw_sta_set_mgmt_key((unsigned)wpa.igtk_id, wpa.igtk, wpa.igtk_ipn);
	LOG("key %d for the access point's management frames: %s", wpa.igtk_id, r < 0 ? "not usable" : r ? "installed" : "in use already");
}

int Rtw89Backend::setKey(const WiFiKey &k)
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
	if (!r && k.pairwise && linkState == kLinkKeying) {
		if ((r = wifiErr(rtw_sta_authorize())))
			return r;
		keysSet = true;
		setLink(kLinkUp, 0);
	}
	return r;
}

/* a new pairwise key while the link is up. On an error the gate stays shut and the caller leaves */
int Rtw89Backend::changePairwise(const uint8_t *key, uint32_t len)
{
	if (len == 16 && inUse[4].set && !memcmp(inUse[4].key, key, 16))
		return kWiFiOK;
	uint64_t t0 = nowMs();
	int r = holdTx() ? installKey(true, 0, key, len, nullptr) : kWiFiErrTimeout;
	LOG("pairwise rekey: %s after %llu ms", r ? "failed, leaving" : "done", nowMs() - t0);
	txGateFor(linkState, openNet, !r);
	client->wifiTxSpace();
	return r;
}

void Rtw89Backend::doDisconnect(uint16_t reason, bool sendDeauth)
{
	txStop(kGateShut, [] { IOSleep(1); });
	dropTx();
	if (rtw_sta_leave(sendDeauth && linkState != kLinkDown ? reason : 0)) {
		LOG("frames left in the card on leaving: it starts anew");
		startAnew = true;
		if (up)                         /* else powerOff() is about to stop it */
			post(EV_FW_ERROR);
	}
	keysSet = false;
	bzero(inUse, sizeof inUse);
	setLink(kLinkDown, reason);
}

/* the firmware has missed the AP's beacons: ask the AP, as Linux does, and leave when it does not answer */
void Rtw89Backend::checkAp()
{
	uint8_t body[2 + kWiFiMaxSSID + 10];
	uint32_t o = 0;
	body[o++] = 0; body[o++] = cur->r.ssidLen;
	memcpy(body + o, cur->r.ssid, cur->r.ssidLen); o += cur->r.ssidLen;
	static const uint8_t rates[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
	memcpy(body + o, rates, sizeof rates); o += sizeof rates;
	clearEvents(EV_AP_SEEN);
	for (int i = 0; i < 3; i++) {
		rtw_sta_tx_mgmt(0x0040, body, o);
		if (waitEvents(EV_AP_SEEN, 300) & EV_AP_SEEN)
			return;
	}
	LOG("the AP sends no beacons and does not answer: link lost");
	forgetBss(cur->r.bssid);
	doDisconnect(4 /* inactivity */, false);
}

/* EAPOL while the link is up: the AP's group key handshake, or a new 4-way handshake. The answers go out under the
 * pairwise key in place */
void Rtw89Backend::rekey()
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
	/* message 4 goes out under the old key, behind the frames already queued */
	if ((ev & ANX_WPA_EV_INSTALL_PTK) && !holdTx()) {
		LOG("pairwise rekey: the card does not let go of its frames, leaving");
		doDisconnect(1, true);
		return;
	}
	if (ev & ANX_WPA_EV_SEND)
		sendEapol(out, outLen);
	if (ev & ANX_WPA_EV_INSTALL_PTK) {
		int r = changePairwise(anx_wpa_tk(&wpa), 16);
		if (r) {
			doDisconnect(1, true);
			return;
		}
	}
	if (ev & ANX_WPA_EV_INSTALL_GTK)
		LOG("group key %d from the AP: %s", wpa.gtk_idx, installKey(false, (uint8_t)wpa.gtk_idx, wpa.gtk,
		    (uint32_t)wpa.gtk_len, wpa.gtk_rsc) ? "not installed" : "installed");
	if (ev & ANX_WPA_EV_INSTALL_IGTK)
		installIgtk();
}

/* the firmware died: the driver's own state is thrown away too, and powerOn() begins with the card's reset */
void Rtw89Backend::fatal()
{
	LOG("firmware error: the device is stopped");
	txStop(kGateShut, [] { IOSleep(1); });
	up = false;
	scanning = keysSet = false;
	dropTx();
	unprobe();
	if (linkState != kLinkDown)
		setLink(kLinkDown, kWiFiErrIO);
	ctlBusy = false;
	client->wifiFatalError(kWiFiErrIO);
}

/* Asleep the card has no power: its firmware and all its registers are gone. So it is stopped before and given up entirely; on
 * waking the front end hears of a fatal error, which it answers with powerOn(), and that begins with the card's reset. A start or
 * stop that runs, or the control thread giving up a dead card, ends first: what they use is freed here. */
IOReturn Rtw89Backend::onSleepWake(void *self, void *, UInt32 what, IOService *, void *arg, vm_size_t)
{
	Rtw89Backend *b = (Rtw89Backend *)self;
	if (what == kIOMessageSystemWillSleep || what == kIOMessageSystemWillPowerOff || what == kIOMessageSystemWillRestart) {
		b->asleep = true;
		__sync_synchronize();
		bool over = b->gate.wait();
		b->slept |= !over || b->up || b->awaitRadio;
		if (over) {
			b->stopCard();
			__sync_synchronize();
			for (int i = 0; i < 300 && b->ctlBusy; i++)
				IOSleep(10);
		}
		rtw_xnu_run(false);
		if (over && !b->ctlBusy)
			b->unprobe();
		else
			LOG("the card is still being %s as the machine goes down: its memory is left alone", over ? "stopped" : "started or stopped");
	} else if (what == kIOMessageSystemHasPoweredOn) {
		b->asleep = false;
		if (b->slept)
			b->post(EV_WOKE);
		b->slept = false;
	} else {
		return kIOReturnUnsupported;
	}
	if (arg)
		((sleepWakeNote *)arg)->returnValue = 0;        /* done already */
	return kIOReturnSuccess;
}

/* the machine's radio switch */
void Rtw89Backend::radioMoved()
{
	if (up && rtw_sta_radio_off()) {
		LOG("the radio was switched off");
		up = false;
		if (linkState != kLinkDown) {
			txStop(kGateShut, [] { IOSleep(1); });
			dropTx();
			rtw_sta_leave(0);
			bzero(inUse, sizeof inUse);
		}
		rtw_sta_stop();
		anaPCIQuiet(pci);
		scanning = keysSet = false;
		awaitRadio = true;
		if (linkState != kLinkDown)
			setLink(kLinkDown, kWiFiErrRadioOff);
		ctlBusy = false;
		client->wifiRadioBlocked(kRadioSwitchedOff);
	} else if (!up && awaitRadio) {
		rtw_sta_poll();
		if (rtw_sta_radio_off())
			return;
		awaitRadio = false;
		LOG("the radio is switched on again");
		client->wifiRadioBlocked(kRadioFree);
	}
}

void Rtw89Backend::ctlMain(void *arg, wait_result_t)
{
	((Rtw89Backend *)arg)->ctlLoop();
	((Rtw89Backend *)arg)->ctlRunning = false;
	thread_terminate(current_thread());
}

void Rtw89Backend::ctlLoop()
{
	while (!quitting) {
		uint32_t got = waitEvents(EV_REQUEST | EV_DEAUTH | EV_FW_ERROR | EV_QUIT | EV_EAPOL | EV_BEACON_MISS | EV_CSA |
		    EV_RADIO | EV_WOKE | EV_FORGOTTEN, 1000);
		if (quitting || (got & EV_QUIT))
			break;
		/* busy before looking at up, powerOff clears up before waiting for !busy: one of the two sees the other */
		ctlBusy = true;
		__sync_synchronize();
		if ((got & EV_WOKE) && !up) {
			ctlBusy = false;
			client->wifiFatalError(kWiFiErrSlept);
			continue;
		}
		if (!up) {
			if (awaitRadio)
				radioMoved();
			ctlBusy = false;
			continue;
		}
		if (nowMs() - polledAt >= 1000) {
			polledAt = nowMs();
			if (sayAt && polledAt >= sayAt && linkState == kLinkUp) {
				struct rtw_sta_state s;
				sayAt = 0;
				rtw_sta_get(&s);
				LOG("after 30 s: channel %u, %u MHz wide, %d dBm, sending at %u.%u Mbit/s; since its start %llu frames sent, %llu of them without "
				    "an answer; %llu received, %llu dropped, %llu replayed; %llu beacons", cur->r.channel, s.width_mhz,
				    s.signal, s.tx_rate_100k / 10, s.tx_rate_100k % 10, s.tx_ok + s.tx_fail, s.tx_fail, s.rx_frames,
				    s.rx_dropped, s.rx_replayed, s.beacons);
				if (s.rx_dropped + s.rx_replayed)
					LOG("so far %llu frames received, %llu not taken: %u sent twice, %llu replayed, %u unencrypted, %u in pieces, %u ahead of the keys",
					    s.rx_frames, s.rx_dropped + s.rx_replayed, s.rx_twice, s.rx_replayed, s.rx_clear, s.rx_pieces, s.rx_early);
			}
			rtw_sta_poll();                 /* (a firmware found dead is an EV_FW_ERROR: next time round) */
			if (rtw_sta_numbers_lost() && linkState == kLinkUp) {
				LOG("every frame from the access point counts as sent before: the link is made anew");
				doDisconnect(1 /* unspecified */, true);
			}
			if (!(got & EV_FW_ERROR) && rightAgain())
				got |= EV_FW_ERROR;
		}
		if (got & EV_FW_ERROR) {
			fatal();
			continue;
		}
		if ((got & EV_RADIO) && rtw_sta_radio_off()) {
			radioMoved();
			continue;
		}
		if ((got & EV_DEAUTH) && linkState != kLinkDown)
			doDisconnect(deauthReason, false);
		if ((got & EV_FORGOTTEN) && linkState == kLinkUp) {
			LOG("the access point does not know us any more: leaving");
			doDisconnect(2 /* authentication no longer valid */, true);
		}
		if ((got & EV_CSA) && linkState != kLinkDown) {
			LOG("the AP goes to channel %u%s: leaving", csaChannel, csaQuiet ? ", quiet until then" : "");
			forgetBss(cur->r.bssid);
			doDisconnect(4 /* inactivity */, !csaQuiet);
		}
		if ((got & EV_EAPOL) && linkState == kLinkUp && keysSet && !externalSupplicant)
			rekey();
		if ((got & EV_BEACON_MISS) && linkState == kLinkUp)
			checkAp();
		if (linkState == kLinkKeying && externalSupplicant && nowMs() - keyingSince > kKeyingMs) {
			LOG("external supplicant: no pairwise key after %u ms", (unsigned)kKeyingMs);
			doDisconnect(15 /* 4-way handshake timeout */, true);
			client->wifiLinkChanged(kLinkDown, kWiFiErrTimeout);
		}
		if (startAnew || !(got & EV_REQUEST)) {         /* (startAnew: fatal() comes next) */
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

/* ---- the front end's requests ----------------------------------------------------------------------------- */

int Rtw89Backend::startScan(const WiFiScanRequest &q)
{
	if (!up) return kWiFiErrNotUp;
	if (q.ssidLen > kWiFiMaxSSID || q.nChannels > kWiFiMaxScanChannels) return kWiFiErrInval;
	IOLockLock(evLock);
	if (req != REQ_NONE || scanning) { IOLockUnlock(evLock); return kWiFiErrBusy; }
	scanReq = q;
	req = REQ_SCAN;
	events |= EV_REQUEST;
	IOLockWakeup(evLock, &events, false);
	IOLockUnlock(evLock);
	return kWiFiOK;
}

int Rtw89Backend::abortScan()
{
	if (up && scanning)
		rtw_sta_scan_abort();
	return kWiFiOK;
}

int Rtw89Backend::setMacAddress(const uint8_t m[6])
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

int Rtw89Backend::join(const WiFiJoinParams &p)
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

int Rtw89Backend::disconnect(uint16_t reason)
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

void Rtw89Backend::getLinkInfo(WiFiLinkInfo *i) const
{
	bzero(i, sizeof *i);
	i->state = linkState;
	if (linkState == kLinkDown)
		return;
	memcpy(i->bssid, cur->r.bssid, 6);
	memcpy(i->ssid, cur->r.ssid, cur->r.ssidLen);
	i->ssidLen = cur->r.ssidLen;
	i->security = w3.security(openNet);
	i->channel = cur->r.channel;
	i->band = cur->r.band;
	i->noise = -95;
	i->aid = aid;
	struct rtw_sta_state s;
	rtw_sta_get(&s);
	i->rssi = s.signal ? s.signal : cur->r.rssi;
	i->txRateKbps = s.tx_rate_100k * 100;
	i->rxRateKbps = (s.rx_rate_100k ? s.rx_rate_100k : s.tx_rate_100k) * 100;
}

void Rtw89Backend::getStats(WiFiStats *out) const
{
	struct rtw_sta_state s;
	rtw_sta_get(&s);
	*out = stats;
	out->txErrors += s.tx_fail;
	out->rxDropped += s.rx_dropped + s.rx_replayed + notesLost;
	out->dropTwice += s.rx_twice;
	out->dropReplayed += (uint32_t)s.rx_replayed;
	out->dropClear += s.rx_clear;
	out->dropPieces += s.rx_pieces;
}

} /* namespace */

anxwifi::WiFiBackend *anxwifi_rtw89_create(IOService *, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x10ec)
		return nullptr;
	uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
	const struct rtw89_card *card = rtw89_card_find(dev);
	if (!card) {
		IOLog("AnathemaWiFi: 10ec:%04x is not supported (RTL8852CE and RTL8852AE only)\n", dev);
		return nullptr;
	}
	rtw_xnu_reserve();
	const uint8_t *fw;
	size_t fwLen;
	if (rtw_os_firmware(card->firmware, &fw, &fwLen)) {
		anx_fw_need(&card->firmware, 1);          /* the front end waits for it (anxFwAwait) and starts the card again */
		IOLog("AnathemaWiFi: no Realtek firmware for 10ec:%04x in this build, nor read from the disk yet\n", dev);
		return nullptr;
	}
	Rtw89Backend *b = new Rtw89Backend(pci, client, card);
	if (b && !b->attach()) {
		delete b;
		b = nullptr;
	}
	return b;
}
