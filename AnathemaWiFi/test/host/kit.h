/*
 * kit.h: the part of IOKit the chip backends use, as a Linux program, so that a backend's own source file runs in a host
 * test: one thread, a clock that only moves when somebody sleeps, registers that are plain memory. forward.sh makes every
 * <IOKit/...> include end up here. It is stricter than the kernel where that finds mistakes: sleeping, allocating or
 * taking a mutex with a spin lock held, and freeing with the wrong size, end the program.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <sched.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <map>
#include <string>

typedef uint8_t UInt8; typedef uint16_t UInt16; typedef uint32_t UInt32; typedef uint64_t UInt64; typedef int32_t SInt32;
typedef int IOReturn; typedef UInt32 IOOptionBits; typedef unsigned long vm_size_t; typedef int kern_return_t; typedef int wait_result_t;

#define KIT_CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "kit: " __VA_ARGS__); fputc('\n', stderr); abort(); } } while (0)

/* ---- knobs and counters of the test ---- */
inline uint64_t kitNs = 1000000000ull;          /* the clock */
inline int kitSpin = 0;                         /* spin locks held */
inline bool kitQuiet = true;                    /* swallow the driver's log */
inline char kitLastLog[512]; inline void (*kitOnLog)(const char *) = nullptr;
inline char kitAllLog[8192];                    /* the lines since a test last emptied it */
inline int kitLogs = 0;                          /* lines the driver has logged */
inline long kitDmaCalls = 0, kitDmaFail = 0;    /* the kitDmaFail-th DMA allocation (from 1) fails */
inline uint64_t kitDmaMax = ~0ull;              /* no piece longer than this is left */
inline bool kitDmaPageHigh = false;             /* a piece of one page or less lies above 4 GiB, whatever the mask (as in macOS 27.3) */
inline long kitCalls = 0, kitFail = 0;          /* the same for locks, work loops, event sources, threads and IOMalloc */
static inline bool kitRefused() { return ++kitCalls == kitFail; }
inline long kitDmaLive = 0, kitMallocLive = 0;  /* what is not given back */
inline uint8_t *kitRegs = nullptr; inline size_t kitRegsLen = 0;
inline void (*kitOnSleep)() = nullptr;          /* the fake card's chance to answer while the driver waits */

/* ---- libkern, IOLib ---- */
static inline void IOLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static inline void IOLog(const char *fmt, ...)
{
	va_list a; va_start(a, fmt); vsnprintf(kitLastLog, sizeof kitLastLog, fmt, a); va_end(a); kitLogs++;
	if (kitOnLog) kitOnLog(kitLastLog);
	strncat(kitAllLog, kitLastLog, sizeof kitAllLog - 1 - strlen(kitAllLog));
	if (!kitQuiet) fputs(kitLastLog, stdout);
}
/* the boot arguments of the made-up PC: none, unless a test names one with a number */
inline const char *kitBootArgs = "anxwifi_8000=1";     /* a list of name=number; the untried 8000 family is on for the tests */
inline const char *kitBootArg = nullptr; inline uint32_t kitBootVal = 0;
inline const char *kitBootArg2 = nullptr;       /* a second one, always 1 */
static inline bool PE_parse_boot_argn(const char *n, void *v, int len)
{
	if (kitBootArg2 && !strcmp(n, kitBootArg2) && len == 4) { *(uint32_t *)v = 1; return true; }
	for (const char *p = kitBootArgs; len == 4 && (p = strstr(p, n)); p += strlen(n))
		if ((p == kitBootArgs || p[-1] == ' ') && p[strlen(n)] == '=') { *(uint32_t *)v = (uint32_t)strtoul(p + strlen(n) + 1, nullptr, 0); return true; }
	if (!kitBootArg || strcmp(n, kitBootArg) || len != 4) return false;
	memcpy(v, &kitBootVal, 4); return true;
}
static inline void kitMayBlock(const char *what) { KIT_CHECK(!kitSpin, "%s with a spin lock held", what); }
static inline void IOSleep(unsigned ms) { kitMayBlock("IOSleep"); kitNs += ms * 1000000ull; if (kitOnSleep) kitOnSleep(); }
static inline void IODelay(unsigned us) { kitNs += us * 1000ull; }
#if defined(__has_feature)
#if __has_feature(memory_sanitizer)
#include <sanitizer/msan_interface.h>
#define kitNeverWritten(p, n) __msan_poison(p, n)
#endif
#endif
#ifndef kitNeverWritten
#define kitNeverWritten(p, n) ((void)0)
#endif
static inline void *IOMalloc(size_t n)
{
	kitMayBlock("IOMalloc");
	if (kitRefused()) return nullptr;
	size_t *p = (size_t *)malloc(n + 16); p[0] = n; memset(p + 2, 0xa5, n); kitNeverWritten(p + 2, n); kitMallocLive++; return p + 2;
}
static inline void IOFree(void *v, size_t n)
{
	size_t *p = (size_t *)v - 2; KIT_CHECK(p[0] == n, "IOFree(%zu) of %zu bytes", n, p[0]); kitMallocLive--; free(p);
}
static inline void read_random(void *p, unsigned n) { for (unsigned i = 0; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)rand(); }
static inline uint64_t mach_absolute_time() { return kitNs; }
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
enum { kMicrosecondScale = 1000, kMillisecondScale = 1000000 };
static inline void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = kitNs + (uint64_t)n * scale; }

