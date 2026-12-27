/* host test, built by test_unload.sh, which takes the functions under test out of the driver's source.
 * The classes below keep references the way macOS 27.3 was seen to (counted per caller in a running system) and the way the public
 * kernel source says: a registered service leaves its class's list only when it is detached after its termination.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <strings.h>
#include <type_traits>
#include <vector>

static int bad;
static std::map<std::string, int> live;
static const char *now = "";
#define CHECK(c) do { if (!(c)) { printf("unload: line %d (%s): %s\n", __LINE__, now, #c); bad++; } } while (0)
static void ALOG(const char *, ...) {}
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
#define OSDynamicCast(T, p) dynamic_cast<T *>(p)
#define PE_parse_boot_argn(...) false
#define IOFree(p, n) ((void)0)
#define IOLockFree(l) ((void)0)
typedef void *thread_call_t;
static void thread_call_cancel_wait(thread_call_t) {}
static void thread_call_free(thread_call_t) {}
static size_t copyName(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
#define strlcpy copyName


/* time and the work loop: a sleep lets the loop run only with the gate open, and timers whose pipe lives on that loop with it */
typedef uint64_t AbsoluteTime;
enum { kMillisecondScale, THREAD_UNINT = 0, THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, kIOReturnSuccess = 0, kIOReturnTimeout = 1 };
typedef int IOReturn;
static uint64_t clockMs; static bool loopStuck;
static void clock_interval_to_deadline(uint32_t ms, int, AbsoluteTime *t) { *t = clockMs + ms; }
struct IOWorkLoop;
static void sleepOn(IOWorkLoop *, uint32_t ms);
static IOWorkLoop *theLoop;
static void IOSleep(uint32_t ms);
struct Obj {
	const char *cls; int refs = 1;
	explicit Obj(const char *c) : cls(c) { live[cls]++; }
	virtual ~Obj() { live[cls]--; }
	void retain() { refs++; }
	void release() { if (!--refs) free(); }
	virtual void free() { delete this; }
};
typedef Obj OSObject;
struct Source : Obj { using Obj::Obj; bool posted = false; virtual void fire() {} };
struct IOWorkLoop : Obj {
	using Obj::Obj;
	typedef std::function<IOReturn()> Action;
	IOReturn runAction(Action f, OSObject *) { gate++; IOReturn r = f(); gate--; return r; }
	int gate = 0; std::vector<std::function<void()>> queued; std::vector<Source *> chain;
	IOReturn runAction(IOReturn (*f)(OSObject *, void *, void *, void *, void *), OSObject *o) { gate++; IOReturn r = f(o, 0, 0, 0, 0); gate--; return r; }
	bool inGate() { return gate > 0; }
	void removeEventSource(void *) {}
	int addEventSource(Source *s) { s->retain(); chain.push_back(s); return 0; }
	void removeEventSource(Source *s) { auto i = std::find(chain.begin(), chain.end(), s); CHECK(i != chain.end()); chain.erase(i); s->release(); }
	void turn()
	{
		if (gate || loopStuck) return;
		auto q = queued; queued.clear();
		for (auto &f : q) f();
		for (auto *s : std::vector<Source *>(chain)) if (s->posted) { s->posted = false; s->fire(); }
	}
};
struct IOCommandGate : Source {
	IOWorkLoop *wl; bool woken = false;
	explicit IOCommandGate(IOWorkLoop *w) : Source("gate"), wl(w) {}
	static IOCommandGate *commandGate(IOWorkLoop *w) { return new IOCommandGate(w); }
	template <class F> int runAction(F f, void *a, void *b) { wl->gate++; int r = f(this, a, b, nullptr, nullptr); wl->gate--; return r; }
	void commandWakeup(void *) { woken = true; }
	int commandSleep(void *, AbsoluteTime until, int)
	{
		CHECK(wl->inGate()); int held = wl->gate; wl->gate = 0; woken = false;
		wl->turn();
		if (!woken) sleepOn(wl, uint32_t(until - clockMs));
		wl->gate = held; return woken ? THREAD_AWAKENED : THREAD_TIMED_OUT;
	}
};
struct IOInterruptEventSource : Source {
	typedef void (*Action)(OSObject *, IOInterruptEventSource *, int);
	OSObject *owner; Action act;
	IOInterruptEventSource(OSObject *o, Action a) : Source("marker"), owner(o), act(a) {}
	static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a) { return new IOInterruptEventSource(o, a); }
	void enable() {} void interruptOccurred(void *, void *, int) { posted = true; }
	void fire() override { act(owner, this, 1); }
};
#include "sleep_open.inc"
struct IO80211WorkQueue : IOWorkLoop { IO80211WorkQueue() : IOWorkLoop("queue") {} };
struct IOService : Obj {
	IOService *provider = nullptr; std::vector<IOService *> clients; bool inactive = false, listed = false;
	using Obj::Obj;
	virtual IOWorkLoop *getWorkLoop() { return nullptr; }
	virtual const void *metaCast(const char *) { return nullptr; }
	struct OSIterator *getClientIterator();
	virtual bool start(IOService *) { return true; }
	virtual void stop(IOService *) {}
	void attach(IOService *p) { provider = p; p->clients.push_back(this); p->retain(); retain(); }
	void registerService() { listed = true; retain(); }              /* the class's list of instances holds it */
	void detach(IOService *p)
	{
		if (!p || provider != p) return;
		retain(); provider = nullptr;
		p->clients.erase(std::find(p->clients.begin(), p->clients.end(), this));
		if (inactive && listed) { listed = false; release(); }
		p->release(); release(); release();
	}
	void mark() { inactive = true; for (auto *c : clients) c->mark(); }
	virtual void canTerminate() {}
	/* a client that has its provider open is not stopped until it closes it (xnu, IOService::didTerminate and close) */
	virtual bool handleOpen(IOService *, unsigned, void *) { return false; }
	virtual void handleClose(IOService *, unsigned) {}
	virtual bool handleIsOpen(const IOService *) const { return false; }
	bool open(IOService *c) { return !inactive && handleOpen(c, 0, nullptr); }
	void close(IOService *c)
	{
		if (!handleIsOpen(c)) return;
		handleClose(c, 0);
		if (inactive) { c->retain(); stops.push_back(c); }
	}
	int depth() { int d = 0; for (auto *c : clients) d = std::max(d, 1 + c->depth()); return d; }
	static std::vector<IOService *> stops;                           /* the terminating thread does them once it is back */
	void finish()
	{
		retain();
		auto l = clients;                                        /* leaves first: a pipe is stopped long before the controller */
		std::stable_sort(l.begin(), l.end(), [](IOService *a, IOService *b) { return a->depth() < b->depth(); });
		for (auto *c : l) c->finish();
		while (!stops.empty()) { auto *c = stops.back(); stops.pop_back(); if (c->provider) c->finish(); c->release(); }
		CHECK(clients.empty());                                  /* or it is never stopped: the card stays "going" for ever */
		if (provider && provider->handleIsOpen(this)) { release(); return; }
		if (provider) {                                          /* IOKit holds the gate of the provider's loop */
			IOService *p = provider; IOWorkLoop *wl = p->getWorkLoop(); p->retain();
			if (wl) { wl->retain(); wl->gate++; }
			stop(p);
			if (wl) { wl->gate--; wl->turn(); wl->release(); }
			detach(p); p->release();
		}
		release();
	}
	static void (*announced)();                                      /* what still happens between the end's announcement and the first stop */
	void terminate() { if (inactive) return; canTerminate(); mark(); if (announced) { auto f = announced; announced = nullptr; f(); } finish(); }
};
struct OSIterator : Obj {
	std::vector<IOService *> all; size_t at = 0;
	explicit OSIterator(std::vector<IOService *> v) : Obj("iterator"), all(v) { for (auto *s : all) s->retain(); }
	OSObject *getNextObject() { return at < all.size() ? all[at++] : nullptr; }
	void free() override { for (auto *s : all) s->release(); Obj::free(); }
};
std::vector<IOService *> IOService::stops; void (*IOService::announced)();
OSIterator *IOService::getClientIterator() { return new OSIterator(clients); }
struct IOPCIDevice : IOService { IOPCIDevice() : IOService("pci") {} };

