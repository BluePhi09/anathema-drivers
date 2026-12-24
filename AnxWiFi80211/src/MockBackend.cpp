/*
 * MockBackend: a wifi_backend.h implementation with no hardware, for bringing up the IO80211 front end
 * (stage 2). Two fake networks; scans and joins complete after short delays on a thread call; transmitted
 * frames are counted and answered only for ARP who-has (the "gateway" 10.0.0.1 replies), so the data path can be
 * seen moving in both directions.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/thread_call.h>
#include "wifi_backend.h"

using namespace anxwifi;

namespace {

struct MockNet { uint8_t bssid[6]; const char *ssid; uint8_t channel; int8_t rssi; uint32_t security; };
const MockNet kNets[] = {
	{ { 0x02, 0x6d, 0x6f, 0x63, 0x6b, 0x01 }, "anathema-mock-open", 1, -42, kWiFiSecOpen },
	{ { 0x02, 0x6d, 0x6f, 0x63, 0x6b, 0x02 }, "anathema-mock-wpa2", 6, -55, kWiFiSecWPA2PSK },
};
const uint8_t kGwMac[6] = { 0x02, 0x6d, 0x6f, 0x63, 0x6b, 0xfe };

class MockBackend : public WiFiBackend {
public:
	MockBackend(WiFiBackendClient *c) : client(c)
	{
		tc = thread_call_allocate(&MockBackend::tick, this);
		lock = IOLockAlloc();
	}
	~MockBackend() override
	{
		if (tc) { thread_call_cancel_wait(tc); thread_call_free(tc); }
		if (lock) IOLockFree(lock);
	}
	int powerOn() override { up = true; return kWiFiOK; }
	void powerOff() override { up = false; link = kLinkDown; }
	bool isPoweredOn() const override { return up; }
	void getCapabilities(WiFiCapabilities *c) const override
	{
		bzero(c, sizeof *c);
		static const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x6d, 0x6f, 0x01 };
		memcpy(c->mac, mac, 6);
		c->bands = 1 << kWiFiBand2GHz;
		c->securities = kWiFiSecWPA2PSK;
		c->flags = kCapInternalSupplicant;
		c->maxScanSSIDs = 1;
		strlcpy(c->chip, "Mock Wi-Fi", sizeof c->chip);
		strlcpy(c->firmware, "mock-1", sizeof c->firmware);
	}
	int startScan(const WiFiScanRequest &) override
	{
		if (!up) return kWiFiErrNotUp;
		IOLockLock(lock);
		if (pending) { IOLockUnlock(lock); return kWiFiErrBusy; }
		pending = kScan;
		IOLockUnlock(lock);
		schedule(400);
		return kWiFiOK;
	}
	int abortScan() override { return kWiFiOK; }
	int join(const WiFiJoinParams &p) override
	{
		if (!up) return kWiFiErrNotUp;
		const MockNet *n = nullptr;
		for (const MockNet &m : kNets)
			if (strlen(m.ssid) == p.ssidLen && !memcmp(m.ssid, p.ssid, p.ssidLen)) n = &m;
		if (!n) return kWiFiErrNotFound;
		IOLockLock(lock);
		pending = kJoin1;
		cur = n;
		IOLockUnlock(lock);
		schedule(200);
		return kWiFiOK;
	}
	int disconnect(uint16_t) override
	{
		IOLockLock(lock);
		bool was = link != kLinkDown;
		link = kLinkDown;
		pending = kNone;
		IOLockUnlock(lock);
		if (was) client->wifiLinkChanged(kLinkDown, 3);
		return kWiFiOK;
	}
	int setKey(const WiFiKey &) override { return kWiFiOK; }
	int tx(const void *frame, size_t len) override
	{
		if (link != kLinkUp) return kWiFiErrNotUp;
		txPackets++;
		const uint8_t *f = (const uint8_t *)frame;
		/* ARP who-has (any target): answer as the gateway, so en0's input counters move */
		if (len >= 42 && f[12] == 0x08 && f[13] == 0x06 && f[20] == 0 && f[21] == 1) {
			uint8_t r[42];
			memcpy(r, f + 6, 6);            /* dst = asker */
			memcpy(r + 6, kGwMac, 6);
			r[12] = 0x08; r[13] = 0x06;
			memcpy(r + 14, f + 14, 6);      /* htype, ptype, hlen, plen */
			r[20] = 0; r[21] = 2;           /* reply */
			memcpy(r + 22, kGwMac, 6);
			memcpy(r + 28, f + 38, 4);      /* sender ip = the asked target */
			memcpy(r + 32, f + 22, 6);
			memcpy(r + 38, f + 28, 4);
			client->wifiRxPacket(r, sizeof r);
		}
		return kWiFiOK;
	}
	void getLinkInfo(WiFiLinkInfo *li) const override
	{
		bzero(li, sizeof *li);
		li->state = link;
		if (cur && link != kLinkDown) {
			memcpy(li->bssid, cur->bssid, 6);
			li->ssidLen = (uint8_t)strlen(cur->ssid);
			memcpy(li->ssid, cur->ssid, li->ssidLen);
			li->channel = cur->channel;
			li->rssi = cur->rssi;
			li->noise = -92;
			li->security = cur->security;
			li->txRateKbps = li->rxRateKbps = 54000;
		}
	}
	void getStats(WiFiStats *s) const override { bzero(s, sizeof *s); s->txPackets = txPackets; }