static inline bool OSCompareAndSwapPtr(void *a, void *b, void *volatile *p) { return __sync_bool_compare_and_swap(p, a, b); }

/* ---- locks ---- */
struct IOLock { int held; const void *by; };	/* by: which real thread; a test may have more than one, and those wait for each other */
inline thread_local char kitSelf;
inline void (*kitOnUnlock)(IOLock *);            /* another thread that had waited for it */
struct IOSimpleLock { int held; };
typedef int IOInterruptState;
static inline IOLock *IOLockAlloc() { return kitRefused() ? nullptr : new IOLock{}; }
static inline void IOLockFree(IOLock *l) { KIT_CHECK(!l->held, "mutex freed while held"); delete l; }
static inline void IOLockLock(IOLock *l) { kitMayBlock("IOLockLock"); KIT_CHECK(!l->held || l->by != &kitSelf, "mutex taken twice"); while (__sync_lock_test_and_set(&l->held, 1)) sched_yield(); l->by = &kitSelf; }
static inline void IOLockUnlock(IOLock *l) { KIT_CHECK(l->held, "mutex not held"); l->by = nullptr; __sync_lock_release(&l->held); if (kitOnUnlock) kitOnUnlock(l); }
enum { THREAD_UNINT = 0, THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1 };
static inline int IOLockSleepDeadline(IOLock *l, void *, uint64_t until, UInt32)
{
	kitMayBlock("IOLockSleepDeadline"); KIT_CHECK(l->held, "sleep without the mutex");
	l->by = nullptr; __sync_lock_release(&l->held);
	if (kitOnSleep) kitOnSleep();
	kitNs += 1000000; while (__sync_lock_test_and_set(&l->held, 1)) sched_yield(); l->by = &kitSelf;
	return kitNs >= until ? THREAD_TIMED_OUT : THREAD_AWAKENED;
}
static inline void IOLockWakeup(IOLock *, void *, bool) {}
static inline IOSimpleLock *IOSimpleLockAlloc() { return kitRefused() ? nullptr : new IOSimpleLock{}; }
static inline void IOSimpleLockFree(IOSimpleLock *l) { KIT_CHECK(!l->held, "spin lock freed while held"); delete l; }
static inline void IOSimpleLockLock(IOSimpleLock *l) { KIT_CHECK(!l->held, "spin lock taken twice"); l->held = 1; kitSpin++; }
static inline void IOSimpleLockUnlock(IOSimpleLock *l) { KIT_CHECK(l->held, "spin lock not held"); l->held = 0; kitSpin--; }
#define IOSimpleLockLockDisableInterrupt(l) (IOSimpleLockLock(l), 0)
#define IOSimpleLockUnlockEnableInterrupt(l, s) ((void)(s), IOSimpleLockUnlock(l))

