// Just enough of IOKit to run colour_screen.cpp in a host program (colour_screen_test.cpp), with xnu's rules for exchanging
// the memory behind mappings (IOMemoryDescriptor.cpp of the published source): who breaks one hangs or loses drawing.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <set>
#include <memory>
#include <vector>

typedef int IOReturn; typedef uint32_t IOOptionBits; typedef uint64_t IOByteCount, IOVirtualAddress, addr64_t; typedef int task_t, vm_map_t, IODirection;
enum { kIOReturnSuccess = 0, kIOReturnError = 0x2bc, kIOReturnNoMemory = 0x2bd, kIOReturnBadArgument = 0x2c2, kIOReturnUnsupported = 0x2c7 };
enum { kernel_task = 0, kIODirectionNone = 0, kIODirectionInOut = 3, kIOMemoryTypePhysical64 = 0x50, kIOMemoryMapperNone = 0x800,
       kIOMemoryPageable = 0x400, kIOMemoryKernelUserShared = 0x10000, kIOMapAnywhere = 1, kIOMapUnique = 0x4000000, kIOMapWriteCombineCache = 0x400, page_size = 4096 };
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, s)
#define OSTypeAlloc(T) (kit::may() ? new T() : nullptr)
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)
namespace kit {
extern uint64_t now; extern int failAt, live; extern bool keep; extern int refuse; extern unsigned lines; extern void (*drawing)();   // drawing: somebody draws just before the block
[[noreturn]] void broke(const char *what);
inline bool may() { if (failAt < 0) return false; if (failAt > 0 && !--failAt) { if (keep) failAt = -1; return false; } return true; }
}
static inline void *kitAlloc(size_t n) { if (!kit::may()) return nullptr; kit::live++; return aligned_alloc(64, (n + 63) & ~63ul); }
static inline void kitFree(void *p) { kit::live--; free(p); }
#define IONew(T, n) ((T *)kitAlloc(sizeof(T) * (n)))
#define IODelete(p, T, n) kitFree(p)
#define IOMallocAligned(n, a) kitAlloc(n)
#define IOFreeAligned(p, n) kitFree(p)
#define IOLog(...) (kit::lines++, getenv("V") ? (void)printf(__VA_ARGS__) : (void)0)
static inline uint64_t mach_absolute_time() { return kit::now += 100; }
static inline void absolutetime_to_nanoseconds(uint64_t a, uint64_t *ns) { *ns = a; }
struct IOLock { bool held; };
static inline IOLock *IOLockAlloc() { IOLock *l = IONew(IOLock, 1); if (l) l->held = false; return l; }
static inline void IOLockFree(IOLock *l) { kitFree(l); }
static inline void IOLockLock(IOLock *l) { if (l->held) kit::broke("took a lock it holds"); l->held = true; }
static inline void IOLockUnlock(IOLock *l) { l->held = false; }

struct OSObject {
	int refs = 1;
	OSObject() { kit::live++; } virtual ~OSObject() { kit::live--; }
	virtual bool init() { return true; } virtual void free() { delete this; }
	void retain() { refs++; } void release() { if (!--refs) free(); }
};
struct IOService : OSObject { bool shown = false; void setProperty(const char *, bool v) { shown = v; } };