private:
	enum Pending { kNone, kScan, kJoin1, kJoin2 };
	void schedule(uint32_t ms)
	{
		uint64_t dl;
		clock_interval_to_deadline(ms, kMillisecondScale, &dl);
		thread_call_enter_delayed(tc, dl);
	}
	static void tick(thread_call_param_t p0, thread_call_param_t) { ((MockBackend *)p0)->run(); }
	void run()
	{
		IOLockLock(lock);
		Pending p = pending;
		pending = kNone;
		IOLockUnlock(lock);
		if (p == kScan) {
			for (const MockNet &n : kNets) {
				WiFiScanResult r;
				bzero(&r, sizeof r);
				memcpy(r.bssid, n.bssid, 6);
				r.ssidLen = (uint8_t)strlen(n.ssid);
				memcpy(r.ssid, n.ssid, r.ssidLen);
				r.channel = n.channel;
				r.band = kWiFiBand2GHz;
				r.rssi = n.rssi;
				r.noise = -92;
				r.beaconInterval = 100;
				r.capability = 0x0401 | (n.security ? 0x0010 : 0);
				r.security = n.security;
				uint8_t ies[64];
				size_t o = 0;
				ies[o++] = 0; ies[o++] = r.ssidLen; memcpy(ies + o, n.ssid, r.ssidLen); o += r.ssidLen;
				static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
				memcpy(ies + o, rates, sizeof rates); o += sizeof rates;
				ies[o++] = 3; ies[o++] = 1; ies[o++] = n.channel;
				if (n.security == kWiFiSecWPA2PSK) {   /* RSN: CCMP group, CCMP pairwise, PSK */
					static const uint8_t rsn[] = { 48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4,
					                               1, 0, 0x00, 0x0f, 0xac, 2, 0, 0 };
					memcpy(ies + o, rsn, sizeof rsn); o += sizeof rsn;
				}
				r.ies = ies;
				r.iesLen = (uint16_t)o;
				client->wifiScanResult(r);
			}
			client->wifiScanDone(0);
		} else if (p == kJoin1) {
			link = kLinkAssociating;
			client->wifiLinkChanged(kLinkAssociating, 0);
			if (cur->security == kWiFiSecWPA2PSK) {
				link = kLinkKeying;
				txOpen(kGateKeying);
				client->wifiLinkChanged(kLinkKeying, 0);
				IOLockLock(lock); pending = kJoin2; IOLockUnlock(lock);
				schedule(300);
			} else {
				link = kLinkUp;
				txOpen(kGateKeyed);
				client->wifiLinkChanged(kLinkUp, 0);
			}
		} else if (p == kJoin2) {
			link = kLinkUp;
			client->wifiLinkChanged(kLinkUp, 0);
		}
	}

	WiFiBackendClient *client;
	thread_call_t tc = nullptr;
	IOLock *lock = nullptr;
	volatile Pending pending = kNone;
	volatile uint32_t link = kLinkDown;
	const MockNet *cur = nullptr;
	bool up = false;
	uint64_t txPackets = 0;
};

} /* namespace */

anxwifi::WiFiBackend *anxwifi_mock_create(IOService *, anxwifi::WiFiBackendClient *client)
{
	return new MockBackend(client);
}

/* the mock answers ARP to whatever source address the stack uses, so a new station address needs no state */
void anxwifi_mock_set_mac(anxwifi::WiFiBackend *, const uint8_t *m)
{
	IOLog("AnxWiFi80211: mock: station MAC now %02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
}
