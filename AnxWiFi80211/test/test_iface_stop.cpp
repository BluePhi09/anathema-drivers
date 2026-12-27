/* host test, built by test_iface_stop.sh, which takes the two functions under test out of the driver's sources. AnathemaWiFi's
 * test_sleep_start.cpp takes this file in with FRONT_BACKEND set, to have the same front end over the real Realtek backend.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdint.h>
#include <stdio.h>
#include <type_traits>
#include "../../AnathemaWiFi/include/anx_restart.h"

static int bad, baseStops, detached, letGo, posted;
#define CHECK(c) do { if (!(c)) { printf("interface stop: line %d: %s\n", __LINE__, #c); bad++; } } while (0)
#define ALOG(...) ((void)0)
#undef OSSafeReleaseNULL
#define OSSafeReleaseNULL(p) ((p) = nullptr)

typedef void *thread_call_t;
static void thread_call_cancel_wait(thread_call_t) {}
static void thread_call_free(thread_call_t) {}
struct IOService {};
static bool gateShut;
struct IOTimerEventSource { bool on = true; void cancelTimeout() {} void disable() { CHECK(gateShut); on = false; } };
typedef IOTimerEventSource Timer;
struct IOWorkLoop { int queues = 0; void removeEventSource(void *) { queues--; }
	template <class A, class T> int runAction(A a, T *me) { gateShut = true; int r = (me->*a)(); gateShut = false; return r; } };
#define OSMemberFunctionCast(type, me, f) f
#define kIOReturnSuccess 0
typedef int IOReturn;
typedef __SIZE_TYPE__ size_t;

/* the glue, the pipes and the agent have a test of their own: test_unload.cpp */
struct AnxWiFiController; struct AnxStaInterface;
typedef struct Kept OSObject;
struct Kept { void retain() {} void release() {} };
enum { kPipeNotifyMs = 1000 };
static Kept *takeGlue(AnxStaInterface *) { return nullptr; }
static void endGlue(Kept *, IOWorkLoop *) {}
static Kept *anx_IO80211Controller_getRNGAgent(void *) { return nullptr; }
static void anx_IO80211RNGAgent_stop(Kept *) {}
static void anx_IO80211RNGAgent_freeResources(Kept *) {}
static void anxSleepOpen(IOWorkLoop *, unsigned) {}
static void terminatePipes(void *) {}
struct Family : IOService {
	bool on = true;
	void stop(IOService *) { CHECK(on); on = false; baseStops++; }   /* macOS: a page fault the second time */
	void postMessage(uint32_t, void *, size_t, bool) { CHECK(on); posted++; }
};
struct AnxStaInterface : Family {
	typedef Family super;
	enum { kNumTx = 4 };
	AnxWiFiController *ctl = nullptr;
	void *txSub[kNumTx] = {this, this, this, this}, *txComp = this, *rxComp = this;
	bool queuesOnLoop = true, baseStarted = BASE_STARTED;            /* as start() leaves it */
	void stop(IOService *provider);
	void detach(IOService *) { detached++; }
	unsigned char seenEv[64] = {};
	void postNow(uint32_t code, void *data, size_t len);
};
#ifndef FRONT_BACKEND
struct Backend { bool *quiet; Timer *t; void disconnect(int) { CHECK(*quiet && !t->on && !gateShut); } void powerOff() {} };
#endif
struct Controller : IOService { void stop(IOService *) {} };
struct AnxWiFiController : Controller {
	typedef Controller super;
	IOWorkLoop loop, *wq = &loop;
	IOWorkLoop *getWorkQueue() { return wq; }
	IOReturn quietGated();
	bool going = false;
	Backend *be = nullptr;
	AnxStaInterface *iface = nullptr;
	bool ifaceStarted = true, ifaceInFamily = true, ifaceAttached = true, baseStarted = true;
	Timer *nameTimer = nullptr, *repostTimer = nullptr, *joinTimer = nullptr, *testTimer = nullptr, *restartTimer = nullptr, *lqmTimer = nullptr;
	void *testCall = nullptr, *evSource = nullptr;
	void detachInterface(AnxStaInterface *, bool) { letGo++; }
	void stopCoreCapture() {}
	void teardown(IOService *provider);
};
#define super std::remove_reference_t<decltype(*this)>::super
#include "iface_stop.inc"
#undef super

static void run(bool iokitFirst, bool iokitAfter)
{
	AnxWiFiController c; AnxStaInterface i; IOService pci;
	c.iface = &i; i.ctl = &c; c.loop.queues = AnxStaInterface::kNumTx + 2;
	baseStops = letGo = detached = 0;
	if (iokitFirst) i.stop(&c);      /* the card is gone or the driver is unloaded: IOKit stops the clients first */
	c.teardown(&pci);
	if (iokitAfter) i.stop(&c);
	CHECK(baseStops == 1); CHECK(letGo == 1); CHECK(detached == 0); CHECK(c.loop.queues == 0); CHECK(!c.iface);
}

#ifndef FRONT_BACKEND
int main()
{
	unsigned total = 0; int tries = 0;
	while (unsigned w = anxRestartWait(tries)) { total += w; tries++; CHECK(w <= 300000); if (tries > 100) break; }
	CHECK(tries == 11); CHECK(total > 5 * 60000 && total < 15 * 60000); CHECK(anxRestartWait(1 << 30) == 0);
	run(false, false); run(true, false); run(false, true);
	{	/* the interface never started: attached only */
		AnxWiFiController c; AnxStaInterface i; IOService pci;
		c.iface = &i; i.ctl = &c; c.ifaceStarted = c.ifaceInFamily = false; baseStops = letGo = detached = 0;
		c.teardown(&pci); CHECK(baseStops == 0); CHECK(detached == 1); CHECK(letGo == 0);
	}
	{	/* the card reports the lost link before, between and after the two stops */
		AnxWiFiController c; AnxStaInterface i; char ev[16] = {};
		c.iface = &i; i.ctl = &c; posted = 0;
		i.postNow(4, ev, sizeof ev); CHECK(posted == 1);
		i.stop(&c); i.postNow(4, ev, sizeof ev); CHECK(posted == 1);
	}
	{	/* a restart of the card may be waiting: it must not run while the interface and the backend go */
		AnxWiFiController c; AnxStaInterface i; IOService pci; Timer t;
		c.iface = &i; i.ctl = &c; c.restartTimer = &t; c.be = new Backend{&c.going, &t};
		c.teardown(&pci); CHECK(c.going); CHECK(!t.on); CHECK(!c.restartTimer);
	}
	printf("interface stop: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
#endif
