// SPDX-License-Identifier: MIT
// Host test of AnathemaUSB1.cpp itself, the part usb1.h's own test plays: every piece of memory, every object, the interrupt
// and the thread refused once, at the start and while a keyboard is in use. run.sh turns the register accesses into MMIO().
#include <assert.h>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <new>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <strings.h>
#include <thread>
#include <unistd.h>
#include <vector>

void modelNew(bool); uint8_t *modelPool(uint32_t *); uint32_t modelRead(unsigned, unsigned); void modelWrite(unsigned, unsigned, uint32_t); void modelMaster(bool); void modelTick();
uint64_t modelNow(); bool modelLine(), modelRuns(), modelWaits(); void modelPlug(), modelUnplug(), modelKey(uint8_t);
#define DIE(...) do { printf("FAIL %s: ", gWhat.c_str()); printf(__VA_ARGS__); printf("\n"); for (auto &l : gLog) printf("  log: %s", l.c_str()); fflush(stdout); _exit(1); } while (0)
#define CHECK(c) do { if (!(c)) DIE("line %d: %s", __LINE__, #c); } while (0)
static std::string gWhat; static std::recursive_mutex gM; static std::vector<std::string> gLog; static std::mutex gLogLock;
static std::atomic<int> gLive, gAsked, gRefuse, gHit; static bool gOhci, gVerbose;
static std::string gRefused; static std::atomic<bool> gNoHid;
static bool refuse(const char *what) { if (gNoHid && !strcmp(what, "AnathemaUSB1HID")) return true; if (++gAsked != gRefuse) return false; gHit++; gRefused = what; return true; }      // the gRefuse-th thing asked for is refused

typedef int32_t IOReturn, kern_return_t; typedef uint32_t IOOptionBits, UInt32; typedef uint8_t UInt8; typedef uint64_t AbsoluteTime, IOByteCount;
typedef int wait_result_t, thread_t, IOHIDReportType;
enum { kIOReturnSuccess = 0, KERN_SUCCESS = 0, kIOReturnNoMemory = -1, kIOReturnUnsupported = -2, kIOReturnBadArgument = -3, kIOReturnVMError = -4, kIOReturnNotAttached = -5, kIOReturnBusy = -6, kIOReturnNoResources = -7, kIOPMAckImplied = 0 };
enum { kIODirectionOut = 2, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 16, kIOPMPowerOn = 2, kMillisecondScale = 1000000, THREAD_UNINT = 0, THREAD_TIMED_OUT = 1, THREAD_AWAKENED = 0 };
enum { kIOHIDReportTypeInput, kIOHIDReportTypeOutput, kIOHIDReportTypeFeature, kIOInterruptTypePCIMessaged = 0x10000, kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart = 2 };
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigCommand = 4, kIOPCIConfigStatus = 6, kIOPCIConfigRevisionID = 8, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigBaseAddress4 = 0x20, kIOPCIConfigInterruptLine = 0x3c, kIOPCIDeviceOnState = 2, kIOPCIPCIExpressCapability = 16 };
#define PAGE_SIZE 4096
#define PAGE_MASK 4095
static int kernel_task; static const void *const gIOServicePlane = NULL;
static void IOLog(const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); std::lock_guard<std::mutex> g(gLogLock); gLog.push_back(b); if (gVerbose) printf("%s", b); }
static unsigned lines(const char *s) { std::lock_guard<std::mutex> g(gLogLock); unsigned n = 0; for (auto &l : gLog) n += l.find(s) != std::string::npos; return n; }
static bool OSCompareAndSwap(UInt32 a, UInt32 b, volatile UInt32 *p) { return __sync_bool_compare_and_swap(p, a, b); }
static void *IOMalloc(size_t n) { if (refuse("IOMalloc")) return NULL; gLive++; void *p = malloc(n); memset(p, 0xa5, n); return p; }
static void IOFree(void *p, size_t) { gLive--; ::free(p); }