enum { PAGE_MASK = 15 };                    // the test vector is not page aligned; malloc gives 16
typedef uint64_t IOPhysicalAddress, IOPhysicalLength;
typedef std::shared_ptr<std::vector<uint8_t>> Mem;
struct Obj { Mem mem; bool card, blocked = false; uint64_t size = 0; };      // a VM object: an exchange swaps what is in two of them, if they are equally long
typedef std::shared_ptr<Obj> ObjRef;
struct IOMemoryMap;
struct IOMemoryDescriptor : OSObject {
	IOOptionBits _flags = 0; IOByteCount _length = 0;
	ObjRef obj; std::set<IOMemoryMap *> maps; bool flagged = false;
	virtual Mem phys() { return nullptr; }     // a card's memory: always the card, whatever object the entry names now
	uint64_t getLength() { return _length; }
	virtual addr64_t getPhysicalSegment(IOByteCount, IOByteCount *n, IOOptionBits = 0) { if (n) *n = _length; return (addr64_t)(phys() ? phys() : obj->mem)->data(); }
	virtual IOReturn prepare(IODirection = 0) { return 0; } virtual IOReturn complete(IODirection = 0) { return 0; }
	virtual IOReturn doMap(vm_map_t, IOVirtualAddress *, IOOptionBits, IOByteCount, IOByteCount) { return 0; }
	virtual IOReturn doUnmap(vm_map_t, IOVirtualAddress, IOByteCount) { return 0; }
	virtual IOMemoryMap *makeMapping(IOMemoryDescriptor *, task_t, IOVirtualAddress, IOOptionBits, IOByteCount, IOByteCount);
	IOMemoryMap *createMappingInTask(task_t t, IOVirtualAddress a, IOOptionBits o) { return makeMapping(this, t, a, o, 0, _length); }
	IOReturn redirect(void *safe, bool yes);
	void writeBytes(IOByteCount, const void *, IOByteCount) { kit::broke("writeBytes of memory that is not wired: xnu panics"); }
};
struct IODeviceMemory : IOMemoryDescriptor {
	Mem vram; Mem phys() override { return vram; }
	static std::vector<Mem> cards;             // so that a physical address finds its memory
	static IODeviceMemory *withRange(addr64_t at, uint64_t n)
	{
		if (!kit::may()) return nullptr;
		for (Mem &m : cards) if ((addr64_t)m->data() == at) { auto *d = new IODeviceMemory; d->_length = n; d->vram = m; d->obj = std::make_shared<Obj>(Obj{m, true, false, n}); return d; }
		kit::broke("no card at this address"); return nullptr;
	}
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	void *getBytesNoCopy() { return obj->mem->data(); }
	static IOBufferMemoryDescriptor *inTaskWithOptions(task_t, IOOptionBits, size_t n, size_t)
	{
		if (!kit::may()) return nullptr;
		auto *b = new IOBufferMemoryDescriptor; b->_length = n; b->obj = std::make_shared<Obj>(Obj{std::make_shared<std::vector<uint8_t>>(n), false, false, n}); return b;
	}
};
struct IOMemoryMap : OSObject {
	IOMemoryDescriptor *of; ObjRef obj; task_t task; bool inTable = false, holds = false;
	static std::set<IOMemoryMap *> all;
	IOMemoryMap() { all.insert(this); } ~IOMemoryMap() { all.erase(this); }
	IOMemoryDescriptor *getMemoryDescriptor() { return of; }
	uint8_t *touch() { if (!inTable && obj->blocked) kit::broke("waits for its own block: macOS hangs"); inTable = true; return obj->mem->data(); }
	uint64_t getVirtualAddress() { return (uint64_t)touch(); }
	IOReturn redirect(IOMemoryDescriptor *to, IOOptionBits, uint64_t)
	{
		if (!to) { if (kit::drawing) kit::drawing(); obj->blocked = holds = true; inTable = false; if (!obj->card) for (IOMemoryMap *m : all) if (m->obj == obj) m->inTable = false; return 0; }
		if (!obj->blocked || to == of || to->_length != of->_length) kit::broke("an exchange xnu does not do");
		obj->blocked = holds = false;
		if (kit::refuse == 2) { release(); return kIOReturnError; }        // doMap failed: makeMapping lets go of the mapping
		if (to->phys()) {                                                // a card's memory: xnu makes a descriptor of its own
			auto *d = new IOMemoryDescriptor; d->_length = to->_length; d->obj = std::make_shared<Obj>(Obj{to->phys(), true, false, to->_length}); to = d;
		} else to->retain();
		for (IOMemoryMap *m : all) if (m != this && m->inTable && m->obj == obj && obj->card) kit::broke("a mapping still goes to the card");
		std::swap(of->obj, to->obj);                                        // the descriptors swap their entries in any case
		if (kit::refuse != 1 && obj->size == of->obj->size) { std::swap(obj->mem, of->obj->mem); std::swap(obj->card, of->obj->card); }   // the objects their contents
		for (IOMemoryMap *m : all) if (m->obj == obj) m->inTable = false;
		of->maps.erase(this); of->release(); of = to; of->maps.insert(this);
		return 0;
	}
	void free() override { of->maps.erase(this); of->release(); OSObject::free(); }
};
inline IOMemoryMap *IOMemoryDescriptor::makeMapping(IOMemoryDescriptor *, task_t t, IOVirtualAddress, IOOptionBits o, IOByteCount, IOByteCount)
{
	if (!kit::may()) return nullptr;
	auto *m = new IOMemoryMap; m->of = this; retain(); m->task = t;
	if (o & kIOMapUnique) m->obj = std::make_shared<Obj>(Obj{phys() ? phys() : obj->mem, true, false, _length}); else { m->obj = obj; maps.insert(m); }
	return m;
}
inline IOReturn IOMemoryDescriptor::redirect(void *, bool yes)
{
	flagged = yes;
	for (IOMemoryMap *m : maps) { m->inTable = false; if (!yes && m->task == kernel_task) m->touch(); }   // populateDevicePager
	return 0;
}
struct IOTimerEventSource : OSObject {
	typedef void (*Fn)(OSObject *, IOTimerEventSource *);
	OSObject *me; Fn fn; uint64_t at = 0;
	static IOTimerEventSource *timerEventSource(OSObject *o, Fn f) { if (!kit::may()) return nullptr; auto *t = new IOTimerEventSource; t->me = o; t->fn = f; return t; }
	void setTimeoutUS(uint32_t us) { at = kit::now + us * 1000ull; } void cancelTimeout() { at = 0; }
};
struct IOWorkLoop : OSObject {
	typedef IOReturn (*Act)(OSObject *, void *, void *, void *, void *);
	static IOWorkLoop *workLoop() { return kit::may() ? new IOWorkLoop : nullptr; }
	IOReturn addEventSource(IOTimerEventSource *) { return kit::may() ? 0 : kIOReturnNoMemory; } void removeEventSource(IOTimerEventSource *) {}
	IOReturn runAction(Act f, OSObject *o, void *a = nullptr, void *b = nullptr, void *c = nullptr, void *d = nullptr) { return f(o, a, b, c, d); }
};
#define OSSynchronizeIO() __sync_synchronize()