struct CCPipeOptions { uint8_t b[0x350]; };
struct CCStreamOptions { uint8_t b[0x358]; };
struct CCPipe : IOService {
	IOService *owner; bool started = false, timer = false, torn = false;
	uint64_t notifyAt = 0; static std::vector<CCPipe *> all;
	void stop(IOService *) override { torn = true; }
	void written() { if (started && !torn) notifyAt = clockMs + 1000; }
	const void *metaCast(const char *n) override { return strcmp(n, "CCPipe") ? nullptr : this; }
	CCPipe(IOService *o, const char *n) : IOService(n), owner(o) { attach(o); o->retain(); registerService(); all.push_back(this); }
	void canTerminate() override { CHECK(started); }                 /* page fault in macOS */
	void free() override
	{
		CHECK(!timer); CHECK(!notifyAt);                         /* fires on a freed pipe */
		all.erase(std::find(all.begin(), all.end(), this)); owner->release(); IOService::free();
	}
};
std::vector<CCPipe *> CCPipe::all;
enum { kReportMs = 100 };
static void reportsDue(IOWorkLoop *wl);
static void sleepOn(IOWorkLoop *wl, uint32_t ms)
{
	if (wl) wl->turn();
	for (; ms > 100; ms -= 100) { clockMs += 100; reportsDue(theLoop); }
	clockMs += ms; reportsDue(theLoop);
	for (auto *p : CCPipe::all)
		if (p->notifyAt && p->notifyAt <= clockMs && !(p->owner->getWorkLoop() && p->owner->getWorkLoop()->inGate())) {
			p->notifyAt = 0; CHECK(!p->torn);                /* CCLogPipe::notifyTimeout: page fault */
		}
}
static void IOSleep(uint32_t ms) { sleepOn(theLoop, ms); }
struct CCStream : IOService {
	CCPipe *pipe;
	CCStream(CCPipe *p, const char *n) : IOService(n), pipe(p) { attach(p); p->retain(); registerService(); }
	void free() override { pipe->release(); IOService::free(); }
};
struct CCDataStream : CCStream { using CCStream::CCStream; };
/* a fault is written into the data pipe a moment later, from a timer on the work loop */
struct CCFaultReporter : Obj {
	CCStream *stream; uint64_t writeAt = 0; static std::vector<CCFaultReporter *> all;
	explicit CCFaultReporter(CCStream *s) : Obj("reporter"), stream(s) { s->retain(); all.push_back(this); }
	void raise() { if (stream) writeAt = clockMs + kReportMs; }
	void freeResources() { writeAt = 0; all.erase(std::remove(all.begin(), all.end(), this), all.end()); OSSafeReleaseNULL(stream); }
	void free() override { freeResources(); Obj::free(); }
};
std::vector<CCFaultReporter *> CCFaultReporter::all;
static void reportsDue(IOWorkLoop *wl)
{
	if (wl && wl->inGate()) return;
	for (auto *r : CCFaultReporter::all)
		if (r->writeAt && r->writeAt <= clockMs) {
			r->writeAt = 0; CHECK(r->stream->pipe->started && !r->stream->pipe->torn);  /* CCDataPipe::enqueueBlob: page fault */
			r->stream->pipe->written();
		}
}
struct IO80211FaultReporter : Obj {                                      /* never gives its reporter back: so seen in 27.3 */
	CCFaultReporter *rep;
	explicit IO80211FaultReporter(CCFaultReporter *r) : Obj("wrapper"), rep(r) { r->retain(); }
};
static int failMake, made;                                               /* the how manyeth object cannot be made */
static bool noMemory() { return ++made == failMake; }
static CCPipe *anx_CCPipe_withOwnerNameCapacity(IOService *o, const char *, const char *n, const CCPipeOptions *)
{ return noMemory() ? nullptr : new CCPipe(o, !strcmp(n, "DriverLogs") ? "log pipe" : "data pipe"); }
static CCStream *anx_CCStream_withPipeAndName(CCPipe *p, const char *n, const CCStreamOptions *)
{ return noMemory() ? nullptr : new CCDataStream(p, !strcmp(n, "loggerstream") ? "log stream" : "data stream"); }
static CCFaultReporter *anx_CCFaultReporter_withStreamWorkloop(CCDataStream *s, IOWorkLoop *) { return noMemory() ? nullptr : new CCFaultReporter(s); }
static IO80211FaultReporter *anx_IO80211FaultReporter_allocWithParams(CCFaultReporter *r) { return noMemory() ? nullptr : new IO80211FaultReporter(r); }
[[maybe_unused]] static void anx_CCFaultReporter_freeResources(CCFaultReporter *r) { r->freeResources(); }
static bool anx_CCPipe_startPipe(CCPipe *p) { CHECK(p->owner->getWorkLoop()); p->started = p->timer = true; return true; }
static void anx_CCPipe_stopPipe(CCPipe *p) { p->timer = false; p->detach(p->provider); }

