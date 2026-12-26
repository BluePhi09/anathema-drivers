/*
 * The machine goes to sleep, is switched off or restarts, or the driver is unloaded, while the card starts or stops (host test): Rtw89Backend.cpp
 * on kit.h, rtw89_sta.c and Realtek's code below it, and the made-up card of test_pci.c. At any wait of the start: nobody frees the
 * driver under it, the card is off when macOS goes on, and after waking it starts again.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <type_traits>
#include "../host/kit.h"
#include "../host/two.h"
#include "../host/power_gone.h"
#include "../../src/rtw89/Rtw89Backend.cpp"

extern "C" {
int card_begin(void); void card_cold(void); void card_deaf(int); int card_driver(void); int card_running(void); int card_given_back(void);
unsigned card_complaints(void); void card_on_sleep(void (*)(void)); extern int host_master; uint64_t rtw_os_now_ns(void);
void rtw_os_bus_master(void *, bool);
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
}
void rtw_xnu_reserve() {} void rtw_xnu_detach() {} void rtw_xnu_kick() {}
void rtw_xnu_run(bool on) { if (!on) rtw_os_bus_master(nullptr, false); }
bool rtw_xnu_attach(IOPCIDevice *, void (*)(void *), void *) { return true; }
void rtw_xnu_counts(struct rtw_xnu_counts *c) { memset(c, 0, sizeof *c); }

struct Client : WiFiBackendClient {
	unsigned fatal = 0;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiTxSpace() override {}
	void wifiFatalError(int) override { fatal++; }
} cl;
static IOPCIDevice pci;
static Rtw89Backend *b;
static int bad, runs; static unsigned expected;
static const char *what; static int at;
#define T(c, ...) do { if (!(c)) { ::bad++; printf("FAIL, %s, wait %d: ", what, at); printf(__VA_ARGS__); putchar('\n'); } } while (0)

static uint64_t slept0; static uint64_t took;
static void cardSlept()                                 /* the driver's own waits move the same clock */
{
	static uint64_t last;
	uint64_t now = rtw_os_now_ns();
	kitNs += last ? now - last : 0; last = now;
	twoSlept();
}
static UInt32 message; static bool leftDriver;
static void goesDown()
{
	sleepWakeNote n = { 30000000 };
	slept0 = kitNs;
	kitSleepWake(kitSleepWakeOf, nullptr, message, nullptr, &n, sizeof n);
	took = kitNs - slept0;
	T(n.returnValue == 0, "macOS is made to wait");
	T(!host_master, "the card may still use the bus when macOS goes on");
	leftDriver = card_driver();
}
static void fresh()
{
	b = new Rtw89Backend(&pci, &cl);
	KIT_CHECK(b->attach(), "attach");
}
static void off() { b->powerOff(); b->unprobe(); T(card_given_back(), "not everything was given back"); }

enum Kind { kFirst, kAgain, kDies, kStops, kDeaf, kKinds };
static const char *const names[] = { "first start", "start of a card known before", "the firmware died", "switched off", "a card that takes no firmware" };

