/*
 * wifi_backend.h: the narrow interface between a macOS Wi-Fi front end and a chip backend.
 *
 * Written by the anathema-wifi intel team from scratch. It contains nothing derived from Apple material: no Apple
 * class, type or constant appears here, and nothing in it describes IO80211Family. A front end (our Ethernet-style
 * AnathemaWiFi, or the clean team's IO80211 front end) owns the IOService that matched the PCI device; it creates a
 * backend for that device, hands it a client object for callbacks, and drives it through the calls below.
 *
 * Rules (stable: add, don't break):
 *  - All calls are made from thread context (never from a primary interrupt handler). Calls that talk to the
 *    firmware may block for up to a few hundred milliseconds; they say so below. tx() never blocks.
 *  - Callbacks (WiFiBackendClient) come from the backend's own threads (its work loop or its control thread).
 *    They must not call back into a blocking backend call; tx() and the getters are fine.
 *  - Frames crossing this interface are Ethernet II frames (dst, src, ethertype, payload), as a FullMAC chip would
 *    present them. The backend does 802.11 framing, association and (by default) the WPA2-PSK 4-way handshake.
 *    A front end that runs its own supplicant sets kJoinExternalSupplicant and gets the EAPOL frames (ethertype
 *    0x888e) through wifiRxPacket(), sends its replies with tx(), and installs keys with setKey().
 *  - Return codes are 0 for success or a negative errno-style value (kWiFiErr*).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_WIFI_BACKEND_H
#define ANX_WIFI_BACKEND_H

#include <stdint.h>
#include <stddef.h>

namespace anxwifi {

enum : int {
	kWiFiOK = 0,
	kWiFiErrIO = -5,          /* the device or its firmware failed */
	kWiFiErrSlept = -4,       /* (1.7) wifiFatalError() only: nothing failed, the machine slept and the card has to be started again */
	kWiFiErrNoMem = -12,
	kWiFiErrBusy = -16,       /* another operation (scan, join) is in progress, or the TX ring is full */
	kWiFiErrInval = -22,
	kWiFiErrNotUp = -50,      /* powerOn() has not succeeded */
	kWiFiErrNotFound = -2,    /* join: no such network seen */
	kWiFiErrTimeout = -60,
	kWiFiErrAuth = -13,       /* authentication, association or key agreement refused */
	kWiFiErrUnsupported = -45,
	kWiFiErrRadioOff = -46,   /* (1.6) the machine's radio switch is off, or the card is too hot */
};

/* (1.6) wifiRadioBlocked(): why the radio may not be used */
enum : int { kRadioFree = 0, kRadioSwitchedOff = 1, kRadioTooHot = 2 };

/* a password or key is done with: volatile, so that the compiler can't leave it out because nobody reads the memory again */
static inline void anxWipe(void *p, size_t n)
{
	for (volatile uint8_t *q = (volatile uint8_t *)p; n--; )
		*q++ = 0;
}

enum { kWiFiMaxSSID = 32, kWiFiMaxPassphrase = 63, kWiFiPMKLen = 32, kWiFiMaxScanChannels = 64 };

/* security of a network (bit mask in scan results, one value in JoinParams) */
enum WiFiSecurity : uint32_t {
	kWiFiSecOpen = 0,
	kWiFiSecWEP = 1u << 0,        /* reported in scans only; join() refuses it */
	kWiFiSecWPAPSK = 1u << 1,     /* reported in scans only (WPA1/TKIP) */
	kWiFiSecWPA2PSK = 1u << 2,    /* RSN, AKM PSK, CCMP */
	kWiFiSecWPA2Enterprise = 1u << 3, /* RSN, AKM 802.1X: needs kJoinExternalSupplicant */
	kWiFiSecWPA3SAE = 1u << 4,    /* reported in scans; joins only by a driver that lists it in its securities, with passphrase */
};

enum WiFiBand : uint8_t { kWiFiBand2GHz = 0, kWiFiBand5GHz = 1, kWiFiBand6GHz = 2 };