typedef unsigned IOOptionBits;
struct AnxWiFiBus : IOService {
	IOPCIDevice *pci; IO80211WorkQueue *wq = new IO80211WorkQueue;
	explicit AnxWiFiBus(IOPCIDevice *p) : IOService("bus"), pci(p) { p->retain(); attach(p); registerService(); }
	IOWorkLoop *getWorkLoop() override { return wq; }
	void free() override
	{
		CHECK(!handleIsOpen(nullptr));                           /* a pipe that is gone but never closed: the next start finds no place */
		OSSafeReleaseNULL(wq); OSSafeReleaseNULL(pci); IOService::free();
	}
	IOService *user[2] = {};
	bool handleOpen(IOService *, IOOptionBits, void *) override;
	void handleClose(IOService *, IOOptionBits) override;
	bool handleIsOpen(const IOService *) const override;
};
struct Timer { void cancelTimeout() {} void disable() {} void release() {} };
typedef Timer IOTimerEventSource;
#define OSMemberFunctionCast(T, self, f) T([=] { return (self->*(f))(); })
struct Backend { void disconnect(int) {} void powerOff() {} };
/* the family's glue: its event sources and it hold each other; its stop() comes over the work loop */
struct Glue : Obj {
	CCStream *stream; bool stopped = false, freed = false;
	explicit Glue(CCStream *s) : Obj("glue"), stream(s) { s->retain(); retain(); }
	IOWorkLoop *loop = nullptr;
	void stop() { CHECK(!stopped); CHECK(!freed); stopped = true; }  /* page fault in WCLController::stop */
	void freeResources() { CHECK(stopped); CHECK(!freed); CHECK(loop && loop->inGate()); /* or its sources may be running */ freed = true; OSSafeReleaseNULL(stream); release(); }
};
static void anx_IO80211Glue_freeResources(OSObject *g) { static_cast<Glue *>(g)->freeResources(); }
struct AnxWiFiController;
struct Family : IOService {
	Glue *glue = nullptr; IOWorkLoop *loop = nullptr;
	Family() : IOService("interface") {}
	void stop(IOService *) override { CHECK(glue); if (Glue *g = glue) { g->loop = loop; g->retain(); loop->queued.push_back([g] { g->stop(); g->release(); }); } }
	void free() override { OSSafeReleaseNULL(glue); IOService::free(); }
};
struct AnxStaInterface : Family {
	typedef Family super;
	enum { kNumTx = 4 };
	AnxWiFiController *ctl = nullptr; void *txSub[kNumTx] = {}, *txComp = nullptr, *rxComp = nullptr;
	bool queuesOnLoop = false, baseStarted = true;
	void stop(IOService *provider) override;
};
typedef AnxStaInterface Iface;
static OSObject *takeGlue(AnxStaInterface *i) { if (i->glue) i->glue->retain(); return i->glue; }
/* the family's agent: never given back, and with it our log stream */
struct Agent : Obj { CCStream *s; explicit Agent(CCStream *l) : Obj("agent"), s(l) { l->retain(); } };
static void anx_IO80211RNGAgent_stop(OSObject *) {}
static void anx_IO80211RNGAgent_freeResources(OSObject *a) { OSSafeReleaseNULL(static_cast<Agent *>(a)->s); }
static bool failBase;
struct IO80211Controller : IOService {
	CCStream *logger = nullptr; IO80211FaultReporter *faults = nullptr; Agent *agent = nullptr; CCPipe *own[2] = {};
	IO80211Controller() : IOService("controller") {}
	virtual CCStream *getLogger() = 0;
	virtual IO80211FaultReporter *getFaultReporterFromDriver() = 0;
	bool start(IOService *) override
	{
		logger = getLogger(); faults = getFaultReporterFromDriver(); CHECK(logger && faults);
		if (logger) logger->retain();
		if (faults) faults->retain();
		if (logger) logger->pipe->written();
		if (failBase) return false;
		if (logger) agent = new Agent(logger);
		for (auto *&p : own) { p = new CCPipe(this, "family pipe"); p->started = true; p->written(); }
		return true;
	}
	void stop(IOService *) override                                  /* it only detaches its pipes */
	{
		for (auto *&p : own) { if (p->provider) p->detach(p->provider); OSSafeReleaseNULL(p); }
		if (logger) logger->pipe->written();
		agent = nullptr;
	}
	void free() override                                             /* the family lets go of both only here */
	{
		CHECK(!faults || faults->rep->stream);                   /* to be safe: it may still take its callbacks back */
		OSSafeReleaseNULL(logger); OSSafeReleaseNULL(faults); IOService::free();
	}
};
static OSObject *anx_IO80211Controller_getRNGAgent(IO80211Controller *c) { return c->agent; }
struct AnxWiFiController : IO80211Controller {
	typedef IO80211Controller super;
	struct EvSlot {}; struct Bss {}; enum { kEvSlots = 1, kMaxBss = 1 };
	void *ring = nullptr, *bss = nullptr, *evLock = nullptr, *testCall = nullptr;
	AnxWiFiBus *bus = nullptr; IOPCIDevice *pci = nullptr; IO80211WorkQueue *wq = nullptr;
	CCPipe *logPipe = nullptr, *dataPipe = nullptr; CCStream *logStream = nullptr, *dataStream = nullptr;
	CCFaultReporter *faultReporter = nullptr; IO80211FaultReporter *faultWrapper = nullptr;
	struct { bool off = false; } back;
	bool useMock = false, baseStarted = false, pipesStarted = false, logStarted = false, dataStarted = false;
	bool ifaceStarted = false, ifaceInFamily = false, ifaceAttached = false, going = false;
	Backend *be = nullptr; Iface *iface = nullptr;
	Timer *nameTimer = nullptr, *repostTimer = nullptr, *joinTimer = nullptr, *testTimer = nullptr, *restartTimer = nullptr, *lqmTimer = nullptr, *evSource = nullptr;
	void detachInterface(Iface *i, bool) { if (i->provider) i->terminate(); }
	CCStream *getLogger() override { return logStream; }
	IOWorkLoop *getWorkLoop() override { return wq; }
	IOWorkLoop *getWorkQueue() { return wq; }
	IO80211FaultReporter *getFaultReporterFromDriver() override;
	bool createWorkQueue(), createCoreCapture(), start(IOService *) override;
	IOReturn quietGated();
	void stopCoreCapture(), teardown(IOService *), free() override;
	void stop(IOService *p) override { teardown(p); }
};
#define super std::remove_reference_t<decltype(*this)>::super
#include "unload.inc"
#undef super