/* one start with the sleep at wait N; false: it has fewer waits */
static bool one(Kind k, int n, UInt32 msg, bool hangs)
{
	what = names[k]; at = n; message = msg; took = 0;
	card_cold();
	if (k != kFirst) {
		T(b->powerOn() == kWiFiOK, "no start before the test");
		if (k != kDies && k != kStops) b->powerOff();
	}
	card_deaf(k == kDeaf);
	twoBegin(n, goesDown, hangs);
	unsigned was = card_complaints();
	int r = 0;
	if (k == kDies) {
		b->ctlBusy = true; __sync_synchronize();        /* as ctlLoop() */
		if (b->up) b->fatal();
		b->ctlBusy = false;
	} else if (k == kStops) {
		b->powerOff();
	} else {
		r = b->powerOn();
	}
	if (hangs) expected += card_complaints() - was; /* commands to a card that is off the bus by then */
	bool came = twoEnd();
	card_deaf(0);
	if (came) {
		runs++;
		T(!b->up && !card_running() && !host_master, "the card runs on (up %d, driver %d, bus %d)", b->up, card_running(), host_master);
		T(!card_driver() && !b->probed, "the driver keeps the state of a card without power");
		T(took <= (hangs ? 6000000000ull : 3000000000ull), "macOS waited %llu ms", took / 1000000ull);
		if (hangs && k != kDies) T(leftDriver && (k == kStops || r != kWiFiOK), "freed under a start that hangs, or it says %d", r);
		T(b->powerOn() != kWiFiOK, "a start while the machine sleeps");
		card_cold();
		b->events = 0;
		kitSleepWake(kitSleepWakeOf, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
		T(b->events & EV_WOKE, "nobody starts the card after waking");
		T(b->powerOn() == kWiFiOK && b->up, "no start after waking");
	}
	off();
	return came;
}

/* the driver is unloaded at wait N of a start on another thread */
static bool unload(int n)
{
	what = "unloading during a start"; at = n;
	card_cold();
	twoBegin(n, [] { b->ctlRunning = false; delete b; });
	b->powerOn();
	bool came = twoEnd();
	if (came) {
		runs++;
		T(!card_driver() && !host_master && card_given_back(), "something is left");
		fresh();
	} else {
		off();
	}
	return came;
}

/* the front end's own stop code over this backend: the card is removed, or the driver unloaded, at wait N of a start on another
 * thread. IOKit stops the interface first, then the controller, which stops it again */
namespace front {
struct Backend {
	::Rtw89Backend *b;
	void disconnect(int r) { b->disconnect(r); }
	void powerOff() { b->powerOff(); }
	~Backend() { b->ctlRunning = false; delete b; }
};
#define FRONT_BACKEND
#define BASE_STARTED true
#undef ALOG
#include "../../../AnxWiFi80211/test/test_iface_stop.cpp"
}
static bool removed(int n)
{
	using namespace front;
	static AnxWiFiController *c; static AnxStaInterface *i;
	what = "removal during a start"; at = n;
	card_cold();
	c = new AnxWiFiController; i = new AnxStaInterface;
	c->iface = i; i->ctl = c; c->loop.queues = AnxStaInterface::kNumTx + 2; c->be = new front::Backend{b};
	baseStops = letGo = 0;
	auto go = [] { front::IOService p; i->stop(c); c->teardown(&p); };
	twoBegin(n, go);
	b->powerOn();
	bool came = twoEnd();
	if (!came) go();                                /* after the start */
	runs++;
	T(!card_driver() && !host_master && card_given_back(), "something is left");
	T(baseStops == 1 && letGo == 1 && !front::bad && !c->be && !c->loop.queues, "the interface was stopped %d times", baseStops);
	front::bad = 0;
	delete c; delete i; fresh();
	return came;
}

int main()
{
	static const UInt32 msgs[] = { kIOMessageSystemWillSleep, kIOMessageSystemWillPowerOff, kIOMessageSystemWillRestart };
	if (!card_begin()) return 0;
	kitQuiet = !getenv("LOUD");
	pci.cfg[0] = 0xec; pci.cfg[1] = 0x10; pci.cfg[2] = 0x52; pci.cfg[3] = 0xc8;
#ifdef CARD_8852A
	pci.cfg[3] = 0x88;
#endif
	kitOnSleep = twoSlept; card_on_sleep(cardSlept);
	fresh();
	for (int k = 0; k < kKinds; k++) {
		twoBegin(0, goesDown); what = names[k]; at = 0;
		card_cold();
		if (k != kFirst) { T(b->powerOn() == kWiFiOK, "no start"); if (k != kDies && k != kStops) b->powerOff(); }
		card_deaf(k == kDeaf); twoWaits = 0;
		uint64_t t0 = kitNs;
		if (k == kDies) b->fatal(); else if (k == kStops) b->powerOff(); else T((b->powerOn() == kWiFiOK) == (k != kDeaf), "the start ends otherwise than it should");
		int all = twoWaits; unsigned long long ms = (kitNs - t0) / 1000000; card_deaf(0); off();
		int step = all / 60 + 1, was = runs;
		for (int n = 1; n <= all; n += step) one((Kind)k, n, msgs[n / step % 3], false);
		for (int n = 1 + step / 2; n <= all; n += 6 * step) one((Kind)k, n, msgs[n / step % 3], true);
		printf("  %s: %d waits in %llu ms, sleep at %d of them\n", names[k], all, ms, runs - was);
	}
	fresh(); at = 0; what = "a slot without power for a moment"; twoBegin(0, goesDown);
	T(powerGone(b, &pci), "the configuration does not come back");
	b->powerOff();
	int n = 0;
	while (unload(++n)) {}
	T(n > 5, "no waits in the start");
	printf("  unloaded at each of %d waits\n", n - 1);
	int m = 0;
	while (removed(++m)) {}
	T(m > 5, "no waits in the start");
	printf("  removed at each of %d waits\n", m - 1);
	printf("rtw89 sleep during a start: %d runs, %d failed, %u complaints of the card\n", runs, bad, card_complaints() - expected);
	fflush(stdout);
	_Exit(bad || card_complaints() != expected);
}
