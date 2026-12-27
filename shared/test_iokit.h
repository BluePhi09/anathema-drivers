/* A made-up IOKit, as much of it as our input drivers use: their host tests compile the driver itself on it and play
 * the hardware below (AnathemaPS2/test_driver.cpp, AnathemaI2CHID/test_driver.cpp). Objects and locks are counted, waiting
 * passes no time but is added up, timers fire when the test says so. */
#pragma once
#pragma clang diagnostic ignored "-Wunused-function"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// ---------------------------------------------------------------- IOKit, as much as the driver uses
typedef int IOReturn; typedef uint32_t IOOptionBits, IOItemCount, UInt32; typedef uint8_t UInt8; typedef int IOHIDReportType;
enum { kIOReturnSuccess = 0, kIOReturnNoMemory = 1, kIOReturnIOError, kIOReturnBadArgument, kIOReturnUnsupported, kIOReturnNotResponding, kIOReturnNotAttached };
enum { kIODirectionIn = 1, kIODirectionOut, kIODirectionInOut, kIOMapInhibitCache, kIOHIDReportTypeInput = 0, kIOHIDReportTypeOutput = 1, kIOHIDReportTypeFeature = 2 };
enum { IOPMAckImplied = 0, kIOPMPowerStateVersion1 = 1, kIOPMDeviceUsable = 0x8000, kIOPMPowerOn = 2, kIOServiceRegisteredState = 2 };
enum { kHIDPage_GenericDesktop = 1, kHIDUsage_GD_Mouse = 2, kIOPCICapabilityIDPowerManagement = 1, kPCIPMCSPowerStateD0 = 0,
       kIOPCIConfigBaseAddress0 = 0x10, kIORegistryIterateRecursively = 1 };
#define strlcpy my_strlcpy
#define strlcat my_strlcat
static size_t my_strlcpy(char *d, const char *s, size_t n) { return (size_t)snprintf(d, n, "%s", s); }
static size_t my_strlcat(char *d, const char *s, size_t n) { const size_t l = strlen(d); return l + (size_t)snprintf(d + l, n - l, "%s", s); }

static std::atomic<int> objects;
static std::atomic<int> failAt, asked;                  // the failAt-th thing the driver asks for is not there (0: all are)
static bool failOn;                                     // and nothing after it either: memory stays short
static void (*onRefusal)();             // to see who asked
static bool refused() {
    const int n = ++asked; const bool no = n == failAt || (failOn && failAt && n > failAt);
    if (no && onRefusal) onRefusal();
    return no;
}
struct OSObject {
    mutable std::atomic<int> refs;
    void *operator new(size_t n) { return calloc(1, n); }      // the kernel's is cleared too
    void operator delete(void *p) { ::free(p); }
    OSObject() : refs(1) { objects++; }
    virtual ~OSObject() { objects--; }
    virtual void free() { delete this; }
    void retain() const { refs++; }
    void release() const { if (!--refs) const_cast<OSObject *>(this)->free(); }
    virtual const char *kind() const { return ""; }
    OSObject *metaCast(const char *name) { return !strcmp(name, kind()) ? this : nullptr; }
};
#define OSDynamicCast(T, o) dynamic_cast<T *>((OSObject *)(o))
#define OSSafeReleaseNULL(o) do { if (o) (o)->release(); (o) = nullptr; } while (0)
#define OSTypeAlloc(T) (refused() ? nullptr : new T)
#define OSDeclareDefaultStructors(T)
#define OSDefineMetaClassAndStructors(T, S)
struct OSString : OSObject { std::string s; static OSString *withCString(const char *c) { if (refused()) return nullptr; auto *o = new OSString; o->s = c; return o; } const char *getCStringNoCopy() const { return s.c_str(); } unsigned getLength() const { return (unsigned)s.size(); } bool isEqualTo(const char *c) const { return s == c; } };
struct OSSymbol : OSString { static OSSymbol *withCString(const char *c) { if (refused()) return nullptr; auto *o = new OSSymbol; o->s = c; return o; } };
struct OSNumber : OSObject { uint64_t v; static OSNumber *withNumber(uint64_t n, unsigned) { if (refused()) return nullptr; auto *o = new OSNumber; o->v = n; return o; } uint32_t unsigned32BitValue() const { return (uint32_t)v; } uint64_t unsigned64BitValue() const { return v; } };
struct OSData : OSObject { std::vector<uint8_t> b; static OSData *withBytes(const void *p, size_t n) { if (refused()) return nullptr; auto *o = new OSData; o->b.assign((const uint8_t *)p, (const uint8_t *)p + n); return o; } const void *getBytesNoCopy() const { return b.data(); } unsigned getLength() const { return (unsigned)b.size(); }
    static OSData *withCapacity(unsigned) { return refused() ? nullptr : new OSData; } bool appendBytes(const void *p, size_t n) { if (refused()) return false; b.insert(b.end(), (const uint8_t *)p, (const uint8_t *)p + n); return true; } };
