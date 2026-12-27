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
struct IOMemoryMap;
namespace kit {
extern void (*sync)(); extern uint64_t now, slow; extern int failAt, live; extern bool keep; extern int refuse; extern unsigned lines; extern int task; extern int bootArg; extern void (*drawing)(); extern ::IOMemoryMap *fault; extern bool soon;   // fault: a page fault on it is past the block and not done; soon: it is done when the flag goes, else in the exchange; drawing: somebody draws just before the block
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
static inline uint64_t mach_absolute_time() { return kit::now += 100 + kit::slow; }
enum { kSecondScale = 1000000000 };
static inline void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *at) { *at = kit::now + (uint64_t)n * scale; }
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
	int getRetainCount() { return refs; }
	void retain() { refs++; } void release() { if (!--refs) free(); }
};
struct IOService : OSObject { bool shown = false; void setProperty(const char *, bool v) { shown = v; } };

static inline bool PE_parse_boot_argn(const char *, void *to, int n) { if (kit::bootArg < 0) return false; memcpy(to, &kit::bootArg, n); return true; }
static inline task_t current_task() { return kit::task; }
enum { PAGE_MASK = 15 };                    // the test vector is not page aligned; malloc gives 16
typedef uint64_t IOPhysicalAddress, IOPhysicalLength;
typedef std::shared_ptr<std::vector<uint8_t>> Mem;
struct Obj { Mem mem; bool card, blocked = false; uint64_t size = 0; std::weak_ptr<int> pager{}; };      // a VM object: an exchange swaps what is in two of them, if they are equally long
typedef std::shared_ptr<Obj> ObjRef;
struct IOMemoryMap;
struct IOMemoryDescriptor : OSObject {
	IOOptionBits _flags = 0; IOByteCount _length = 0;
	ObjRef obj; std::set<IOMemoryMap *> maps; 
	std::shared_ptr<int> pager = std::make_shared<int>(0);     // a card's memory is faulted in through the descriptor it was made for; 1: its flag stands, a fault sleeps on it
	ObjRef made;                               // the object the pager was made with: xnu destroys that one when the descriptor goes, exchanged or not
	void free() override { if (made && made->pager.lock() != pager) kit::broke("a pager goes whose object was exchanged: xnu destroys another's memory"); OSObject::free(); }
	static IOMemoryDescriptor *withAddressRange(IOVirtualAddress at, uint64_t n, IOOptionBits, task_t);
	virtual Mem phys() { return nullptr; }     // a card's memory: always the card, whatever object the entry names now
	uint64_t getLength() { return _length; }
	virtual addr64_t getPhysicalSegment(IOByteCount, IOByteCount *n, IOOptionBits = 0) { if (n) *n = _length; return (addr64_t)(phys() ? phys() : obj->mem)->data(); }
	virtual IOReturn prepare(IODirection = 0) { return 0; } virtual IOReturn complete(IODirection = 0) { return 0; }
	virtual IOReturn doMap(vm_map_t, IOVirtualAddress *, IOOptionBits, IOByteCount, IOByteCount) { return 0; }
	virtual IOReturn doUnmap(vm_map_t, IOVirtualAddress, IOByteCount) { return 0; }
	virtual IOMemoryMap *makeMapping(IOMemoryDescriptor *, task_t, IOVirtualAddress, IOOptionBits, IOByteCount, IOByteCount);
	IOMemoryMap *createMappingInTask(task_t t, IOVirtualAddress a, IOOptionBits o) { return makeMapping(this, t, a, o, 0, _length); }
	IOReturn redirect(void *safe, bool yes); IOReturn redirect(task_t safe, bool yes);
	void writeBytes(IOByteCount, const void *, IOByteCount) { kit::broke("writeBytes of memory that is not wired: xnu panics"); }
};
struct IODeviceMemory : IOMemoryDescriptor {
	Mem vram; Mem phys() override { return vram; }
	addr64_t phase = 0; addr64_t getPhysicalSegment(IOByteCount o, IOByteCount *n, IOOptionBits f = 0) override { return IOMemoryDescriptor::getPhysicalSegment(o, n, f) - phase; }
	static std::vector<Mem> cards;             // so that a physical address finds its memory
	static IODeviceMemory *withRange(addr64_t at, uint64_t n)
	{
		if (!kit::may()) return nullptr;
		for (Mem &m : cards) if ((addr64_t)m->data() == at) { auto *d = new IODeviceMemory; d->_length = n; d->vram = m; d->obj = std::make_shared<Obj>(Obj{m, true, false, n, d->pager}); d->made = d->obj; return d; }
		kit::broke("no card at this address"); return nullptr;
	}
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	IOMemoryMap *own = nullptr;                // its mapping in the kernel: found again by createMappingInTask (seen in 27.3), and it stays with the object it was made for
	inline void *getBytesNoCopy(); inline void free() override;
	inline void map();
	static IOBufferMemoryDescriptor *inTaskWithOptions(task_t, IOOptionBits, size_t n, size_t)
	{
		if (!kit::may()) return nullptr;
		auto *b = new IOBufferMemoryDescriptor; b->_length = n; b->obj = std::make_shared<Obj>(Obj{std::make_shared<std::vector<uint8_t>>(n), false, false, n}); b->map(); return b;
	}
};
struct IOMemoryMap : OSObject {
	IOMemoryDescriptor *of; ObjRef obj; task_t task; bool inTable = false, holds = false, old = false, late = false; std::shared_ptr<int> pager; int nr = ++made; static int made; IOOptionBits how = 0;
	static std::set<IOMemoryMap *> all;
	IOMemoryMap() { all.insert(this); } ~IOMemoryMap() { all.erase(this); if (last == this) last = nullptr; }
	IOMemoryDescriptor *getMemoryDescriptor() { return of; }
	uint64_t getLength() { return of->_length; }
	static IOMemoryMap *last; uint8_t *touch() { last = this; if (inTable && old) kit::broke("draws into the memory that was exchanged"); if (!inTable && obj->card && !obj->pager.expired() && *obj->pager.lock()) kit::broke("a page fault sleeps on the flag and holds the object, the exchange waits for it: nobody can draw any more"); if (!inTable && obj->blocked) kit::broke("waits for its own block: macOS hangs"); if (!inTable && obj->card && obj->pager.expired()) kit::broke("the card's memory lost its pager"); inTable = true; old = false; return obj->mem->data(); }
	uint64_t getVirtualAddress() { return (uint64_t)touch(); }
	IOReturn redirect(IOMemoryDescriptor *to, IOOptionBits, uint64_t)
	{
		if (!to) { if (kit::drawing) kit::drawing(); obj->blocked = holds = true; if (of->phys()) inTable = false; if (!obj->card) for (IOMemoryMap *m : all) if (m->obj == obj) m->inTable = false; return 0; }
		if (!obj->blocked || to == of || to->_length != of->_length) kit::broke("an exchange xnu does not do");
		obj->blocked = holds = false;
		if (kit::refuse == 2) { release(); return kIOReturnError; }        // doMap failed: makeMapping lets go of the mapping
		// seen in macOS 27.3: for a physical range xnu makes a descriptor with a pager and faults it in here; that fails, and
		// letting go of the descriptor waits for the request this thread still holds
		if (to->phys()) kit::broke("exchanged for a physical range: waits for itself, macOS hangs");
		to->retain();
		for (IOMemoryMap *m : all) if (m->inTable && m->obj == obj && obj->card) kit::broke("a mapping still goes to the card");
		if (IOMemoryMap *f = kit::fault) {                                  // the exchange waits for the page fault, which enters the old memory
			if (f->obj == obj && obj->card && *obj->pager.lock()) kit::broke("a page fault sleeps on the flag, the exchange waits for it: nobody can draw any more");
			kit::fault = nullptr; f->late = f->obj == obj;
		}
		std::swap(of->obj, to->obj);                                        // the descriptors swap their entries in any case
		if (kit::refuse != 1 && obj->size == of->obj->size) { std::swap(obj->mem, of->obj->mem); std::swap(obj->card, of->obj->card); std::swap(obj->pager, of->obj->pager); }   // the objects their contents
		for (IOMemoryMap *m : all) if (m->obj == obj) m->inTable = m->old = m->late, m->late = false;
		of->maps.erase(this); of->release(); of = to; of->maps.insert(this);
		return 0;
	}
	void free() override { of->maps.erase(this); of->release(); OSObject::free(); }
};
inline IOMemoryMap *IOMemoryDescriptor::makeMapping(IOMemoryDescriptor *, task_t t, IOVirtualAddress, IOOptionBits o, IOByteCount, IOByteCount)
{
	if (!kit::may()) return nullptr;
	if (!(o & kIOMapUnique)) for (IOMemoryMap *m : maps) if (m->task == t && !((m->how ^ o) & kIOMapWriteCombineCache)) { m->retain(); return m; }     // copyCompatible
	auto *m = new IOMemoryMap; m->task = t; m->how = o;
	if ((o & kIOMapUnique) && phys()) { m->of = new IOMemoryDescriptor; m->of->_length = _length; } else { m->of = this; retain(); }
	if ((o & kIOMapUnique) && phys()) { m->pager = m->of->pager; m->of->obj = m->obj = std::make_shared<Obj>(Obj{phys() ? phys() : obj->mem, true, false, _length, m->pager}); m->of->made = m->obj; } else { m->obj = obj; maps.insert(m); }
	return m;
}
inline void IOBufferMemoryDescriptor::map() { own = new IOMemoryMap; own->of = this; own->obj = obj; own->task = kernel_task; maps.insert(own); }
inline void *IOBufferMemoryDescriptor::getBytesNoCopy() { return own->touch(); }
inline void IOBufferMemoryDescriptor::free() { retain(); retain(); own->release(); IOMemoryDescriptor::free(); }     // the second: what its mapping holds and gives back
// memory that is mapped in the kernel: the object behind that mapping
inline IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(IOVirtualAddress at, uint64_t n, IOOptionBits, task_t)
{
	if (!kit::may()) return nullptr;
	IOMemoryMap *m = IOMemoryMap::last;        // mappings of one card share their address here: the one asked last is meant
	if (m && IOMemoryMap::all.count(m) && (uint64_t)m->obj->mem->data() == at) { auto *d = new IOMemoryDescriptor; d->_length = n; d->obj = m->obj; return d; }
	kit::broke("nothing is mapped at this address"); return nullptr;
}
inline IOReturn IOMemoryDescriptor::redirect(void *, bool yes)
{
	*pager = yes;
	for (IOMemoryMap *m : maps) { m->inTable = m->old = false; if (!yes && phys() && m->task == kernel_task) m->touch(); }   // populateDevicePager
	return 0;
}
inline IOReturn IOMemoryDescriptor::redirect(task_t safe, bool yes)        // the task's own mappings stay, and nothing is faulted in
{
	*pager = yes;
	for (IOMemoryMap *m : maps) if (m->task != safe) m->inTable = m->old = false;
	if (IOMemoryMap *f = kit::fault; f && !yes && kit::soon && f->obj->pager.lock() == pager) { f->inTable = true; kit::fault = nullptr; }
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
#define OSSynchronizeIO() (kit::sync ? kit::sync() : __sync_synchronize())
