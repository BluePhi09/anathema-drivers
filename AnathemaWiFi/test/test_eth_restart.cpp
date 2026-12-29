/* host test, built by test_eth_restart.sh. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdint.h>
#include "../include/anx_restart.h"
#include "../include/wifi_backend.h"
using namespace anxwifi;

static int bad, lines;
#define CHECK(c) do { if (!(c)) { printf("FAIL eth restart: line %d: %s\n", __LINE__, #c); bad++; } } while (0)
#define LOG(...) (lines++)
typedef int IOReturn;
enum { kIOReturnSuccess = 0, kIOReturnIOError = -1, kIONetworkLinkValid = 1 };

static uint64_t now;
static uint64_t uptimeMs() { return now; }
static void clock_get_uptime(uint64_t *t) { *t = now * 1000000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
struct IOTimerEventSource {
	uint64_t at = 0; bool onLoop = true, released = false;
	void setTimeoutMS(unsigned ms) { if (released) after++; if (onLoop) at = now + ms; }
	void cancelTimeout() { at = 0; }
	void release() { if (onLoop) after++; released = true; }
	static int after;                       /* used after its release, or released while on the work loop */
};
int IOTimerEventSource::after;
class IOService { public: void stop(IOService *) {} };
struct WorkLoop { void removeEventSource(IOTimerEventSource *t) { t->onLoop = false; } };
struct Interface { bool gone = false; void release() { gone = true; } };
struct Pci { void close(void *) {} };
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
static void anx_sysctl_unregister() {}
struct AnathemaWiFi;
[[maybe_unused]] static AnathemaWiFi *gAnxCtl;
struct Backend {
	AnathemaWiFi *ctl = nullptr;
	bool on = true, says = false; int result = 0, starts = 0, joins = 0;
	bool isPoweredOn() { return on; }
	int powerOn();
	void powerOff();
	~Backend();
	int join(const WiFiJoinParams &) { joins++; return 0; }
};
struct AnathemaWiFi : IOService {
	typedef IOService super;
	Backend &card = *new Backend, *be = &card; WorkLoop loop, *workLoop = &loop; Interface itf, *netif = &itf; Pci *pci = nullptr;
	IOTimerEventSource etimer, *eapolTimer = &etimer; bool sysctlUp = false; int packets = 0;
	void detachInterface(Interface *, bool) { if (card.on) packets++; }      /* a packet comes in just now */
	void stop(IOService *provider);
	~AnathemaWiFi() { delete be; }
	 IOTimerEventSource timer, *joinTimer = &timer;
	bool haveJoin = true, linkUp = false, joining = false; uint64_t joinStarted = 0; uint32_t joinAttempts = 0;
	WiFiJoinParams joinParams = {};
	volatile bool cardFailed = false, cardMayRun = false;
	bool powerWanted = true; uint64_t restartAt = 0; AnxShortRuns shortRuns; int restartFails = 0; uint32_t recoveries = 0;
	AnathemaWiFi() { card.ctl = this; }
	void setLinkStatus(int) {}
	void linkChanged(int, int) { linkUp = joining = false; }
	void startFailed(); void joinTick(IOTimerEventSource *t); IOReturn applyPower(void *on); void radioBlocked(int why); void fatalError(int code);
	void fail() { card.on = false; fatalError(-5); }
	void power(bool on) { applyPower(on ? this : nullptr); }
	bool next() { if (!timer.at) return false; now = timer.at; timer.at = 0; joinTick(&timer); return true; }
	/* on to the next start of the card, at most until END */
	bool nextStart(uint64_t end) {
		int n = card.starts, looks = 0;
		while (card.starts == n) {
			if (!timer.at || timer.at > end || !next()) return false;
			if (++looks > 100000) { CHECK(!"the timer goes on for ever, and no start comes of it"); return false; }
		}
		return true;
	}
};
int Backend::powerOn() { starts++; on = !result; if (result && says) ctl->fatalError(result); return result; }
static bool failsWhileStopped;
void Backend::powerOff() { on = false; if (failsWhileStopped) ctl->fatalError(-5); }
Backend::~Backend()       /* its control thread, on its last way; it may be between its look at the timer and its use */
{
	if (failsWhileStopped) { ctl->fatalError(-5); if (ctl->timer.released || ctl->etimer.released) IOTimerEventSource::after++; }
}
#include "eth_restart.inc"