/* ---- threads: started ones are only noted; the test calls what it wants to run ---- */
typedef void (*thread_continue_t)(void *, wait_result_t); typedef struct kitThread *thread_t;
enum { KERN_SUCCESS = 0 };
inline thread_local thread_t kitThread = (thread_t)16;  /* who runs; a test that plays the driver's own thread says 32 */
static inline thread_t current_thread() { return kitThread; }
static inline int kernel_thread_start(thread_continue_t, void *, thread_t *t) { if (kitRefused()) return -1; *t = (thread_t)32; return KERN_SUCCESS; }
static inline int thread_terminate(thread_t) { return 0; }
static inline void thread_deallocate(thread_t) {}

/* ---- objects ---- */
enum { kIOReturnSuccess = 0, kIOReturnError = 1, kIOReturnUnsupported, kIOReturnNoMemory, kIOReturnNoResources, kIOReturnNotAligned };
enum { kIOMessageSystemWillSleep = 0x280, kIOMessageSystemWillPowerOff = 0x250, kIOMessageSystemWillRestart = 0x310,
	kIOMessageSystemHasPoweredOn = 0x300, kIOMessageCanSystemSleep = 0x270 };
enum { kIOInterruptTypePCIMessaged = 0x10000, kIOInterruptTypePCIMessagedX = 0x20000 };
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigCommand = 4, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigBaseAddress2 = 0x18, kIOPCIConfigBaseAddress4 = 0x20, kIOPCIMSICapability = 5, kIOPCIPCIExpressCapability = 16, kIOPCIMSIXCapability = 17, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIConfigSubSystemID = 0x2e };
enum { kIODirectionIn = 1, kIOMemoryMapperNone = 0x800, kIOMapReadOnly = 0x1000, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10 };

struct OSObject {
	int refs = 1;
	static void *operator new(size_t n) { return calloc(1, n); }
	static void operator delete(void *p) { ::free(p); }
	virtual ~OSObject() {}
	virtual bool init() { return true; }
	void retain() { refs++; }
	void release() { KIT_CHECK(refs > 0, "released too often"); if (--refs == 0) delete this; }
};
#define OSDeclareDefaultStructors(C) public: C() {} private:
#define OSDefineMetaClassAndStructors(C, S)
#define OSTypeAlloc(C) (new C)
#define OSDynamicCast(T, x) (dynamic_cast<T *>(x))
#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = nullptr; } } while (0)

