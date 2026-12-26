/* host test, built by test_unload.sh, which takes the functions under test out of the driver's source.
 * The classes below keep references the way macOS 27.3 was seen to (counted per caller in a running system) and the way the public
 * kernel source says: a registered service leaves its class's list only when it is detached after its termination.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

struct Obj {
	const char *cls; int refs = 1;
	explicit Obj(const char *c) : cls(c) { live[cls]++; }
	virtual ~Obj() { live[cls]--; }
	void retain() { refs++; }
	void release() { if (!--refs) free(); }
	virtual void free() { delete this; }
};
struct IOWorkLoop : Obj { using Obj::Obj; void removeEventSource(void *) {} };
struct IO80211WorkQueue : IOWorkLoop { IO80211WorkQueue() : IOWorkLoop("queue") {} };
struct IOService : Obj {
	IOService *provider = nullptr; std::vector<IOService *> clients; bool inactive = false, listed = false;
	using Obj::Obj;
	virtual IOWorkLoop *getWorkLoop() { return nullptr; }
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
	void finish()
	{
		retain();
		auto l = clients;
		for (auto *c : l) c->finish();
		if (provider) { IOService *p = provider; p->retain(); stop(p); detach(p); p->release(); }
		release();
	}
	void terminate() { if (inactive) return; canTerminate(); mark(); finish(); }
};
struct IOPCIDevice : IOService { IOPCIDevice() : IOService("pci") {} };

struct CCPipeOptions { uint8_t b[0x350]; };
struct CCStreamOptions { uint8_t b[0x358]; };
struct CCPipe : IOService {
	IOService *owner; bool started = false, timer = false;
	CCPipe(IOService *o, const char *n) : IOService(n), owner(o) { attach(o); o->retain(); registerService(); }
	void canTerminate() override { CHECK(started); }                 /* page fault in macOS */
	void free() override { CHECK(!timer); owner->release(); IOService::free(); }
};
struct CCStream : IOService {
	CCPipe *pipe;
	CCStream(CCPipe *p, const char *n) : IOService(n), pipe(p) { attach(p); p->retain(); registerService(); }
	void free() override { pipe->release(); IOService::free(); }
};
struct CCDataStream : CCStream { using CCStream::CCStream; };
struct CCFaultReporter : Obj {
	CCStream *stream;
	explicit CCFaultReporter(CCStream *s) : Obj("reporter"), stream(s) { s->retain(); }
	void freeResources() { OSSafeReleaseNULL(stream); }
	void free() override { freeResources(); Obj::free(); }
};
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

struct AnxWiFiBus : IOService {
	IOPCIDevice *pci; IO80211WorkQueue *wq = new IO80211WorkQueue;
	explicit AnxWiFiBus(IOPCIDevice *p) : IOService("bus"), pci(p) { p->retain(); attach(p); registerService(); }
	IOWorkLoop *getWorkLoop() override { return wq; }
	void free() override { OSSafeReleaseNULL(wq); OSSafeReleaseNULL(pci); IOService::free(); }
};
struct Timer { void cancelTimeout() {} void release() {} };
struct Backend { void disconnect(int) {} void powerOff() {} };
struct Iface : IOService { Iface() : IOService("interface") {} };
static bool failBase;
struct IO80211Controller : IOService {
	Obj *logger = nullptr; IO80211FaultReporter *faults = nullptr;
	IO80211Controller() : IOService("controller") {}
	virtual CCStream *getLogger() = 0;
	virtual IO80211FaultReporter *getFaultReporterFromDriver() = 0;
	bool start(IOService *) override
	{
		logger = getLogger(); faults = getFaultReporterFromDriver(); CHECK(logger && faults);
		if (logger) logger->retain();
		if (faults) faults->retain();
		return !failBase;
	}
	void free() override                                             /* the family lets go of both only here */
	{
		CHECK(!faults || faults->rep->stream);                   /* to be safe: it may still take its callbacks back */
		OSSafeReleaseNULL(logger); OSSafeReleaseNULL(faults); IOService::free();
	}
};
struct AnxWiFiController : IO80211Controller {
	typedef IO80211Controller super;
	struct EvSlot {}; struct Bss {}; enum { kEvSlots = 1, kMaxBss = 1 };
	void *ring = nullptr, *bss = nullptr, *evLock = nullptr, *testCall = nullptr;
	AnxWiFiBus *bus = nullptr; IOPCIDevice *pci = nullptr; IO80211WorkQueue *wq = nullptr;
	CCPipe *logPipe = nullptr, *dataPipe = nullptr; CCStream *logStream = nullptr, *dataStream = nullptr;
	CCFaultReporter *faultReporter = nullptr; IO80211FaultReporter *faultWrapper = nullptr;
	bool useMock = false, baseStarted = false, pipesStarted = false, logStarted = false, dataStarted = false;
	bool ifaceStarted = false, ifaceInFamily = false, ifaceAttached = false;
	Backend *be = nullptr; Iface *iface = nullptr;
	Timer *nameTimer = nullptr, *repostTimer = nullptr, *joinTimer = nullptr, *testTimer = nullptr, *restartTimer = nullptr, *lqmTimer = nullptr, *evSource = nullptr;
	void detachInterface(Iface *, bool) {}
	CCStream *getLogger() override { return logStream; }
	IOWorkLoop *getWorkLoop() override { return wq; }
	IO80211FaultReporter *getFaultReporterFromDriver() override;
	bool createWorkQueue(), createCoreCapture(), start(IOService *) override;
	void stopCoreCapture(), teardown(IOService *), free() override;
	void stop(IOService *p) override { teardown(p); }
};
#define super std::remove_reference_t<decltype(*this)>::super
#include "unload.inc"
#undef super

static int left() { int n = 0; for (auto &l : live) if (l.first != "pci" && l.first != "reporter") n += l.second; return n; }
static void show() { for (auto &l : live) if (l.second) printf("   left: %d %s\n", l.second, l.first.c_str()); }

/* what IOKit does with a controller: start; if that fails, no stop, only detach and release */
static bool match(AnxWiFiBus *bus, bool lateFailure)
{
	auto *c = new AnxWiFiController; c->attach(bus);
	bool ok = c->start(bus);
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
	bus->terminate(); bus->release();                                /* unloaded, or the card pulled */
	if (left()) { CHECK(!"the kext could not be unloaded"); show(); live.clear(); }
	pci->release();
}

int main()
{
	for (int i = 0; i < 5; i++) round("start, unload", 0, false, false, 0, true);
	round("base start fails", 3, true, false, 0, false);
	round("base start fails, then a good start", 1, true, false, 0, true);
	round("hardware fails", 3, false, true, 0, false);
	round("hardware fails, then a good start", 1, false, true, 0, true);
	for (int m : {1, 2, 3, 4, 5, 6}) round("no memory for one of the six", 1, false, false, m, true);
	printf("unload: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