struct WiFiCapabilities {
	uint8_t mac[6];               /* the permanent address from the NVM / OTP */
	uint8_t bands;                /* bit per WiFiBand */
	uint8_t reserved0;
	uint32_t securities;          /* WiFiSecurity bits join() accepts */
	uint32_t flags;               /* kCap* */
	uint16_t maxScanSSIDs;
	uint16_t reserved1;
	char chip[48];                /* e.g. "Intel Wi-Fi 6 AX200" */
	char firmware[64];            /* firmware name/version string */
};
enum : uint32_t {
	kCapHardwareCrypto = 1u << 0,   /* CCMP runs in the device */
	kCapInternalSupplicant = 1u << 1, /* the backend can do WPA2-PSK itself */
	kCapExternalSupplicant = 1u << 2, /* EAPOL can be passed to the front end */
	kCapProtectedMgmt = 1u << 3,    /* 802.11w: protected management frames, with its own supplicant */
};

struct WiFiScanRequest {
	uint8_t ssid[kWiFiMaxSSID];   /* directed scan for this SSID when ssidLen > 0 (else broadcast) */
	uint8_t ssidLen;
	uint8_t nChannels;            /* 0: every channel the device allows */
	uint8_t channels[kWiFiMaxScanChannels]; /* IEEE channel numbers (1-14 2.4 GHz, 36-177 5 GHz) */
	uint8_t passive;              /* 1: no probe requests */
};

struct WiFiScanResult {
	uint8_t bssid[6];
	uint8_t ssid[kWiFiMaxSSID];
	uint8_t ssidLen;
	uint8_t channel;
	uint8_t band;                 /* WiFiBand */
	int8_t rssi;                  /* dBm */
	int8_t noise;                 /* dBm, 0 if unknown */
	uint8_t reserved;
	uint16_t capability;          /* the 802.11 capability field */
	uint16_t beaconInterval;      /* TU */
	uint32_t security;            /* WiFiSecurity bits */
	uint64_t tsf;
	const uint8_t *ies;           /* the information elements of the beacon/probe response; valid during the call */
	uint16_t iesLen;
	uint16_t reserved2;
};

struct WiFiJoinParams {
	uint8_t ssid[kWiFiMaxSSID];
	uint8_t ssidLen;
	uint8_t bssid[6];             /* all zero: any BSS with this SSID (the strongest from the last scan) */
	uint8_t channel;              /* 0: from the scan */
	uint32_t security;            /* one WiFiSecurity value */
	char passphrase[kWiFiMaxPassphrase + 1]; /* WPA2-PSK: 8..63 characters, NUL-terminated, or ... */
	uint8_t pmk[kWiFiPMKLen];     /* ... the PMK itself when hasPMK */
	uint8_t hasPMK;
	uint8_t reserved[3];
	uint32_t flags;               /* kJoin* */
	const uint8_t *extraIEs;      /* appended to the association request (e.g. the front end's own RSN IE);
	                               * join() copies them (up to 256 bytes), so the buffer need not outlive the call */
	uint16_t extraIEsLen;
};
enum : uint32_t {
	kJoinExternalSupplicant = 1u << 0, /* the front end does the key agreement (EAPOL up, setKey down) */
};

enum WiFiLinkState : uint32_t {
	kLinkDown = 0,
	kLinkAssociating = 1,         /* authenticating / associating */
	kLinkKeying = 2,              /* associated, waiting for the key agreement */
	kLinkUp = 3,                  /* the port is open: data flows */
};

struct WiFiLinkInfo {
	uint32_t state;               /* WiFiLinkState */
	uint8_t bssid[6];
	uint8_t ssid[kWiFiMaxSSID];
	uint8_t ssidLen;
	uint8_t channel;
	uint8_t band;
	int8_t rssi;
	int8_t noise;
	uint8_t reserved;
	uint16_t aid;
	uint32_t security;
	uint32_t txRateKbps;
	uint32_t rxRateKbps;
};

struct WiFiKey {
	uint8_t pairwise;             /* 1: pairwise (TK), 0: group (GTK) */
	uint8_t index;                /* key id 0..3 */
	uint8_t cipher;               /* kCipherCCMP */
	uint8_t keyLen;               /* 16 for CCMP */
	uint8_t key[32];
	uint8_t rsc[8];               /* receive sequence counter, little endian (group keys) */
	uint8_t addr[6];              /* the peer, for a pairwise key */
};
enum : uint8_t { kCipherNone = 0, kCipherCCMP = 2 };

