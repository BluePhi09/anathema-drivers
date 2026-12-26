/* host test, built by test_restart.sh. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdint.h>
#include "../../AnathemaWiFi/include/anx_restart.h"

static int bad, lines;
#define CHECK(c) do { if (!(c)) { printf("restart: line %d: %s\n", __LINE__, #c); bad++; } } while (0)
#define ALOG(...) (lines++)
enum { kWiFiErrRadioOff = -7, kEvPowerChanged = 1 };

static uint64_t now;
static uint64_t uptimeMs() { return now; }
struct IOTimerEventSource { uint64_t at = 0; void setTimeoutMS(unsigned ms) { at = now + ms; } };
struct Backend {
	bool on = true; int result = 0, starts = 0;
	bool isPoweredOn() { return on; }
	int powerOn() { starts++; on = !result; return result; }
};
struct Interface { void post(int, void *, int) {} };
struct AnxWiFiController {
	Backend card, *be = &card; Interface i, *iface = &i; IOTimerEventSource timer, *restartTimer = &timer;
	bool radioOn = true; int restartFails = 0; AnxShortRuns shortRuns;
	void stopScan() {} void postDriverAvailable(bool) {} void radioIsUp() {}
	void restartLater(bool failed); void startFailed(); void restartTick(IOTimerEventSource *t);
	void fail() { card.on = false; restartLater(true); }
	/* on to the next try, if there is one */
	bool next() { if (!timer.at) return false; now = timer.at; timer.at = 0; restartTick(&timer); return true; }
};
#include "restart.inc"

int main()
{
	const uint64_t day = 24 * 3600 * 1000;
	{       /* starts well and fails a second later, all day long: never given up, but seldom, one line a time */
		AnxWiFiController c; now = 1000; uint64_t from = now;
		c.fail(); CHECK(c.timer.at - now == 500);
		while (now < from + day && c.next()) { now += 1000; c.fail(); if (c.card.starts > 5000) break; }
		CHECK(now >= from + day); CHECK(c.card.starts < 320); CHECK(c.timer.at - now == 300000);
		CHECK(lines <= 2 * c.card.starts + 1);
		/* it runs for good at last: the next failure is a first one again */
		c.next(); now += 120000; c.fail(); CHECK(c.timer.at - now == 500);
		/* reported twice: counted once */
		c.next(); now += 1000; c.fail(); c.restartLater(true); CHECK(c.shortRuns.count == 1); CHECK(c.timer.at - now == 2000);
	}
	{       /* does not start any more: eleven tries, then no more, also when each says so by a failure report */
		for (int says = 0; says < 2; says++) {
			AnxWiFiController c; now = 1000; c.card.result = -5; c.fail();
			while (c.next()) { if (says) c.restartLater(true); if (c.card.starts > 100) break; }
			CHECK(c.card.starts == 11);
		}
	}
	{       /* the radio switch, on and off all the time: no failure */
		AnxWiFiController c; now = 1000;
		for (int i = 0; i < 20; i++) { c.card.on = false; c.restartLater(false); CHECK(c.timer.at - now == 500); c.next(); now += 1000; }
		CHECK(c.shortRuns.count == 0);
	}
	printf("restart: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