static int left() { int n = 0; for (auto &l : live) if (l.first != "pci" && l.first != "reporter" && l.first != "agent") n += l.second; return n; }
static void show() { for (auto &l : live) if (l.second) printf("   left: %d %s\n", l.second, l.first.c_str()); }

/* what IOKit does with a controller: start; if that fails, no stop, only detach and release */
static bool match(AnxWiFiBus *bus, bool lateFailure)
{
	auto *c = new AnxWiFiController; c->attach(bus);
	bool ok = c->start(bus);
	if (ok) {                                                        /* the interface, as start() goes on */
		auto *i = new AnxStaInterface; i->ctl = c; i->loop = c->wq; i->attach(c); c->iface = i;
		auto *p = new CCPipe(c, "interface pipe"); p->started = true; auto *s = new CCStream(p, "interface stream");
		i->glue = new Glue(s); s->release(); p->release(); i->registerService();
		c->ifaceAttached = c->ifaceInFamily = c->ifaceStarted = true;
	}
	if (ok && lateFailure) { c->teardown(bus); ok = false; }         /* start()'s own way out after the base start */
	if (ok) c->registerService(); else c->detach(bus);
	c->release();
	return ok;
}
static void round(const char *name, int failed, bool base, bool late, int make, bool thenGood)
{
	now = name; auto *pci = new IOPCIDevice; auto *bus = new AnxWiFiBus(pci); int before = left();
	for (int i = 0; i < failed; i++) {
		failBase = base; failMake = make; made = 0;
		CHECK(!match(bus, late)); failBase = false; failMake = 0;
		if (left() != before) { CHECK(!"a failed start leaves something behind"); show(); break; }
	}
	if (thenGood) CHECK(match(bus, false));
	theLoop = bus->wq; theLoop->retain();
	IOSleep(2000);                                                   /* quiet: the family's own pipes are stopped by IOKit, and a write to one just before is NOT covered */
	bus->terminate(); bus->release();                                /* unloaded, or the card pulled */
	IOSleep(2000); OSSafeReleaseNULL(theLoop);
	if (left()) { CHECK(!"the kext could not be unloaded"); show(); live.clear(); }
	pci->release();
}