struct WiFiStats {
	uint64_t txPackets, txBytes, txErrors;
	uint64_t rxPackets, rxBytes, rxErrors, rxDropped;
	uint64_t beacons;
	int8_t rssi;                  /* last known, dBm */
	int8_t noise;
	uint8_t reserved[6];
	/* (1.7) what rxDropped is made of, where the backend says it */
	uint32_t dropTwice;           /* sent again by the access point, which had not heard our acknowledgement: harmless */
	uint32_t dropReplayed;        /* a packet number that is not new */
	uint32_t dropClear;           /* unencrypted in a protected network */
	uint32_t dropPieces;          /* fragments, aggregates and split buffers nobody asked for */
};

/* Implemented by the front end. */
class WiFiBackendClient {
public:
	virtual void wifiScanResult(const WiFiScanResult &r) = 0;
	virtual void wifiScanDone(int status) = 0;                /* 0, or kWiFiErr* when aborted/failed */
	/* every change of WiFiLinkState; reason is the 802.11 reason/status code (> 0), 0, or a kWiFiErr* code (< 0)
	 * when a join() failed (not found, authentication/association refused or timed out, wrong passphrase) */
	virtual void wifiLinkChanged(uint32_t state, int reason) = 0;
	/* an Ethernet II frame for the host stack (and EAPOL with kJoinExternalSupplicant) */
	virtual void wifiRxPacket(const uint8_t *frame, size_t len) = 0;
	/* the backend has stopped (firmware error, device gone); everything must be redone from powerOn() */
	virtual void wifiFatalError(int code) { (void)code; }
protected:
	virtual ~WiFiBackendClient() {}
public:
	/* (1.3) tx() said kWiFiErrBusy (the TX ring was full) and there is room again: the front end restarts its
	 * output queue. Called from the backend's interrupt path; may come without a preceding Busy. */
	virtual void wifiTxSpace() {}
	/* (1.6) the backend stopped because the radio may not be used (kRadio*: the machine's switch, the heat), after
	 * wifiLinkChanged(kLinkDown, kWiFiErrRadioOff). kRadioFree: it may again, and the front end calls powerOn() if it
	 * still wants the card. powerOn() itself answers kWiFiErrRadioOff while the switch is off; the backend then
	 * listens for it, and reports kRadioFree. Called from the backend's control thread. */
	virtual void wifiRadioBlocked(int why) { (void)why; }
	/* (1.8) every beacon (never a probe response) of the access point we are with, scanning or not: the whole 802.11
	 * frame from its frame control on, without the check sum; valid during the call. Only a beacon says whether a
	 * network hides its name: a probe response to that name always carries it. */
	virtual void wifiBeacon(const uint8_t *frame, size_t len) { (void)frame; (void)len; }
};

class WiFiBackend {
public:
	virtual ~WiFiBackend() {}

	/* (1.9) what a front end calls to send a frame, instead of tx(), whose answers it gives: no frame passes that the
	 * state of the link and its key does not allow, whatever the card would do with it. Never blocks. */
	int send(const void *frame, size_t len)
	{
		const uint8_t *eth = (const uint8_t *)frame;
		if (len < 14)
			return kWiFiErrInval;
		/* counted before the gate is looked at: txStop() sets the gate, then waits for the count */
		__sync_fetch_and_add(&txInside, 1);
		int g = txGate, r;
		if (g == kGateHeld)
			r = kWiFiErrBusy;
		else if (g == kGateOpenNet || g == kGateKeyed || (g == kGateKeying && eth[12] == 0x88 && eth[13] == 0x8e))
			r = tx(frame, len);
		else
			r = kWiFiErrNotUp;
		__sync_fetch_and_sub(&txInside, 1);
		return r;
	}

	/* boot the firmware and read the NVM. Blocks (up to ~2 s). */
	virtual int powerOn() = 0;
	/* stop the device; drops the link without callbacks. Blocks briefly. */
	virtual void powerOff() = 0;
	virtual bool isPoweredOn() const = 0;
	virtual void getCapabilities(WiFiCapabilities *caps) const = 0;

	/* results arrive through wifiScanResult(), then one wifiScanDone(). Returns at once. */
	virtual int startScan(const WiFiScanRequest &req) = 0;
	virtual int abortScan() = 0;