struct OSObject {
	std::atomic<int> refs{1};
	static void *operator new(size_t n) noexcept { void *p = calloc(1, n); return p; }
	static void operator delete(void *p) { ::free(p); }
	OSObject() { gLive++; } virtual ~OSObject() { gLive--; }
	virtual bool init() { return true; } virtual void free() { delete this; }
	void retain() { refs++; } void release() { if (--refs == 0) free(); }
};
#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = NULL; } } while (0)
#define OSDynamicCast(T, x) (dynamic_cast<T *>(x))
#define OSDeclareDefaultStructors(C) public: C(); static void *operator new(size_t n) noexcept { return refuse(#C) ? NULL : calloc(1, n); } private:
#define OSDefineMetaClassAndStructors(C, S) C::C() {}
struct OSString : OSObject { static OSString *withCString(const char *) { return refuse("OSString") ? NULL : new OSString; } };
struct OSNumber : OSObject { static OSNumber *withNumber(uint64_t, unsigned) { return refuse("OSNumber") ? NULL : new OSNumber; } };
struct OSDictionary : OSObject { static OSDictionary *withCapacity(unsigned) { return refuse("OSDictionary") ? NULL : new OSDictionary; } bool setObject(const char *, OSObject *) { return true; } };
struct OSData : OSObject { std::string s; static OSData *withBytes(const void *p, size_t n) { if (refuse("OSData")) return NULL; auto *d = new OSData; d->s.assign((const char *)p, n); return d; } const void *getBytesNoCopy() { return s.data(); } size_t getLength() { return s.size(); } };
struct IORegistryEntry; struct OSIterator : OSObject { OSObject *getNextObject() { return NULL; } };
struct IOPMPowerState { unsigned long a[12]; };
struct IOService : OSObject {
	bool inactive = false; bool isInactive() const { return inactive; }
	virtual bool init(OSDictionary *) { return true; } virtual bool start(IOService *) { return true; } virtual void stop(IOService *) {}
	virtual bool attach(IOService *) { return true; } virtual void detach(IOService *) {} virtual bool terminate() { inactive = true; return true; }
	virtual bool didTerminate(IOService *, IOOptionBits, bool *) { return true; } virtual IOReturn setPowerState(unsigned long, IOService *) { return 0; } virtual void systemWillShutdown(IOOptionBits) {}
	void PMinit() {} void PMstop() {} void joinPMtree(IOService *) {} void registerService() {} IOReturn registerPowerDriver(IOService *, IOPMPowerState *, unsigned) { return 0; }
	void setProperty(const char *, const char *) {} const char *getName() { return "x"; } IOService *getProvider() { return NULL; } void *getChildEntry(const void *) { return NULL; } UInt32 getPowerState() { return 2; } IOReturn getResources() { return 0; }
};
struct IORegistryEntry : IOService { OSIterator *getChildIterator(const void *) { return NULL; } };
struct IOMemoryDescriptor : OSObject { std::string s; IOByteCount getLength() { return s.size(); } IOByteCount readBytes(IOByteCount, void *p, IOByteCount n) { memcpy(p, s.data(), n); return n; } };
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	bool pool = false; uint32_t pa = 0;
	static IOBufferMemoryDescriptor *withBytes(const void *p, size_t n, int) { if (refuse("buffer")) return NULL; auto *b = new IOBufferMemoryDescriptor; b->s.assign((const char *)p, n); return b; }
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, int, size_t, uint64_t) { if (refuse("memory below 4 GB")) return NULL; auto *b = new IOBufferMemoryDescriptor; b->pool = true; modelPool(&b->pa); return b; }
	uint64_t getPhysicalSegment(int, IOByteCount *n) { *n = 32768; return pa; } void *getBytesNoCopy() { uint32_t x; return modelPool(&x); }
	void free() override;
};
struct IOMemoryMap : OSObject { uint64_t getVirtualAddress() { return 0; } uint64_t getLength() { return 0x1000; } };
static std::atomic<bool> gPin, gPinOff;     // our pin raised for no reason; switched off in the configuration space
union IOPCIAddressSpace { uint32_t bits; };
struct IOPCIDevice : IOService {
	bool isopen = false, master = false; std::map<int, uint32_t> c;
	bool open(IOService *) { return isopen = true; } void close(IOService *) { isopen = false; }
	uint32_t configRead32(int o) { return o == 0 ? 0x24d28086 : o == 8 ? (gOhci ? 0x0c031001 : 0x0c030001) : c[o]; } uint16_t configRead16(int o) { return o == 6 ? (gPin && modelWaits() ? 8 : 0) : o == 4 ? master * 4 | (gPinOff ? 0x400 : 0) : (uint16_t)configRead32(o & ~3); } uint8_t configRead8(int o) { return (uint8_t)c[o]; }
	void configWrite32(int o, uint32_t v) { c[o] = v; } void configWrite16(int o, uint16_t v) { if (o == 4) gPinOff = v & 0x400; else c[o] = v; } void configWrite8(int o, uint8_t v) { c[o] = v; }
	// asked through the bridge (shared/pci_quiet.h): the one way to a device macOS has ended already
	IOPCIAddressSpace space = {}; uint16_t configRead16(IOPCIAddressSpace, uint8_t o) { return configRead16((int)o); }
	void configWrite16(IOPCIAddressSpace, uint8_t o, uint16_t v) { if (o == 4) setBusMasterEnable(v & 4); configWrite16((int)o, v); }
	void setMemoryEnable(bool) {} void setIOEnable(bool) {} void setBusMasterEnable(bool on) { std::lock_guard<std::recursive_mutex> g(gM); master = on; modelMaster(on); }
	IOMemoryMap *mapDeviceMemoryWithRegister(int) { return refuse("map") ? NULL : new IOMemoryMap; }
	IOReturn getInterruptType(int i, int *t) { *t = 0; return i ? kIOReturnNoResources : 0; }
	IORegistryEntry *getParentEntry(const void *) { return NULL; } UInt8 getBusNumber() { return 0; } UInt8 getDeviceNumber() { return 29; } UInt8 getFunctionNumber() { return 0; }
	bool findPCICapability(int, UInt8 *) { return false; }
#define IO(W, T) T ioRead##W(uint16_t r, IOMemoryMap *) { std::lock_guard<std::recursive_mutex> g(gM); return (T)modelRead(r, W / 8); } void ioWrite##W(uint16_t r, T v, IOMemoryMap *) { std::lock_guard<std::recursive_mutex> g(gM); modelWrite(r, W / 8, v); }
	IO(8, uint8_t) IO(16, uint16_t) IO(32, uint32_t)
};
static IOPCIDevice *gPci; static std::atomic<unsigned> gBurst; static void IODelay(unsigned) {}
void IOBufferMemoryDescriptor::free() { if (pool) { if (gPci->master) DIE("the lists went back while the controller may read memory"); memset(getBytesNoCopy(), 0xee, 32768); } delete this; }
struct Mmio { unsigned r; operator uint32_t() const { std::lock_guard<std::recursive_mutex> g(gM); return modelRead(r, 4); } void operator=(uint32_t v) const { std::lock_guard<std::recursive_mutex> g(gM); modelWrite(r, 4, v); } };
#define MMIO(x) Mmio { (unsigned)(x) }