struct OSDictionary : OSObject {};
/* (the platform object: properties that outlive a driver) */
struct IOService : OSObject {
	std::map<std::string, OSObject *> props;
	bool inactive = false; bool isInactive() const { return inactive; }
	static IOService *getPlatform() { static IOService *p = new IOService; return p; }
	static struct OSDictionary *serviceMatching(const char *) { return nullptr; }
	static IOService *copyMatchingService(struct OSDictionary *) { return nullptr; }
	IOService *getProvider() { return nullptr; }
	void removeProperty(const char *k) { auto i = props.find(k); if (i != props.end()) { i->second->release(); props.erase(i); } }
	bool setProperty(const char *k, OSObject *o) { o->retain(); removeProperty(k); props[k] = o; return true; }
	OSObject *copyProperty(const char *k) { auto i = props.find(k); if (i == props.end()) return nullptr; i->second->retain(); return i->second; }
};
struct IONotifier : OSObject { void remove() { release(); } };
typedef IOReturn (*IOServiceInterestHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
inline IOServiceInterestHandler kitSleepWake = nullptr; inline void *kitSleepWakeOf = nullptr;
static inline IONotifier *registerPrioritySleepWakeInterest(IOServiceInterestHandler h, void *of, void * = nullptr) { kitSleepWake = h; kitSleepWakeOf = of; return new IONotifier; }
struct sleepWakeNote { unsigned long returnValue; };

inline void *kernel_task = nullptr;
struct IOBufferMemoryDescriptor;
/* nodes from calloc: libstdc++ fills them in code that MSan does not see */
template <class T> struct KitZeroed {
	typedef T value_type; KitZeroed() {} template <class U> KitZeroed(const KitZeroed<U> &) {}
	T *allocate(size_t n) { return (T *)calloc(n, sizeof(T)); } void deallocate(T *p, size_t) { ::free(p); }
	template <class U> bool operator==(const KitZeroed<U> &) const { return true; }
};
inline std::map<uint64_t, IOBufferMemoryDescriptor *, std::less<uint64_t>, KitZeroed<std::pair<const uint64_t, IOBufferMemoryDescriptor *>>> kitDmaAt;         /* by the address the card uses */
struct IOBufferMemoryDescriptor : OSObject {
	uint8_t *va = nullptr; uint64_t pa = 0; size_t len = 0;
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(void *, IOOptionBits, uint64_t n, uint64_t mask)
	{
		static uint64_t next = 0x10000000;
		if (++kitDmaCalls == kitDmaFail || n > kitDmaMax) return nullptr;
		if (uint64_t a = mask & (0 - mask); a > 4096) next = (next + a - 1) & ~(a - 1);
		auto *m = new IOBufferMemoryDescriptor;
		m->va = (uint8_t *)aligned_alloc(4096, (n + 4095) & ~4095ull); m->len = n; m->pa = next; next += (n + 8191) & ~4095ull;
		if (kitDmaPageHigh && n <= 4096) m->pa += 1ull << 32;
		kitDmaAt[m->pa] = m;
		kitDmaLive++;
		return m;
	}
	~IOBufferMemoryDescriptor() override { kitDmaAt.erase(pa); ::free(va); kitDmaLive--; }
	IOReturn prepare() { return 0; } IOReturn complete() { return 0; }
	void *getBytesNoCopy() { return va; } uint64_t getLength() { return len; }
	uint64_t getPhysicalSegment(uint64_t o, uint64_t *n, unsigned) { *n = len - o; return pa + o; }
};
/* what the card finds at an address: null when not all of it lies in one piece */
static inline uint8_t *kitDma(uint64_t pa, size_t n)
{
	auto i = kitDmaAt.upper_bound(pa);
	if (i == kitDmaAt.begin()) return nullptr;
	auto *m = (--i)->second;
	return pa + n <= m->pa + m->len ? m->va + (pa - m->pa) : nullptr;
}
typedef uint64_t IOByteCount, mach_vm_address_t; typedef void *event_t;
static inline void clock_absolutetime_interval_to_deadline(uint64_t n, uint64_t *d) { *d = kitNs + n; }
enum { kIODMACommandOutputHost64 = 1 };
struct IODMACommand : OSObject {
	enum { kMapped = 0 }; struct Segment64 { UInt64 fIOVMAddr, fLength; };
	IOBufferMemoryDescriptor *md = nullptr;
	static IODMACommand *withSpecification(int, int, uint64_t, int, uint64_t, uint32_t)
	{
		if (++kitDmaCalls == kitDmaFail) return nullptr;
		return new IODMACommand;
	}
	IOReturn setMemoryDescriptor(IOBufferMemoryDescriptor *m) { md = m; m->retain(); return 0; }
	IOBufferMemoryDescriptor *getIOMemoryDescriptor() const { return md; }
	IOReturn clearMemoryDescriptor() { OSSafeReleaseNULL(md); return 0; }
	IOReturn gen64IOVMSegments(UInt64 *off, Segment64 *s, UInt32 *n)
	{
		if (++kitDmaCalls == kitDmaFail) return kIOReturnNoResources;
		s->fIOVMAddr = md->pa + *off; s->fLength = md->len - *off; *n = 1; return 0;
	}
};
struct IOMemoryMap : OSObject {
	uint64_t getVirtualAddress() { return (uint64_t)kitRegs; } uint64_t getLength() { return kitRegsLen; } uint64_t getPhysicalAddress() { return 0xf0000000; }
};
struct OSString : OSObject { const char *getCStringNoCopy() { return ""; } unsigned getLength() { return 0; } };
struct OSData : OSObject { uint8_t *bytes = nullptr; unsigned n = 0; ~OSData() override { ::free(bytes); } const void *getBytesNoCopy() { return bytes; } unsigned getLength() { return n; } };
struct IORegistryEntry : OSObject { static IORegistryEntry *fromPath(const char *, const void *) { return nullptr; } OSObject *getProperty(const char *) { return nullptr; } OSObject *copyProperty(const char *) { return nullptr; } };
inline const void *gIODTPlane; static inline void thread_wakeup(event_t) {}
struct IOMemoryDescriptor : OSObject {          /* the PC's memory: nothing there */
	static IOMemoryDescriptor *withAddressRange(uint64_t, uint64_t, unsigned, void *) { return nullptr; }
	IOReturn prepare() { return 1; } IOReturn complete() { return 0; } IOMemoryMap *map(unsigned) { return nullptr; }
};
struct IODeviceMemory : OSObject { uint64_t at = 0xf0000000; uint64_t getPhysicalAddress() { return at; } uint64_t getLength() { return 0x100000; } };
inline void (*kitOnMaster)(bool on) = nullptr;   /* bus mastering changes */
struct IOEventSource;
inline void (*kitOnRemove)(IOEventSource *) = nullptr;      /* a source leaves its work loop */
inline void (*kitOnConfig)(int o, uint16_t v) = nullptr;   /* a word is about to be written to the configuration space */
inline UInt16 (*kitCfg)(int o, UInt16 holds) = nullptr;     /* a card that answers something else than its configuration space holds */
inline bool kitCfgDeaf = false;                  /* ... and takes nothing written there */
inline void (*kitOnMsi)() = nullptr;             /* a message interrupt is registered, before macOS switches bus mastering on */
struct IOPCIAddressSpace { uint32_t bits; };
struct IOPCIDevice : IOService {
	uint8_t cfg[256] = {};
	IOPCIAddressSpace space = { 0x20000 };
	/* once macOS has ended the device, only the form with an address reaches the card (IOPCIFamily, configAccess()) */
	UInt16 configRead16(IOPCIAddressSpace, UInt8 o) { return read16(o); }
	void configWrite16(IOPCIAddressSpace, UInt8 o, UInt16 v) { write16(o, v); }
	UInt16 configRead16(int o) { return inactive ? 0xffff : read16(o); }
	void configWrite16(int o, UInt16 v) { if (!inactive) write16(o, v); }
	UInt16 read16(int o) { UInt16 v = (uint16_t)(cfg[o] | cfg[o + 1] << 8); return kitCfg ? kitCfg(o, v) : v; }
	bool setProperty(const char *, const char *) { return true; }
	bool setProperty(const char *k, void *v, unsigned n) { auto *d = new OSData; d->bytes = (uint8_t *)malloc(n); memcpy(d->bytes, v, d->n = n); IOService::setProperty(k, d); d->release(); return true; }
	void configWrite32(int o, UInt32 v) { memcpy(cfg + o, &v, 4); }
	UInt32 configRead32(int o) { return configRead16(o) | (uint32_t)configRead16(o + 2) << 16; }
	void write16(int o, UInt16 v) { if (kitCfgDeaf) return; if (kitOnConfig) kitOnConfig(o, v); cfg[o] = (uint8_t)v; cfg[o + 1] = v >> 8; }
	UInt32 extendedConfigRead8(int o) { return cfg[o & 255]; } UInt32 extendedConfigRead16(int o) { return configRead16(o & 254); } UInt32 extendedConfigRead32(int o) { return configRead32(o & 252); }
	void extendedConfigWrite8(int o, UInt32 v) { cfg[o & 255] = (uint8_t)v; } void extendedConfigWrite16(int o, UInt32 v) { configWrite16(o & 254, (UInt16)v); } void extendedConfigWrite32(int o, UInt32 v) { configWrite32(o & 252, v); }
	bool master() { return cfg[kIOPCIConfigCommand] & 4; }
	bool setBusMasterEnable(bool on) { bool was = master(); if (inactive) return false; cfg[kIOPCIConfigCommand] = (cfg[kIOPCIConfigCommand] & ~4) | (on ? 4 : 0); if (on != was && kitOnMaster) kitOnMaster(on); return was; }
	bool setMemoryEnable(bool on) { cfg[kIOPCIConfigCommand] = (cfg[kIOPCIConfigCommand] & ~2) | (on ? 2 : 0); return true; }
	void configWrite8(int o, UInt8 v) { cfg[o] = v; }
	uint8_t findPCICapability(uint8_t id, uint8_t *at) { if (kitCfg && kitCfg(0, 0x10ec) != 0x10ec) return 0; for (uint8_t o = cfg[0x34]; o; o = cfg[o + 1]) if (cfg[o] == id) { *at = o; return id; } return 0; }
	IODeviceMemory place;                   /* where macOS put it, whatever the card says */
	IODeviceMemory *getDeviceMemoryWithRegister(int r) { return r >= kIOPCIConfigBaseAddress0 ? &place : nullptr; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int) { return new IOMemoryMap; }
	IOReturn configureInterrupts(int, int, int) { return 0; }
	IOReturn getInterruptType(int i, int *t) { if (i) return kIOReturnNoResources; *t = kIOInterruptTypePCIMessaged | kIOInterruptTypePCIMessagedX; return 0; }
};
struct IOEventSource : OSObject { bool on = true; void enable() { on = true; } void disable() { on = false; } };
struct IOTimerEventSource : IOEventSource {
	typedef void (*Action)(OSObject *, IOTimerEventSource *); OSObject *owner = nullptr; Action act = nullptr; uint64_t due = 0;
	static IOTimerEventSource *timerEventSource(OSObject *o, Action a) { if (kitRefused()) return nullptr; auto *t = new IOTimerEventSource; t->owner = o; t->act = a; return t; }
	IOReturn setTimeoutMS(UInt32 ms) { due = kitNs + ms * 1000000ull; return 0; }
	void cancelTimeout() { due = 0; }
};
struct IOInterruptEventSource : IOEventSource {
	typedef void (*Action)(OSObject *, IOInterruptEventSource *, int); OSObject *owner = nullptr; Action act = nullptr; void interruptOccurred(void *, void *, int) {}
	static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a, IOService *p = nullptr, int = 0)
	{
		if (auto *pci = dynamic_cast<IOPCIDevice *>(p)) { if (kitOnMsi) kitOnMsi(); pci->cfg[kIOPCIConfigCommand] |= 4; }      /* as macOS 27.3 */
	        auto *t = new IOInterruptEventSource; t->owner = o; t->act = a; return t; }
};
struct IOWorkLoop : OSObject {
	int gate = 0;
	typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *);
	static IOWorkLoop *workLoop() { return kitRefused() ? nullptr : new IOWorkLoop; }
	IOReturn addEventSource(IOEventSource *) { return 0; } IOReturn removeEventSource(IOEventSource *s) { if (kitOnRemove) kitOnRemove(s); return 0; }
	bool inGate() { return gate > 0; } bool onThread() { return gate > 0; }
	void closeGate() { kitMayBlock("closeGate"); gate++; } void openGate() { gate--; }
	IOReturn runAction(Action a, OSObject *o, void *b = 0, void *c = 0, void *d = 0, void *e = 0) { closeGate(); IOReturn r = a(o, b, c, d, e); openGate(); return r; }
};