struct OSArray : OSObject {
    std::vector<OSObject *> a;
    static OSArray *withCapacity(unsigned) { return refused() ? nullptr : new OSArray; }
    static OSArray *withObjects(const OSObject **o, unsigned n) { if (refused()) return nullptr; auto *r = new OSArray; for (unsigned i = 0; i < n; i++) { auto *x = const_cast<OSObject *>(o[i]); x->retain(); r->a.push_back(x); } return r; }
    unsigned getCount() const { return (unsigned)a.size(); }
    bool setObject(const OSObject *o) { if (refused()) return false; o->retain(); a.push_back(const_cast<OSObject *>(o)); return true; }
    OSObject *getObject(unsigned i) const { return i < a.size() ? a[i] : nullptr; }
    void free() override { for (auto *o : a) o->release(); OSObject::free(); }
};
struct OSDictionary : OSObject {};
struct OSSerialize;
struct OSIterator : OSObject { std::vector<OSObject *> a; size_t at; OSObject *getNextObject() { return at < a.size() ? a[at++] : nullptr; } void reset() { at = 0; } };
struct IORegistryPlane {};
struct IORegistryEntry : OSObject {
    std::vector<OSObject *> children;
    std::set<std::string> names;
    static const IORegistryPlane *getPlane(const char *) { static IORegistryPlane p; return &p; }
    static IORegistryEntry *getRegistryRoot() { return nullptr; }
    const char *getName(const IORegistryPlane * = nullptr) const { return "PAD0"; }
    bool compareName(OSString *s, OSString ** = nullptr) const { return names.count(s->s); }
#ifdef TEST_NOMEM                  // a registry that keeps what it is told and can be short of memory
    std::map<std::string, OSObject *> properties;
    static std::map<std::string, IORegistryEntry *> paths;
    static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *) { if (!paths.count(path) || refused()) return nullptr; paths[path]->retain(); return paths[path]; }
    OSIterator *getChildIterator(const IORegistryPlane *) { if (refused()) return nullptr; auto *i = new OSIterator; i->a = children; return i; }
    static std::string keyOf(const char *k) { return k; } static std::string keyOf(const OSString *k) { return k->s; }
    bool put(const std::string &k, OSObject *o) { if (!properties.count(k) && refused()) return false;    /* a new value for a name it has takes no memory */ o->retain(); if (properties.count(k)) properties[k]->release(); properties[k] = o; return true; }
    template <class K> bool setProperty(K k, OSObject *o) { return put(keyOf(k), o); }
    template <class K> bool setProperty(K k, const char *v) { auto *o = OSString::withCString(v); const bool ok = o && put(keyOf(k), o); if (o) o->release(); return ok; }
    template <class K> bool setProperty(K k, bool v) { auto *o = new OSNumber; o->v = v; const bool ok = put(keyOf(k), o); o->release(); return ok; }  // true and false are there already
    template <class K> bool setProperty(K k, unsigned long long v, unsigned bits) { auto *o = OSNumber::withNumber(v, bits); const bool ok = o && put(keyOf(k), o); if (o) o->release(); return ok; }
    template <class K> OSObject *getProperty(K k) const { auto i = properties.find(keyOf(k)); return i == properties.end() ? nullptr : i->second; }
    template <class K> OSObject *copyProperty(K k) const { auto *o = getProperty(k); if (o) o->retain(); return o; }
    template <class K> void removeProperty(K k) { auto i = properties.find(keyOf(k)); if (i != properties.end()) { i->second->release(); properties.erase(i); } }
    void free() override { for (auto &p : properties) p.second->release(); properties.clear(); OSObject::free(); }