/* the card is pulled while in use: the family logs, and reports the lost network, when IOKit has already announced the end */
static void lostNetwork()
{
	for (auto *r : CCFaultReporter::all) r->raise();
	for (auto *p : CCPipe::all) if (!strcmp(p->cls, "log pipe")) p->written();
}
static void pulled(const char *name)
{
	now = name; auto *pci = new IOPCIDevice; auto *bus = new AnxWiFiBus(pci);
	CHECK(match(bus, false)); theLoop = bus->wq; theLoop->retain(); IOSleep(2000);
	IOService::announced = lostNetwork; bus->terminate(); bus->release();
	IOSleep(2000); OSSafeReleaseNULL(theLoop);
	if (left()) { CHECK(!"the card's driver could not go"); show(); live.clear(); }
	pci->release();
}

int main()
{
	pulled("pulled while joined");
	for (int i = 0; i < 5; i++) round("start, unload", 0, false, false, 0, true);
	round("base start fails", 3, true, false, 0, false);
	round("base start fails, then a good start", 1, true, false, 0, true);
	round("hardware fails", 3, false, true, 0, false);
	round("hardware fails, then a good start", 1, false, true, 0, true);
	for (int m : {1, 2, 3, 4, 5, 6}) round("no memory for one of the six", 1, false, false, m, true);
	printf("unload: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
