// Just enough of IOKit to run hw_virtio.cpp in a host program (virtio_fault_test.cpp): one thread, a clock that only
// moves when the driver waits, memory that can run out, and a device (the test's) that works while the driver sleeps.
// The headers beside this one (IOKit/, kern/, mach/, pexpert/) only include it.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <map>
#include <string>

typedef int32_t SInt32; typedef int64_t SInt64; typedef uint32_t UInt32; typedef uint8_t UInt8; typedef uint16_t UInt16;
typedef uint64_t IOByteCount, IOPhysicalAddress; typedef size_t vm_size_t; typedef int IOReturn; typedef uint32_t IOOptionBits;
typedef int task_t;
enum { kIOReturnSuccess = 0, kIOReturnError = 0x2bc, kIOReturnUnsupported = 0x2c7, kIOReturnBadArgument = 0x2c2,
       kIOReturnNotReady = 0x2d8, kIOReturnNotResponding = 0x2ed, kIOReturnBusy = 0x2d5, kIOReturnNoMemory = 0x2bd };
enum { kernel_task = 0, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 16, kIOMemoryMapperNone = 1, kIOMapInhibitCache = 1 };
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIMSICapability = 5, kIOPCIPCIExpressCapability = 0x10, kIOPCIMSIXCapability = 0x11,
       kIOPCIConfigCommand = 4, kIOPCICommandMemorySpace = 2, kIOPCIConfigClassCode = 9 };
enum { THREAD_UNINT = 0, kMicrosecondScale = 1000, kMillisecondScale = 1000000 };
#define PAGE_SIZE 4096ul
#define round_page(x) (((x) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))

namespace kit {
extern uint64_t now;                    // ns
extern int failAt, allocs, live, bad;   // the failAt-th allocation from now fails (-1: all, 0: none); live ones; rules broken
extern bool keep;                       // and every one after it
extern int spin;                        // simple locks held
extern unsigned lines;                  // log lines
extern std::map<std::string, uint32_t> args;
extern void (*idle)();                  // the device's turn
extern void (*freed)(void *mem, size_t len);
void broke(const char *what);
bool may(const char *what);             // an allocation: allowed here, and is there memory
inline void pass(uint64_t ns) { if (spin) broke("slept with a spin lock held"); now += ns; if (idle) idle(); }
}
static inline void IOLog(const char *f, ...)
{
	kit::lines++;
	if (getenv("V")) { va_list a; va_start(a, f); printf("  [%8.3f] ", (double)kit::now / 1e9); vprintf(f, a); va_end(a); }
}
static inline void *kitAlloc(size_t n) { if (!kit::may("allocated")) return nullptr; kit::live++; return calloc(1, n); }
static inline void kitFree(void *p) { if (kit::spin) kit::broke("freed with a spin lock held"); kit::live--; free(p); }
#define IONew(T, n) ((T *)kitAlloc(sizeof(T) * (n)))
#define IODelete(p, T, n) kitFree(p)
#define IOMalloc(n) kitAlloc(n)
#define IOFree(p, n) kitFree(p)
#define IOMallocPageable(n, a) kitAlloc(n)
#define IOFreePageable(p, n) kitFree(p)
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)

static inline void IODelay(unsigned us) { kit::now += us * 1000ull; }
static inline void IOSleep(unsigned ms) { kit::pass(ms * 1000000ull); }
static inline uint64_t mach_absolute_time() { return kit::now += 100; }
static inline void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = kit::now + (uint64_t)n * scale; }
static inline void absolutetime_to_nanoseconds(uint64_t a, uint64_t *ns) { *ns = a; }

struct IOLock { bool held; };
static inline IOLock *IOLockAlloc() { return IONew(IOLock, 1); }
static inline void IOLockFree(IOLock *l) { if (l->held) kit::broke("freed a lock that is held"); kitFree(l); }
static inline void IOLockLock(IOLock *l)
{
	if (kit::spin) kit::broke("took a lock with a spin lock held");
	if (l->held) { kit::broke("took a lock it holds"); abort(); }
	l->held = true;
}
static inline bool IOLockTryLock(IOLock *l) { return l->held ? false : (l->held = true); }
static inline void IOLockUnlock(IOLock *l) { if (!l->held) kit::broke("let go of a lock it does not hold"); l->held = false; }
static inline void IOLockWakeup(IOLock *, void *, bool) {}
static inline int IOLockSleepDeadline(IOLock *l, void *, uint64_t dl, int)
{
	if (!l->held) kit::broke("sleeps on a lock it does not hold");
	l->held = false;
	kit::pass(dl > kit::now ? dl - kit::now : 0);
	l->held = true;
	return 0;
}
struct IOSimpleLock { bool held; };
static inline IOSimpleLock *IOSimpleLockAlloc() { return IONew(IOSimpleLock, 1); }
static inline void IOSimpleLockFree(IOSimpleLock *l) { kitFree(l); }
static inline void IOSimpleLockLock(IOSimpleLock *l) { if (l->held) { kit::broke("took a spin lock it holds"); abort(); } l->held = true; kit::spin++; }
static inline void IOSimpleLockUnlock(IOSimpleLock *l) { l->held = false; kit::spin--; }
static inline SInt32 OSIncrementAtomic(volatile SInt32 *p) { return __sync_fetch_and_add(p, 1); }
static inline SInt64 OSIncrementAtomic64(volatile SInt64 *p) { return __sync_fetch_and_add(p, 1); }