	/* starts associating; progress through wifiLinkChanged(). Returns at once (kWiFiErrBusy if busy). */
	virtual int join(const WiFiJoinParams &p) = 0;
	/* leaves the network (deauthentication with REASON) and reports kLinkDown. Returns at once. */
	virtual int disconnect(uint16_t reason) = 0;
	/* install a key (kJoinExternalSupplicant only; the internal supplicant installs its own). May block. */
	virtual int setKey(const WiFiKey &k) = 0;

	/* the backend's part of send(). Queue one Ethernet II frame for transmission. Never blocks: kWiFiErrBusy when full, kWiFiErrNotUp when the
	 * port is not open (EAPOL may be sent from kLinkKeying). */
	virtual int tx(const void *frame, size_t len) = 0;

	virtual void getLinkInfo(WiFiLinkInfo *info) const = 0;
	virtual void getStats(WiFiStats *stats) const = 0;

	/* (1.2) the station address, e.g. a random locally administered one. Call only while not associated (no
	 * join or scan in progress): kWiFiErrBusy otherwise; kWiFiErrInval for a group address. All zero restores
	 * the device's own address. It applies to the following scans and joins (frame headers, the firmware's
	 * MAC context, the 4-way handshake), survives powerOff()/powerOn(), and is what getCapabilities() reports
	 * from then on. The front end updates the network interface's own address itself. */
	virtual int setMacAddress(const uint8_t mac[6]) { (void)mac; return kWiFiErrUnsupported; }

	/* (1.5) the country the machine is in: two capital letters, or "00" when nobody knows (the state at creation).
	 * A backend that takes it applies the country's radio rules, and the world's strictest while it is "00".
	 * Any time, before powerOn() too; returns at once. Pass only what someone said (the user, macOS): never a guess. */
	virtual int setCountry(const char cc[2]) { (void)cc; return kWiFiErrUnsupported; }

protected:
	/* (1.9) the gate of send(). Shut until the backend says otherwise: one that never does sends nothing */
	enum TxGate : int {
		kGateShut = 0,
		kGateKeying,            /* EAPOL only */
		kGateOpenNet,           /* everything: a network without encryption */
		kGateKeyed,             /* everything: the card has the pairwise key */
		kGateHeld,              /* the key is being changed: Busy; wifiTxSpace() when it is over */
	};
	void txOpen(TxGate g) { __sync_synchronize(); txGate = g; __sync_synchronize(); }
	/* the gate for a link state; up in a protected network without a key is shut */
	void txGateFor(uint32_t state, bool openNet, bool keyed)
	{
		txOpen(state == kLinkUp ? (openNet ? kGateOpenNet : keyed ? kGateKeyed : kGateShut) :
		    state == kLinkKeying ? kGateKeying : kGateShut);
	}
	/* shut or hold the gate, and wait until nobody is in tx() any more: from here on the card's queue only gets shorter.
	 * SLEEP1 sleeps a millisecond. Not with a lock held that tx() takes */
	template<class F> bool txStop(TxGate g, F sleep1)
	{
		txOpen(g);
		for (int i = 0; i < 1000; i++) {
			if (!txInside)          /* seen once is enough: whoever comes now is sent away */
				return true;
			sleep1();
		}
		return false;
	}
private:
	volatile int txGate = kGateShut, txInside = 0;
};

} /* namespace anxwifi */

/*
 * Backend factories. OWNER is the front end's IOService (it owns the work loop and interrupt sources the backend
 * creates); PCI is the matched IOPCIDevice (passed as void * so this header needs no IOKit include). Returns NULL
 * when the device is not supported. Delete the backend with `delete` after powerOff().
 */
class IOService;
anxwifi::WiFiBackend *anxwifi_intel_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_qwx_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_mt76_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_rtw89_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_rtw88_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_ath9k_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_ath10k_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
anxwifi::WiFiBackend *anxwifi_dvm_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);
/* (1.4) the backend for whatever card PCI is, among those this kext was built with (src/backend_select.cpp): what a
 * front end calls */
anxwifi::WiFiBackend *anxwifi_backend_create(IOService *owner, void *pci, anxwifi::WiFiBackendClient *client);

#endif /* ANX_WIFI_BACKEND_H */