int main()
{
	const uint64_t day = 24 * 3600 * 1000;
	{       /* starts well and fails a second later, all day long: never given up, but seldom */
		AnathemaWiFi c; now = 1000; uint64_t from = now;
		c.fail();
		while (c.nextStart(from + day)) { now += 1000; c.fail(); if (c.card.starts > 5000) break; }
		CHECK(c.card.starts > 250); CHECK(c.card.starts < 320); CHECK(lines <= 4 * c.card.starts + 4);
		/* it runs for good at last: the next failure is a first one again */
		CHECK(c.nextStart(~0ull)); now += 120000; c.fail(); uint64_t t = now; CHECK(c.nextStart(~0ull)); CHECK(now - t <= 501);
	}
	{       /* does not start any more: eleven tries, then no more, also when each says so by a failure report */
		for (int says = 0; says < 2; says++) {
			AnathemaWiFi c; now = 1000; c.card.result = -5; c.card.says = says; c.fail();
			while (c.nextStart(~0ull)) if (c.card.starts > 100) break;
			CHECK(c.card.starts == 11);
			/* the user switches it on, and it works again */
			c.card.result = 0; c.power(true); CHECK(c.card.on); CHECK(c.restartFails == 0); CHECK(c.restartAt == 0);
		}
	}
	{       /* a new network is asked for during a long pause: the pause stays as long as it was */
		AnathemaWiFi c; now = 1000; c.card.result = -5; c.fail();
		for (int i = 0; i < 7; i++) c.nextStart(~0ull);
		uint64_t due = c.restartAt; int n = c.card.starts; CHECK(due - now >= 20000);
		c.timer.setTimeoutMS(500); c.next(); CHECK(c.card.starts == n);
		CHECK(c.nextStart(~0ull)); CHECK(now == due);
	}
	{       /* switched off by the user while a restart is due: it stays off, whatever the card still says */
		AnathemaWiFi c; now = 1000; c.fail(); c.next(); c.power(false);
		CHECK(!c.nextStart(~0ull)); CHECK(!c.card.on);
		c.fatalError(-5); CHECK(!c.nextStart(~0ull)); c.radioBlocked(kRadioFree); CHECK(!c.nextStart(~0ull));
		c.power(true); CHECK(c.card.on); CHECK(c.card.starts == 1); while (now < 100000 && c.next()) {} CHECK(c.card.starts == 1);
	}
	{       /* it failed, and the user switches it on before we looked: one start, not two */
		AnathemaWiFi c; now = 1000; c.fail(); c.power(true); c.joining = c.linkUp = true;
		c.joinTick(&c.timer); CHECK(!c.nextStart(now + 60000)); CHECK(c.card.starts == 1);
	}
	{       /* the radio switch, on and off all the time: no failure */
		AnathemaWiFi c; now = 1000;
		for (int i = 0; i < 20; i++) {
			c.card.on = false; c.radioBlocked(kRadioSwitchedOff); c.radioBlocked(kRadioFree);
			uint64_t t = now; CHECK(c.nextStart(~0ull)); CHECK(now - t <= 501); now += 1000;
		}
		CHECK(c.shortRuns.count == 0);
	}
	{       /* switched on, and the card starts at a later try only: nobody has to switch again */
		for (int says = 0; says < 2; says++) {
			AnathemaWiFi c; now = 1000; c.card.on = false; c.card.result = -5; c.card.says = says; c.power(true);
			CHECK(c.nextStart(now + 3000)); CHECK(c.nextStart(now + 3000)); c.card.result = 0; CHECK(c.nextStart(now + 3000));
			CHECK(c.card.on); CHECK(c.card.starts == 4); CHECK(!c.restartFails);
		}
		AnathemaWiFi c; c.card.on = false; c.card.result = kWiFiErrRadioOff; c.power(true); CHECK(!c.nextStart(~0ull));
	}
	{       /* a machine that sleeps every few seconds: no failure of the card, also after one it had given up on */
		AnathemaWiFi c; now = 1000;
		for (int i = 0; i < 20; i++) {
			c.card.on = false; c.fatalError(kWiFiErrSlept);
			uint64_t t = now; CHECK(c.nextStart(~0ull)); CHECK(now - t <= 501); now += 1000;
		}
		CHECK(c.shortRuns.count == 0);
		c.card.result = -5; c.fail(); while (c.nextStart(~0ull)) if (c.card.starts > 100) break;
		c.fatalError(kWiFiErrSlept); CHECK(c.nextStart(now + 1000)); CHECK(c.nextStart(now + 3000));
	}
	{       /* the driver goes away while the card fails: nobody uses what is gone, and no try is left behind */
		AnathemaWiFi c; now = 1000; c.timer.setTimeoutMS(500); failsWhileStopped = true;
		c.stop(nullptr); failsWhileStopped = false;
		CHECK(!c.be); CHECK(!c.joinTimer); CHECK(c.itf.gone); CHECK(c.packets == 0);
		CHECK(c.timer.released); CHECK(c.etimer.released); CHECK(IOTimerEventSource::after == 0); CHECK(!c.timer.at);
	}
	{       /* it fails before start() has made the timer: start() sets the timer at its end, and the tick sees it */
		AnathemaWiFi c; now = 1000; c.joinTimer = nullptr; c.haveJoin = false; c.fail();
		c.joinTimer = &c.timer; c.timer.setTimeoutMS(100); CHECK(c.nextStart(now + 1000)); CHECK(c.card.on);
	}
	printf("eth restart: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
