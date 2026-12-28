// As much of IOKit as hw_amd.cpp touches, for its host tests. The chip comes before this: REGS, WIN, regs[], mem.data() (the card's memory), ns and
// tick (the clock), pass(us) (time goes on)
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wformat"
#ifdef __clang__
#pragma clang diagnostic ignored "-Wmismatched-tags"
#endif
static int bad;
#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); bad++; } } while (0)

typedef int IOReturn;
typedef uint64_t IOPhysicalAddress;
typedef int task_t;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported = 1, kIOReturnNotReady = 2, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigBaseAddress5 = 0x24, kIOMapWriteCombineCache = 2, kIODirectionOut = 2, kIODirectionInOut = 3 };
static const task_t TASK_NULL = 0;
static const uint64_t page_size = 4096;
static std::string logged;
static void IOLog(const char *f, ...) { char b[400]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); logged += b; }
#define IONewZero(T, n) ((T *)calloc(n, sizeof(T)))
#define IODelete(p, T, n) free(p)
#define IOMalloc(n) malloc(n)
#define IOFree(p, n) free(p)
#define round_page(x) (((x) + 4095) & ~(uint64_t)4095)
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
struct IOLock { bool held; };
static IOLock *IOLockAlloc() { return (IOLock *)calloc(1, sizeof(IOLock)); }
static void IOLockFree(IOLock *l) { free(l); }
static void IOLockLock(IOLock *l) { CHECK(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { CHECK(l->held); l->held = false; }

static void IODelay(unsigned us) { pass(us); }
static void IOSleep(unsigned m) { pass(m * 1000); }
static uint64_t mach_absolute_time() { pass(tick); return ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *o) { *o = t; }

struct OSObject { int refs = 1; virtual ~OSObject() {} virtual OSObject *metaCast(const char *) { return nullptr; } void retain() { refs++; } void release() { if (!--refs) delete this; } };
struct OSData : OSObject { std::vector<uint8_t> b; unsigned getLength() { return (unsigned)b.size(); } const void *getBytesNoCopy() { return b.data(); } };
#define OSDynamicCast(T, x) dynamic_cast<T *>(x)
static int maps;
struct IOMemoryMap : OSObject { void *p; uint64_t n; IOMemoryMap(void *a, uint64_t l) : p(a), n(l) { maps++; } ~IOMemoryMap() { maps--; } uint64_t getVirtualAddress() { return (uint64_t)p; } uint64_t getLength() { return n; } };
struct IOMemoryDescriptor : OSObject {
	uint8_t *p = nullptr; uint64_t n = 0; int wired = 0;
	int prepare(int) { wired++; return 0; }
	void complete(int) { wired--; }
	uint64_t getLength() { return n; }
	uint64_t readBytes(uint64_t at, void *to, uint64_t c) { if (at + c > n) return 0; memcpy(to, p + at, c); return c; }
	IOMemoryMap *map(int) { return new IOMemoryMap(p, n); }
	static IOMemoryDescriptor *withAddressRange(uint64_t at, uint64_t len, int, task_t) { CHECK(at >= 0xe0000000 && at - 0xe0000000 + len <= WIN); auto d = new IOMemoryDescriptor; d->p = mem.data() + (at - 0xe0000000); d->n = len; return d; }
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	std::vector<uint8_t> v;
	void *getBytesNoCopy() { return p; }
	static IOBufferMemoryDescriptor *withOptions(int, uint64_t len, uint64_t) { auto d = new IOBufferMemoryDescriptor; d->v.assign(len, 0xa5); d->p = d->v.data(); d->n = len; return d; }
};
struct OSSymbol : OSObject { std::string s; static const OSSymbol *withCString(const char *c) { auto o = new OSSymbol; o->s = c; return o; } void release() const { delete this; } };
struct IOService : OSObject {
	virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
};
struct OSIterator : OSObject { std::vector<OSObject *> v; size_t i = 0; OSObject *getNextObject() { return i < v.size() ? v[i++] : nullptr; } };
struct IODeviceMemory { uint64_t getPhysicalAddress() { return 0xe0000000; } uint64_t getLength() { return WIN; } };
struct IOPCIDevice {
	IODeviceMemory m; OSData *screens = nullptr; IOService *radeon = nullptr; std::string flips;
	OSIterator *getClientIterator() { static IOService other; auto i = new OSIterator; i->v = {&other}; if (radeon) i->v.push_back(radeon); return i; }
	bool setProperty(const char *k, const char *v) { CHECK(!strcmp(k, "AnathemaRadeonFlips")); flips = v; return true; }
	IODeviceMemory *getDeviceMemoryWithRegister(int r) { CHECK(r == 0x10); return &m; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int r) { CHECK(r == 0x24); return new IOMemoryMap(regs, REGS); }
	OSObject *getProperty(const char *k) { CHECK(!strcmp(k, "AnathemaRadeonScreens")); return screens; }
};
