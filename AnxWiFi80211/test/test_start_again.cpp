/* host test, built by test_start_again.sh, which takes the functions under test out of the driver's sources: a card that does not
 * start is tried again by itself, with longer and longer pauses, and not for ever.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../AnathemaWiFi/include/anx_restart.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("start again: line %d: %s\n", __LINE__, #c); bad++; } } while (0)
#define ALOG(...) ((void)0)
#define kAnxError (-1)
typedef int IOReturn;
enum { kIOReturnSuccess = 0, kAnxAborted = 1, kEvScanDone, kEvLinkStatus, kEvPowerChanged, kWiFiErrRadioOff = -46, kIdle = 0, kConnected };
struct anx_ev_link_status { uint8_t bssid[6]; int reason; };
struct apple80211_power_data { uint32_t power_state[4]; };
struct IO80211SkywalkInterface {};
static void bzero(anx_ev_link_status *p, size_t n) { memset((void *)p, 0, n); }

static uint64_t now = 1000;
static uint64_t uptimeMs() { return now; }
struct IOTimerEventSource { uint64_t at = 0; void setTimeoutMS(uint32_t ms) { at = now + ms; } };
struct Iface { void post(int, const void *, size_t) {} void disableDatapath() {} };
struct Backend {
	bool up = false; int answer = 0, starts = 0;
	int powerOn() { starts++; up = !answer; return answer; }
	bool isPoweredOn() { return up; }
	void abortScan() {} void disconnect(int) {}
};
struct AnxWiFiController {
	Backend card, *be = &card;
	Iface it, *iface = &it;
	IOTimerEventSource rt, *restartTimer = &rt, pt, *repostTimer = &pt;
	int restartFails = 0; AnxShortRuns shortRuns;
	bool going = false, radioOn = false, scanActive = false, looking = false, leaving = false, told = false;
	int phase = kIdle, ups = 0; struct { void left() {} } back;
	uint8_t joinBssid[6] = {};
	void waitForInterfaceName(IOTimerEventSource *) {}
	void postDriverAvailable(bool on) { told = on; }
	void stopScan() {}
	void radioIsUp() { ups++; postDriverAvailable(true); }
	void restartLater(bool failed = true);
	void startFailed();
	void restartTick(IOTimerEventSource *);
	IOReturn setPOWER(IO80211SkywalkInterface *, apple80211_power_data *d);
	int power(uint32_t on) { apple80211_power_data d = {{on, on, on, on}}; return setPOWER(nullptr, &d); }
	/* the clock runs until UNTIL; the longest pause between two tries */
	uint64_t run(uint64_t until)
	{
		uint64_t longest = 0, was = now;
		while (rt.at && rt.at <= until) {
			now = rt.at; rt.at = 0;
			longest = now - was > longest ? now - was : longest; was = now;
			restartTick(&rt);
		}
		now = until;
		return longest;
	}
};
#include "start_again.inc"
#define LOG(...) ((void)0)
#include "no_backend.inc"

int main()
{
	const uint64_t hour = 3600000;
	{	/* switched on, and the card starts at the fourth try only: nobody has to switch again */
		AnxWiFiController c; c.card.answer = -5;
		CHECK(c.power(1) == 0); CHECK(c.radioOn); CHECK(c.rt.at);
		c.run(now + 5000); CHECK(c.card.starts == 3);
		c.card.answer = 0; c.run(now + 10000);
		CHECK(c.card.up); CHECK(c.told); CHECK(c.ups == 1); CHECK(!c.rt.at);
	}
	{	/* it never starts: pauses grow, and there is an end; switched off and on it begins anew */
		AnxWiFiController c; c.card.answer = -5; c.power(1);
		uint64_t longest = c.run(now + 5 * hour);
		CHECK(c.card.starts == 11); CHECK(longest == 300000); CHECK(!c.rt.at);
		c.power(0); c.power(1); CHECK(c.card.starts == 12); CHECK(c.rt.at == now + 2000);
		c.power(0); c.run(now + hour); CHECK(c.card.starts == 12);      /* switched off: nothing */
	}
	{	/* starts each time and dies a second later: goes on, but seldom */
		AnxWiFiController c; c.power(1); int i; uint64_t from = now;
		for (i = 0; i < 100 && c.card.up; i++) { now += 1000; c.card.up = false; c.restartLater(); c.run(c.rt.at ? c.rt.at : now); }
		CHECK(i == 100); CHECK(now - from > 85 * 300000); CHECK(now - from < 95 * 300000);
	}
	{	/* one fault an hour is no reason to give up, nor is a machine that sleeps every few seconds */
		AnxWiFiController c; c.power(1); int i;
		for (i = 0; i < 50 && c.card.up; i++) { now += hour; c.card.up = false; c.restartLater(); CHECK(c.rt.at == now + 500); c.run(now + 1000); }
		for (; i < 100 && c.card.up; i++) { now += 3000; c.card.up = false; c.restartLater(false); CHECK(c.rt.at == now + 500); c.run(now + 1000); }
		CHECK(i == 100); CHECK(c.card.up);
	}
	{	/* the radio switch is off: no tries, until it is on again */
		AnxWiFiController c; c.card.answer = kWiFiErrRadioOff; c.power(1); CHECK(!c.rt.at);
		c.card.answer = 0; c.restartLater(false); c.run(now + 1000); CHECK(c.card.up);
	}
	/* the card answers only ones when its driver comes: no back end, and a later try all the same */
	CHECK(noBackend_AnxWiFiController(nullptr)); CHECK(!noBackend_AnxWiFiController(&bad)); CHECK(noBackend_AnathemaWiFi(nullptr)); CHECK(!noBackend_AnathemaWiFi(&bad));
	printf("start again: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
