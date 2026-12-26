// SPDX-License-Identifier: MIT
// The few pieces of IOKit that AnathemaUSB2.cpp uses, for host tests. IODMACommand keeps to xnu-12377 iokit/Kernel/IODMACommand.cpp.
#pragma once
#include <assert.h>
#include <atomic>
#include <mutex>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <string>
#include <vector>

typedef uint64_t mach_vm_size_t, mach_vm_address_t, addr64_t, IOByteCount;
typedef unsigned long long UInt64;
typedef uintptr_t vm_size_t, vm_offset_t;
typedef uint32_t IOOptionBits, UInt32;
typedef int32_t IOReturn, kern_return_t;
typedef int task_t;
typedef uint32_t IODirection;
struct kmod_info_t;
class IOMapper;
enum { KERN_SUCCESS = 0, KERN_FAILURE = 5, KERN_RESOURCE_SHORTAGE = 6 };
#define kIOReturnSuccess 0
#define kIOReturnNoResources ((IOReturn)0xe00002be)
#define kIOReturnNotReady ((IOReturn)0xe00002d8)
#define PAGE_SIZE 4096
#define PAGE_MASK 4095
enum { kIODirectionIn = 1, kIODirectionOut = 2, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMemoryMapperNone = 0x800 };
static const task_t kernel_task = 1;

// ---- what the test sets and reads
static std::atomic<int> gNoMemory, gHighMemory, gAllocs, gLive;
static std::atomic<uint64_t> gLargest{~0ULL};     // the largest piece in a row that is left
static std::vector<std::string> gLog;
static std::mutex gLogLock;
static thread_local int tLocks;          // locks this thread holds: an allocation may wait, so none is allowed then
static inline void IOLog(const char *f, ...)
{
	char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
	std::lock_guard<std::mutex> g(gLogLock); gLog.push_back(b);
}

struct IOLock { std::mutex m; };
static inline IOLock *IOLockAlloc() { static IOLock l; return &l; }
static inline void IOLockLock(IOLock *l) { l->m.lock(); tLocks++; }
static inline void IOLockUnlock(IOLock *l) { tLocks--; l->m.unlock(); }

class OSObject {
	std::atomic<int> refs{1};
public:
	virtual ~OSObject() {}
	void retain() { refs++; }
	void release() { if (--refs == 0) delete this; }
	int getRetainCount() const { return refs; }
};
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = NULL; } while (0)
#define OSDynamicCast(t, o) dynamic_cast<t *>(o)

class IOMemoryDescriptor : public OSObject {
public:
	uint64_t len = 0, pa = 0;
	uint64_t getLength() const { return len; }
	virtual addr64_t getPhysicalSegment(uint64_t o, IOByteCount *seg, IOOptionBits = 0) { if (o >= len) { *seg = 0; return 0; } *seg = len - o; return pa + o; }
};
class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
	char *bytes = NULL; uint64_t cap = 0;
public:
	IOBufferMemoryDescriptor() { gLive++; }
	~IOBufferMemoryDescriptor() { free(bytes); gLive--; }
	bool initWithPhysicalMask(task_t, IOOptionBits, mach_vm_size_t n, mach_vm_address_t, mach_vm_address_t)
	{
		assert(tLocks == 0 && "allocation with a lock held");
		static std::atomic<uint64_t> next{1 << 20};
		gAllocs++;
		if (gNoMemory || n > gLargest) return false;
		assert(posix_memalign((void **)&bytes, PAGE_SIZE, n) == 0); memset(bytes, 0xa5, n);
		cap = len = n; pa = gHighMemory ? (5ULL << 32) : next.fetch_add(n) % (3ULL << 30); return true;
	}
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t t, IOOptionBits o, mach_vm_size_t n, mach_vm_address_t mask)
	{
		assert(n >= 2 * PAGE_SIZE && (o & kIOMemoryPhysicallyContiguous) && mask < (1ULL << 32));
		IOBufferMemoryDescriptor *m = new IOBufferMemoryDescriptor;
		if (!m->initWithPhysicalMask(t, o, n, 1, mask)) { m->release(); return NULL; }
		return m;
	}
	void setLength(uint64_t n) { assert(n <= cap); len = n; }
	uint64_t getCapacity() const { return cap; }
	void setDirection(IODirection) {}
	void *getBytesNoCopy() { return bytes; }
};
struct OSMetaClass { static OSObject *allocClassWithName(const char *n) { assert(!strcmp(n, "AppleUSBHostDMABufferMemoryDescriptor")); return new IOBufferMemoryDescriptor; } };

class IODMACommand;
static IOBufferMemoryDescriptor *makeCopy(IODMACommand *c, IODirection d, UInt64 n);
class IODMACommand : public OSObject {
public:
	enum { kForceDoubleBuffer = 0x01000000, kIterateOnly = 1 };
	struct SegmentOptions { uint8_t fStructSize, fNumAddressBits; uint64_t fMaxSegmentSize, fMaxTransferSize; uint32_t fAlignment, fAlignmentLength, fAlignmentInternalSegments; };
	typedef int SegmentFunction;
	uint64_t fMaxSegmentSize = 0, fMaxTransferSize = 0; uint32_t fAlignMask = 0, fAlignMaskLength = 0, fAlignMaskInternalSegments = 0, fMappingOptions = 0; SegmentFunction fOutSeg = 0;
	int bits = 32, prepared = 0; bool doubleBuffer = false, checkAddressing = false;
	IOMemoryDescriptor *mem = NULL; IOBufferMemoryDescriptor *copy = NULL; uint64_t off = 0, n = 0;
	const IOMemoryDescriptor *getMemoryDescriptor() const { return mem; }
	const IOMemoryDescriptor *getIOMemoryDescriptor() const { return copy ? copy : mem; }
	IOReturn setMemoryDescriptor(const IOMemoryDescriptor *m, bool) { mem = const_cast<IOMemoryDescriptor *>(m); mem->retain(); doubleBuffer = false; checkAddressing = bits && bits < 64; return 0; }
	IOReturn clearMemoryDescriptor(bool) { assert(!prepared); if (mem) mem->release(); mem = NULL; return 0; }
	IOReturn prepare(UInt64 o, UInt64 l, bool = true, bool = true)
	{
		if (!mem) return kIOReturnNotReady;
		if (prepared) { prepared++; return 0; }
		off = o; n = l ? l : mem->getLength() - o;
		if (doubleBuffer && (checkAddressing || forced)) { copy = makeCopy(this, kIODirectionInOut, n); if (!copy) return kIOReturnNoResources; }
		prepared = 1; return 0;
	}
	bool forced = false;     // a command with an address limit; one without never looks at the pages
	IOReturn complete(bool = true, bool = true)
	{
		if (!prepared) return kIOReturnNotReady;
		if (--prepared == 0) OSSafeReleaseNULL(copy);
		return 0;
	}
	IOReturn prepareWithSpecification(SegmentFunction, const SegmentOptions *o, uint32_t, IOMapper *, UInt64 a, UInt64 b, bool, bool) { if (prepared) return kIOReturnNotReady; bits = o->fNumAddressBits; return prepare(a, b, false, false); }
	IOReturn synchronize(IOOptionBits o);
};
#include "../../shared/anx_off.h"
static const char *gBootArg = "";
static bool anxOff(const char *name) { return anxOffIn(gBootArg, name); }