typedef void *thread_call_param_t;
struct ThreadCall { void (*fn)(void *, void *); void *p; bool on; };
typedef ThreadCall *thread_call_t;
static inline thread_call_t thread_call_allocate(void (*fn)(void *, void *), void *p)
{
	thread_call_t t = IONew(ThreadCall, 1);
	if (t) { t->fn = fn; t->p = p; }
	return t;
}
static inline void thread_call_enter(thread_call_t t) { t->on = true; }
static inline void thread_call_enter_delayed(thread_call_t t, uint64_t) { t->on = true; }
static inline void thread_call_cancel_wait(thread_call_t t) { t->on = false; }
static inline void thread_call_free(thread_call_t t) { kitFree(t); }
static inline void kitRun(thread_call_t t) { if (t && t->on) { t->on = false; t->fn(t->p, nullptr); } }

struct OSObject { int refs = 1; virtual ~OSObject() {} void retain() { refs++; } void release() { if (!--refs) delete this; } };
struct IOMemoryDescriptor : OSObject {
	uint8_t *p = nullptr; size_t len = 0;
	int prepare() { return 0; }
	int complete() { return 0; }
	uint64_t getLength() { return len; }
	uint64_t getPhysicalSegment(uint64_t off, uint64_t *n, int = 0) { if (n) *n = off < len ? len - off : 0; return off < len ? (uint64_t)p + off : 0; }
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, int, size_t n, uint64_t)
	{
		if (!kit::may("allocated")) return nullptr;
		auto *m = new IOBufferMemoryDescriptor;
		m->len = round_page(n);
		m->p = (uint8_t *)aligned_alloc(PAGE_SIZE, m->len);
		kit::live++;
		return m;
	}
	void *getBytesNoCopy() { return p; }
	~IOBufferMemoryDescriptor() { if (kit::freed) kit::freed(p, len); kit::live--; free(p); }
};
struct IODeviceMemory : IOMemoryDescriptor { uint64_t getPhysicalAddress() { return (uint64_t)p; } };
struct IOMemoryMap : OSObject {
	uint8_t *p = nullptr; size_t len = 0;
	uint64_t getLength() { return len; }
	uint64_t getVirtualAddress() { return (uint64_t)p; }
};
struct IOPCIDevice {
	uint8_t cfg[256]; uint8_t *bar; size_t barLen; bool master;
	uint8_t configRead8(int o) { return cfg[o & 255]; }
	uint16_t configRead16(int o) { uint16_t v; memcpy(&v, cfg + (o & 254), 2); return v; }
	uint32_t configRead32(int o) { uint32_t v; memcpy(&v, cfg + (o & 252), 4); return v; }
	void configWrite8(int o, uint8_t v) { cfg[o & 255] = v; }
	void configWrite16(int o, uint16_t v) { memcpy(cfg + (o & 254), &v, 2); }
	void configWrite32(int o, uint32_t v) { memcpy(cfg + (o & 252), &v, 4); }
	int space; bool isInactive() { return false; }
	uint16_t configRead16(int, int o) { return configRead16(o); }
	void configWrite16(int, int o, uint16_t v) { configWrite16(o, v); }
	bool findPCICapability(uint8_t id, uint8_t *at)
	{
		uint8_t p = cfg[0x34];
		for (int i = 0; p && p != 0xff && i < 48; i++, p = cfg[p + 1]) if (cfg[p] == id) { *at = p; return true; }
		return false;
	}
	bool setMemoryEnable(bool) { return true; }
	bool setBusMasterEnable(bool on) { bool was = master; master = on; return was; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int, int = 0)
	{
		if (!kit::may("mapped")) return nullptr;
		auto *m = new IOMemoryMap; m->p = bar; m->len = barLen; return m;
	}
	IODeviceMemory *getDeviceMemoryWithRegister(int) { return nullptr; }
};
struct IOService; struct IOFilterInterruptEventSource; struct IOWorkLoop { template <class... A> IOReturn runAction(A...) { return 0; } };
enum { kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart };
// IOFilterInterruptEventSource;
static inline bool PE_parse_boot_argn(const char *n, void *v, int len)
{
	auto i = kit::args.find(n);
	if (i == kit::args.end()) return false;
	memcpy(v, &i->second, len < 4 ? (size_t)len : 4);
	return true;
}