#else
    OSIterator *getChildIterator(const IORegistryPlane *) { auto *i = new OSIterator; i->a = children; return i; }
    IORegistryEntry *copyParentEntry(const IORegistryPlane *) { return nullptr; }
    template <class K, class V> void setProperty(K, V) {}
    template <class K> OSObject *getProperty(K) const { return line ? const_cast<IORegistryEntry *>(this) : nullptr; }
#endif
    bool line;                  // it has properties: an interrupt
    virtual bool serializeProperties(OSSerialize *) const { return true; }
};
#ifdef TEST_NOMEM
std::map<std::string, IORegistryEntry *> IORegistryEntry::paths;
#endif
static std::vector<IORegistryEntry *> planeEntries;     // what is in the ACPI plane
struct IORegistryIterator : OSObject { size_t at; static IORegistryIterator *iterateOver(const IORegistryPlane *, int) { return refused() ? nullptr : new IORegistryIterator; } IORegistryEntry *getNextObject() { return at < planeEntries.size() ? planeEntries[at++] : nullptr; } };
static const char *const gIOInterruptSpecifiersKey = "s", *const gIOInterruptControllersKey = "c";
struct IOPMPowerState { unsigned long a, b, c, d, e[8]; };
struct IOService : IORegistryEntry {
    IOService *under;
    struct IOInterruptSource *_interruptSources;
    IOService *getProvider() const { return under; }
    virtual bool init() { return true; }
    virtual bool attach(IOService *p) { if (refused()) return false; under = p; return true; }
    virtual void detach(IOService *) { under = nullptr; }
#ifdef TEST_NOMEM
    virtual bool start(IOService *) { return !refused(); }
    virtual IOService *probe(IOService *, int32_t *) { return this; }
    virtual bool init(OSDictionary *) { return init(); }
    bool inactive; unsigned registered;             // ended; offered to the drivers so many times
    bool isInactive() const { return inactive; } void registerService() { registered++; }
    virtual bool didTerminate(IOService *, IOOptionBits, bool *) { return true; }
    bool inPlane(const IORegistryPlane *) const { return false; } int addPowerChild(IOService *) { return 1; }
    virtual bool finalize(IOOptionBits) { return true; }
    virtual bool terminate(IOOptionBits = 0) { inactive = true; bool defer = false; didTerminate(under, 0, &defer); stop(under); return true; }
#else
    virtual bool start(IOService *) { return true; }
#endif
    virtual void stop(IOService *) {}
    virtual bool willTerminate(IOService *, IOOptionBits) { return true; }
    virtual IOReturn setPowerState(unsigned long, IOService *) { return 0; }
#ifndef TEST_NOMEM
    void registerService() {}
#endif
    bool pm; void PMinit() { pm = true; } void PMstop() { pm = false; }      // in the power tree: may be called at a sleep
    void joinPMtree(IOService *) {} void makeUsable() {}
    void registerPowerDriver(IOService *, IOPMPowerState *, unsigned) {}
    unsigned getState() const { return kIOServiceRegisteredState; } unsigned getBusyState() const { return 0; }
    OSIterator *getClientIterator() { return nullptr; }
    static OSDictionary *resourceMatching(const char *) { return nullptr; }
    static IOService *waitForMatchingService(OSDictionary *, uint64_t) { return nullptr; }
#ifdef TEST_NOMEM
    static std::vector<OSObject *> screens;         // what a search for a driver's class finds
    static OSDictionary *serviceMatching(const char *) { return refused() ? nullptr : new OSDictionary; }
    static OSIterator *getMatchingServices(OSDictionary *) { if (refused()) return nullptr; auto *i = new OSIterator; i->a = screens; return i; }
    virtual IOReturn callPlatformFunction(const char *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
    virtual void systemWillShutdown(IOOptionBits) {}
#endif
};
#ifdef TEST_NOMEM
inline std::vector<OSObject *> IOService::screens;
#endif
struct IOPCIDevice : IOService {
    uint32_t configRead32(int) { return 0; } void configWrite32(int, uint32_t) {} bool findPCICapability(int, UInt8 *) { return false; }
    void enablePCIPowerManagement(int) {} void setMemoryEnable(bool) {} void setBusMasterEnable(bool) {}
    virtual struct IOMemoryMap *mapDeviceMemoryWithRegister(int, int = 0) { return nullptr; }
    virtual uint16_t configRead16(int) { return 0; } virtual struct IODeviceMemory *getDeviceMemoryWithRegister(int) { return nullptr; }
    int getBusNumber() { return 0; } int getDeviceNumber() { return 0; } int getFunctionNumber() { return 0; }
};
struct IOACPIPlatformDevice : IOService {
    std::map<std::string, OSObject *> says;
    const char *kind() const override { return "IOACPIPlatformDevice"; }
    IOReturn evaluateObject(const char *name, OSObject **r, OSObject **, unsigned, int) {
        if (!says.count(name)) return 1;
        *r = says[name]; (*r)->retain(); return 0;
    }
};
static uint32_t registers[1024];
struct IOMemoryMap : OSObject { uintptr_t getVirtualAddress() { return (uintptr_t)registers; } virtual size_t getLength() { return sizeof(registers); } uint64_t getPhysicalAddress() { return 0xfed80000; } };
struct IOMemoryDescriptor : OSObject {
    std::vector<uint8_t> b; size_t getLength() const { return b.size(); }
    static IOMemoryDescriptor *withPhysicalAddress(uint32_t, size_t, int) { return refused() ? nullptr : new IOMemoryDescriptor; }
    IOMemoryMap *map(int) { return refused() ? nullptr : new IOMemoryMap; }
    static IOMemoryDescriptor *withAddressRange(uint64_t bus, size_t n, int, void *);
    int prepare() { return 0; } void complete() {}
    size_t readBytes(size_t at, void *p, size_t n) { if (at + n > b.size()) n = at < b.size() ? b.size() - at : 0; memcpy(p, b.data() + at, n); return n; }
    size_t writeBytes(size_t at, const void *p, size_t n) { if (at + n > b.size()) n = at < b.size() ? b.size() - at : 0; memcpy(b.data() + at, p, n); return n; }
};
struct IODeviceMemory : IOMemoryDescriptor { size_t size; size_t getLength() const { return size; } };
static std::map<uint64_t, uint8_t *> *dmaPages; static uint64_t dmaNext;       // what a device that a test plays reaches: page on the bus, memory
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
    uint64_t bus;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, int, size_t n, uint64_t) {
        if (refused()) return nullptr;
        auto *d = new IOBufferMemoryDescriptor; d->b.resize(n); memset(d->b.data(), 0xa5, n); d->bus = dmaNext;
        for (size_t at = 0; at < n; at += 4096) (*dmaPages)[dmaNext + at] = d->b.data() + at;
        dmaNext += n + 4096; return d;
    }
    template <class N> uint64_t getPhysicalSegment(size_t at, N *n, int = 0) { *n = b.size() - at; return bus + at; }
    void free() override { if (bus) for (size_t at = 0; at < b.size(); at += 4096) dmaPages->erase(bus + at); OSObject::free(); }
    static IOBufferMemoryDescriptor *withBytes(const void *p, size_t n, int) { if (refused()) return nullptr; auto *d = new IOBufferMemoryDescriptor; d->b.assign((const uint8_t *)p, (const uint8_t *)p + n); return d; }
    static IOBufferMemoryDescriptor *withCapacity(size_t n, int) { if (refused()) return nullptr; auto *d = new IOBufferMemoryDescriptor; d->b.resize(n); return d; }
    void *getBytesNoCopy() { return b.data(); } void setLength(size_t n) { b.resize(n); }
};
inline IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t bus, size_t n, int, void *) {
    if (refused()) return nullptr;
    auto *d = new IOMemoryDescriptor; if (auto i = dmaPages->find(bus); i != dmaPages->end()) d->b.assign(i->second, i->second + n); return d;
}
struct IOHIDDevice : IOService {
    bool stopped; unsigned got, late;       // reports; those that came after it was stopped
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const = 0;
    bool start(IOService *) override { IOMemoryDescriptor *d = nullptr; if (refused()) return false; if (newReportDescriptor(&d)) return false; d->release(); return true; }
    virtual OSString *newTransportString() const { return nullptr; } virtual OSString *newManufacturerString() const { return nullptr; }
    virtual OSString *newProductString() const { return nullptr; } virtual OSString *newSerialNumberString() const { return nullptr; }
    virtual OSNumber *newVendorIDNumber() const { return nullptr; } virtual OSNumber *newProductIDNumber() const { return nullptr; }
    virtual OSNumber *newVersionNumber() const { return nullptr; } virtual OSNumber *newLocationIDNumber() const { return nullptr; }
    virtual OSNumber *newPrimaryUsagePageNumber() const { return nullptr; } virtual OSNumber *newPrimaryUsageNumber() const { return nullptr; }
    virtual IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits = 0) { return 0; }
    virtual IOReturn getReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits = 0) { return 0; }
    std::vector<uint8_t> last;
    IOReturn handleReport(IOMemoryDescriptor *d, IOHIDReportType, IOOptionBits) { last = d->b; got++; late += stopped; return 0; }
    void stop(IOService *p) override { stopped = true; IOService::stop(p); }
};
struct IOWorkLoop;
struct IOEventSource : OSObject { IOWorkLoop *in; bool on; void enable() { on = true; } void disable() { on = false; } };
struct IOWorkLoop : OSObject {
    typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *);
    std::recursive_mutex gate; std::set<IOEventSource *> sources;
    static IOWorkLoop *workLoop() { return refused() ? nullptr : new IOWorkLoop; }
    int addEventSource(IOEventSource *s) { if (refused()) return kIOReturnNoMemory; s->in = this; s->retain(); sources.insert(s); return 0; }
    int removeEventSource(IOEventSource *s) { std::lock_guard<std::recursive_mutex> g(gate); if (sources.erase(s)) { s->in = nullptr; s->release(); } return 0; }
    IOReturn runAction(Action a, OSObject *t, void *x = nullptr, void *y = nullptr, void *z = nullptr, void *w = nullptr) { std::lock_guard<std::recursive_mutex> g(gate); return a(t, x, y, z, w); }
};
struct IOTimerEventSource : IOEventSource {
    typedef void (*Action)(OSObject *, IOTimerEventSource *);
    OSObject *owner; Action action; std::atomic<bool> armed;
    static IOTimerEventSource *timerEventSource(OSObject *o, Action a) { if (refused()) return nullptr; auto *t = new IOTimerEventSource; t->owner = o; t->action = a; return t; }
    uint32_t ms; void setTimeoutMS(uint32_t n) { ms = n; armed = true; } void cancelTimeout() { armed = false; }
};
struct IOInterruptEventSource : IOEventSource {
    typedef void (*Action)(OSObject *, IOInterruptEventSource *, int);
    OSObject *owner; Action action;
    static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a, IOService *, int) { if (refused()) return nullptr; auto *t = new IOInterruptEventSource; t->owner = o; t->action = a; return t; }
};
struct IOLock { std::mutex m; };
static std::atomic<int> locks;
static std::atomic<uint64_t> clockNs;
static thread_local std::function<void()> beforeLock;   // what happens at the next lock this thread takes
static IOLock *IOLockAlloc() { if (refused()) return nullptr; locks++; return new IOLock; }
static void IOLockFree(IOLock *l) { locks--; delete l; }
static void IOLockLock(IOLock *l) { if (beforeLock) beforeLock(); l->m.lock(); }
static void IOLockUnlock(IOLock *l) { l->m.unlock(); }
static std::atomic<int> blocks;                         // memory that was not given back
static void *IOMallocData(size_t n) { if (refused()) return nullptr; blocks++; return malloc(n); }
static void IOFreeData(void *p, size_t) { blocks--; free(p); }
static std::atomic<uint64_t> sleptMs, busyUs;           // how long the driver waited, and how long it kept a processor busy with it
static void IOSleep(unsigned ms) { sleptMs += ms; clockNs += ms * 1000000ull; } static void IODelay(unsigned us) { busyUs += us; clockNs += us * 1000ull; }
static bool loud; static std::atomic<unsigned> logLines;
static char lastLog[256];                               // for tests on one thread
static void IOLog(const char *f, ...) {
    logLines++;
    va_list a; va_start(a, f); char line[sizeof(lastLog)]; vsnprintf(line, sizeof(line), f, a); va_end(a);
    if (loud) printf("%s", line);
    static std::mutex m; std::lock_guard<std::mutex> g(m); memcpy(lastLog, line, sizeof(line));
}
static uint64_t mach_absolute_time() { return clockNs; }
static void clock_get_uptime(uint64_t *t) { *t = clockNs; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) { *n = a; }
static bool PE_parse_boot_argn(const char *, void *, int) { return false; }