// ---- interrupts, time and threads: the driver's thread carries the clock, a frame for every millisecond it sleeps
struct IOEventSource : OSObject { OSObject *owner; bool on = false; void enable() { on = true; } void disable() { on = false; } };
struct IOInterruptEventSource : IOEventSource {};
struct IOFilterInterruptEventSource : IOInterruptEventSource { typedef bool (*F)(OSObject *, IOFilterInterruptEventSource *); typedef void (*A)(OSObject *, IOInterruptEventSource *, int); F f; A a; static IOFilterInterruptEventSource *filterInterruptEventSource(OSObject *o, A a, F f, IOService *, int); void free() override; };
static IOFilterInterruptEventSource *gIrq;
IOFilterInterruptEventSource *IOFilterInterruptEventSource::filterInterruptEventSource(OSObject *o, A a, F f, IOService *, int) { if (refuse("interrupt")) return NULL; auto *e = new IOFilterInterruptEventSource; e->owner = o; e->a = a; e->f = f; std::lock_guard<std::recursive_mutex> g(gM); gIrq = e; return e; }
void IOFilterInterruptEventSource::free() { { std::lock_guard<std::recursive_mutex> g(gM); gIrq = NULL; } delete this; }
struct IOWorkLoop : OSObject { typedef IOReturn (*Run)(OSObject *, void *, void *, void *, void *); IOReturn runAction(Run f, OSObject *o, void *a) { return f(o, a, NULL, NULL, NULL); } static IOWorkLoop *workLoop() { return refuse("work loop") ? NULL : new IOWorkLoop; } IOReturn addEventSource(IOEventSource *) { return refuse("event source") ? kIOReturnNoMemory : 0; } void removeEventSource(IOEventSource *) {} };
static std::atomic<unsigned> gBurstsSeen;
static void pump()
{
	std::lock_guard<std::recursive_mutex> g(gM); modelTick();
	if (gIrq && gIrq->on && modelLine()) { if (gIrq->f(gIrq->owner, gIrq)) gIrq->a(gIrq->owner, gIrq, 1); else DIE("our own interrupt was declined"); }
	// a line that never falls: ours (gPin), or a neighbour's
	if (gIrq && gIrq->on && (!gPin || !gPinOff)) for (unsigned i = 0; i < gBurst; i++) { gBurstsSeen++; if (gIrq->f(gIrq->owner, gIrq)) gIrq->a(gIrq->owner, gIrq, 1); }
}
static void IOSleep(unsigned ms) { while (ms--) pump(); }
static void clock_get_uptime(uint64_t *t) { std::lock_guard<std::recursive_mutex> g(gM); *t = modelNow() * 1000000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
static void clock_interval_to_deadline(uint32_t n, uint64_t scale, uint64_t *d) { clock_get_uptime(d); *d += n * scale; }
struct IOLock { std::mutex m; std::condition_variable c; std::map<void *, unsigned> woken; };
static IOLock *IOLockAlloc() { if (refuse("lock")) return NULL; gLive++; return new IOLock; } static void IOLockFree(IOLock *l) { gLive--; delete l; }
static void IOLockLock(IOLock *l) { l->m.lock(); } static void IOLockUnlock(IOLock *l) { l->m.unlock(); }
static void IOLockWakeup(IOLock *l, void *e, bool) { l->woken[e]++; l->c.notify_all(); }
static thread_local bool tDriver; static std::thread gThread; static std::atomic<bool> gStarted;
static int IOLockSleepDeadline(IOLock *l, void *e, uint64_t until, int)
{
	unsigned n = l->woken[e];
	if (!tDriver) { std::unique_lock<std::mutex> u(l->m, std::adopt_lock); bool ok = l->c.wait_for(u, std::chrono::seconds(20), [&] { return l->woken[e] != n; }); u.release(); return ok ? THREAD_AWAKENED : THREAD_TIMED_OUT; }
	for (;;) { l->m.unlock(); pump(); std::this_thread::yield(); uint64_t t; clock_get_uptime(&t); l->m.lock(); if (l->woken[e] != n) return THREAD_AWAKENED; if (t >= until) return THREAD_TIMED_OUT; }
}
static int IOLockSleep(IOLock *l, void *e, int) { if (IOLockSleepDeadline(l, e, 0, 0) == THREAD_TIMED_OUT) DIE("the driver's thread does not end"); return 0; }
static int kernel_thread_start(void (*f)(void *, int), void *a, thread_t *) { if (refuse("thread")) return 1; gStarted = true; gThread = std::thread([=] { tDriver = true; f(a, 0); }); return 0; }
static void thread_deallocate(int) {} static void thread_terminate(int) {} static int current_thread() { return 0; }
static bool anxOff(const char *) { return false; }

struct IOHIDDevice : IOService {
	virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const = 0; virtual OSString *newTransportString() const = 0; virtual OSString *newProductString() const = 0;
	virtual OSNumber *newVendorIDNumber() const = 0, *newProductIDNumber() const = 0, *newVersionNumber() const = 0, *newCountryCodeNumber() const = 0, *newLocationIDNumber() const = 0;
	virtual IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) = 0;
	bool start(IOService *) override
	{
		OSObject *o[] = { newTransportString(), newProductString(), newVendorIDNumber(), newProductIDNumber(), newVersionNumber(), newCountryCodeNumber(), newLocationIDNumber() }; for (auto *x : o) if (x) x->release();
		IOMemoryDescriptor *d = NULL; if (newReportDescriptor(&d) != 0) return false;
		d->release(); std::lock_guard<std::recursive_mutex> g(gM); keyboards++; return true;
	}
	bool terminate() override { std::lock_guard<std::recursive_mutex> g(gM); if (inactive) DIE("ended twice"); keyboards--; return IOService::terminate(); }
	IOReturn handleReport(IOMemoryDescriptor *b, int, int) { std::lock_guard<std::recursive_mutex> g(gM); got.push_back((uint8_t)b->s[2]); return 0; }
	static int keyboards; static std::vector<uint8_t> got;
};
int IOHIDDevice::keyboards; std::vector<uint8_t> IOHIDDevice::got;
#include "usb1_shell.inc"

