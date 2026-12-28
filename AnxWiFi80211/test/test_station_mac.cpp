/* The controller's own setStationMac, over a card that takes an address only while idle. test_station_mac.sh takes it out of the source.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../include/anx_station_mac.h"

typedef int IOReturn;
enum { kIOReturnSuccess = 0, kWiFiErrBusy = 100, kWiFiErrInval, kWiFiErrUnsupported, kAnxBadArgument, kAnxUnsupported, kAnxError };
enum { kIdle, kConnected };
#define ALOG(...) ((void)0)

static int bad;
#define CHECK(c) do { if (!(c)) { printf("station mac: line %d: %s\n", __LINE__, #c); bad++; } } while (0)

static const uint8_t own[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}, a[6] = {0x02, 1, 1, 1, 1, 1}, b[6] = {0x06, 2, 2, 2, 2, 2}, group[6] = {0x03};
static struct Card {
	uint8_t mac[6]; int busy = 0, calls = 0, left = 0; bool able = true;      /* busy: so many answers, -1 for ever */
	int setMacAddress(const uint8_t *m) {
		static const uint8_t zero[6] = {};
		calls++;
		if (!able) return kWiFiErrUnsupported;
		if (m[0] & 1) return kWiFiErrInval;
		if (busy) { if (busy > 0) busy--; return kWiFiErrBusy; }
		memcpy(mac, memcmp(m, zero, 6) ? m : own, 6); return 0;
	}
	int disconnect(int) { left++; return 0; }
} card;
static void anxwifi_mock_set_mac(Card *, const uint8_t *) {}
static int slept;
static void IOSleep(int ms) { slept += ms; }
static uint64_t uptimeMs() { return 1; }

struct AnxWiFiController {
	Card *be = &card; bool mockBackend = false, moving = false; uint64_t movingMs = 0; int phase = kIdle; AnxStationMac stationMac;
	IOReturn setStationMac(const uint8_t *m); int giveStationMac();
	AnxWiFiController() { card = Card(); memcpy(card.mac, own, 6); stationMac.begin(own); slept = 0; }
};
#include "station_mac.inc"
static bool has(const uint8_t *m) { return !memcmp(card.mac, m, 6); }

int main()
{
	{ AnxWiFiController c; CHECK(!c.setStationMac(own) && !card.calls); CHECK(!c.setStationMac(a) && has(a)); CHECK(!c.setStationMac(a) && card.calls == 1);
	  CHECK(!c.setStationMac(b) && has(b)); CHECK(!c.setStationMac(own) && has(own)); }             /* and back to the card's own */
	{ AnxWiFiController c; card.busy = -1; CHECK(!c.setStationMac(a) && has(own) && !card.left);      /* a scan runs: kept ... */
	  CHECK(c.giveStationMac() == kWiFiErrBusy && slept >= 100 && slept <= 1000);                     /* ... no join with the wrong one ... */
	  card.busy = 3; CHECK(!c.giveStationMac() && has(a)); int n = card.calls; CHECK(!c.giveStationMac() && card.calls == n); }
	{ AnxWiFiController c; card.busy = 1; c.setStationMac(a); c.setStationMac(b); CHECK(has(b)); card.busy = 1; c.setStationMac(a); c.setStationMac(b); CHECK(!c.giveStationMac() && has(b)); }
	{ AnxWiFiController c; c.phase = kConnected; card.busy = -1; CHECK(!c.setStationMac(a) && card.left == 1 && c.moving); c.setStationMac(b); CHECK(card.left == 1); }
	{ AnxWiFiController c; c.phase = kConnected; CHECK(!c.setStationMac(own) && !card.left); }       /* nothing new: the link stays */
	{ AnxWiFiController c; CHECK(c.setStationMac(group) == kAnxBadArgument && has(own) && !c.giveStationMac()); }
	{ AnxWiFiController c; card.able = false; CHECK(c.setStationMac(a) == kAnxUnsupported && !c.giveStationMac()); }
	printf("station mac: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