// ---- the test
static IOService *drv;
static void wait(unsigned ms) { uint64_t t, n; clock_get_uptime(&t); do { usleep(50); clock_get_uptime(&n); } while (n < t + ms * 1000000ull); }
static bool begin() { gLog.clear(); gThread = std::thread(); int r = gRefuse; gRefuse = 0; drv = new AnathemaUSB1; gAsked = 0; gRefuse = r; CHECK(drv->init(NULL)); return drv->start(gPci); }
static void end(bool started)
{
	if (started) { bool defer = false; drv->inactive = true; drv->didTerminate(gPci, 0, &defer); drv->stop(gPci); }
	if (gThread.joinable()) gThread.join();
	CHECK(!gPci->isopen); CHECK(!gPci->master); CHECK(!modelRuns() || !started);
	drv->detach(gPci); drv->release(); drv = NULL;
	if (gLive) DIE("%d things were not given back (refused: %s)", (int)gLive, gRefused.c_str());
}
static void types(uint8_t k) { size_t n; { std::lock_guard<std::recursive_mutex> g(gM); n = IOHIDDevice::got.size(); modelKey(k); modelKey(0); } wait(300); std::lock_guard<std::recursive_mutex> g(gM); auto &v = IOHIDDevice::got; if (v.size() != n + 2 || v[n] != k || v[n + 1]) DIE("key %u did not arrive (refused: %s)", k, gRefused.c_str()); }
static void fresh() { { std::lock_guard<std::recursive_mutex> g(gM); modelNew(gOhci); } gPci->c.clear(); gPci->master = gPci->isopen = false; gPinOff = false; IOHIDDevice::keyboards = 0; IOHIDDevice::got.clear(); gRefused = ""; gHit = 0; }
#define LOCKED(...) do { std::lock_guard<std::recursive_mutex> g(gM); __VA_ARGS__; } while (0)
int main(int argc, char **)
{
	gVerbose = argc > 1; gPci = new IOPCIDevice; gLive = 0;
	for (int o = 0; o < 2; o++) {
		gOhci = o; unsigned refusedStart = 0, clocked = 0, lateKey = 0, lateOnce = 0;
		// the start: each thing it asks for refused once
		for (int n = 1;; n++) {
			gWhat = std::string(o ? "ohci" : "uhci") + ", start, refusal " + std::to_string(n); fresh(); gAsked = 0; gRefuse = n; bool up = begin(); bool hit = gHit; gRefuse = 0;
			if (!up) { CHECK(hit); if (lines("not started") != 1 || gLog.size() != 1) DIE("refused %s: not one line in the log", gRefused.c_str()); refusedStart++; }
			else { CHECK(lines("not started") == 0); if (hit) { clocked++; CHECK(lines("looking by the clock") == 1); } LOCKED(modelPlug()); wait(1500); CHECK(IOHIDDevice::keyboards == 1); types(4); }
			end(up); if (!hit) break;
		}
		// in use: each thing a keyboard being plugged in asks for refused once, then it is plugged in anew
		for (int n = 1;; n++) {
			gWhat = std::string(o ? "ohci" : "uhci") + ", plug, refusal " + std::to_string(n); fresh(); gRefuse = 0; CHECK(begin()); wait(300); gLog.clear(); LOCKED(gAsked = 0; gRefuse = n; modelPlug()); wait(1500); bool hit = gHit, there; LOCKED(there = IOHIDDevice::keyboards == 1; gRefuse = 0);
			if (there) types(5); else DIE("refused %s once: the keyboard stays dead", gRefused.c_str());
			if (lines("did not take") > 1 || lines("no keyboard")) DIE("refused %s: wrong lines in the log", gRefused.c_str());
			lateOnce += lines("did not take");
			LOCKED(modelUnplug()); wait(500); CHECK(IOHIDDevice::keyboards == 0); LOCKED(modelPlug()); wait(1500); CHECK(IOHIDDevice::keyboards == 1); types(6); lateKey++;
			end(true); if (!hit) break;
		}
		// a report without memory: lost; the next ones arrive, nothing is written
		gWhat = std::string(o ? "ohci" : "uhci") + ", reports"; fresh(); gRefuse = 0; CHECK(begin()); LOCKED(modelPlug()); wait(1500); gLog.clear();
		for (int i = 0; i < 50; i++) { LOCKED(gAsked = 0; gRefuse = 1 + (i & 1); modelKey(7); modelKey(0)); wait(100); }
		gRefuse = 0; CHECK(gHit == 50); size_t n; LOCKED(n = IOHIDDevice::got.size()); CHECK(n == 50); CHECK(gLog.empty()); types(8); end(true);
		// refused for ever: a few lines in ten minutes; and with memory again it comes by itself
		gWhat = std::string(o ? "ohci" : "uhci") + ", refused for ever"; fresh(); CHECK(begin()); gLog.clear(); LOCKED(gNoHid = true; modelPlug()); wait(600000); CHECK(IOHIDDevice::keyboards == 0); if (gLog.size() > 7) DIE("a log flood");
		LOCKED(gNoHid = false); wait(12000); CHECK(IOHIDDevice::keyboards == 1); types(9); end(true);
		// the line of our pin never falls: ours is switched off, once; a neighbour's storm on the same line is left alone
		for (int ours = 0; ours < 2; ours++) {
			gWhat = std::string(o ? "ohci" : "uhci") + (ours ? ", pin stuck" : ", a busy neighbour"); fresh(); CHECK(begin()); LOCKED(modelPlug()); wait(1500); gLog.clear(); LOCKED(gPin = ours; gBurst = 2);
			for (int i = 0; i < 60; i++) { LOCKED(modelKey(i & 1 ? 0 : 9)); wait(20); }       // in use; the pin is seen raised only while a report waits
			wait(1000);
			CHECK(gPinOff == (bool)ours); unsigned was = gBurstsSeen; types(10); wait(1000); CHECK((gBurstsSeen > was) == !ours); if (lines("pin is stuck") != (unsigned)ours || gLog.size() != (unsigned)ours) DIE("wrong lines in the log");
			CHECK(drv->setPowerState(0, NULL) == 0); CHECK(drv->setPowerState(1, NULL) == 0); wait(1500); CHECK(gPinOff == (bool)ours); types(11); CHECK(gLog.size() == (unsigned)ours); LOCKED(gBurst = 0); types(12); end(true); gPin = false;
		}
		printf("%s: start refused cleanly %u, by the clock %u; plugging in: %u refusals tried again, %u keyboards work; 50 reports lost, the next arrive\n", o ? "ohci" : "uhci", refusedStart, clocked, lateOnce, lateKey);
	}
	printf("shell passed\n");
}
