// The driver itself on a made-up IOKit, with a precision touchpad behind it: what Apple's driver, sleep and unloading do to it
// while its own thread is in the middle of a read. Run it with test_driver.sh.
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
enum { kIOReturnSuccess = 0, kIOReturnNoMemory = 1, kIOReturnIOError, kIOReturnBadArgument, kIOReturnUnsupported };
enum { kIODirectionIn = 1, kIODirectionOut, kIODirectionInOut, kIOMapInhibitCache, kIOHIDReportTypeInput = 0, kIOHIDReportTypeFeature = 2 };
enum { IOPMAckImplied = 0, kIOPMPowerStateVersion1 = 1, kIOPMDeviceUsable = 0x8000, kIOPMPowerOn = 2, kIOServiceRegisteredState = 2 };
enum { kHIDPage_GenericDesktop = 1, kHIDUsage_GD_Mouse = 2, kIOPCICapabilityIDPowerManagement = 1, kPCIPMCSPowerStateD0 = 0,
       kIOPCIConfigBaseAddress0 = 0x10, kIORegistryIterateRecursively = 1 };
#define strlcpy my_strlcpy
#define strlcat my_strlcat
static size_t my_strlcpy(char *d, const char *s, size_t n) { return (size_t)snprintf(d, n, "%s", s); }
static size_t my_strlcat(char *d, const char *s, size_t n) { const size_t l = strlen(d); return l + (size_t)snprintf(d + l, n - l, "%s", s); }

static std::atomic<int> objects;
// memory runs out: the refuseAt-th request gets nothing, with refuseOn also every one after it
static long asked, refuseAt; static bool refuseOn, starting;
static bool refused() { return starting && refuseAt && (++asked == refuseAt || (refuseOn && asked > refuseAt)); }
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
struct OSString : OSObject { std::string s; static OSString *withCString(const char *c) { if (refused()) return nullptr; auto *o = new OSString; o->s = c; return o; } bool isEqualTo(const char *c) const { return s == c; } };
struct OSSymbol : OSString {};
struct OSNumber : OSObject { uint64_t v; static OSNumber *withNumber(uint64_t n, unsigned) { if (refused()) return nullptr; auto *o = new OSNumber; o->v = n; return o; } uint32_t unsigned32BitValue() const { return (uint32_t)v; } uint64_t unsigned64BitValue() const { return v; } };
struct OSData : OSObject { std::vector<uint8_t> b; static OSData *withBytes(const void *p, size_t n) { if (refused()) return nullptr; auto *o = new OSData; o->b.assign((const uint8_t *)p, (const uint8_t *)p + n); return o; } const void *getBytesNoCopy() const { return b.data(); } unsigned getLength() const { return (unsigned)b.size(); } };
struct OSArray : OSObject {
    std::vector<OSObject *> a;
    static OSArray *withCapacity(unsigned) { if (refused()) return nullptr; return new OSArray; }
    static OSArray *withObjects(const OSObject **o, unsigned n) { if (refused()) return nullptr; auto *r = new OSArray; for (unsigned i = 0; i < n; i++) { auto *x = const_cast<OSObject *>(o[i]); x->retain(); r->a.push_back(x); } return r; }
    unsigned getCount() const { return (unsigned)a.size(); }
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
    bool compareName(OSString *s) const { return names.count(s->s); }
    OSIterator *getChildIterator(const IORegistryPlane *) { auto *i = new OSIterator; i->a = children; return i; }
    IORegistryEntry *copyParentEntry(const IORegistryPlane *) { return nullptr; }
    template <class K, class V> void setProperty(K, V) {}
    template <class K> OSObject *getProperty(K) { return nullptr; }
    virtual bool serializeProperties(OSSerialize *) const { return true; }
};
struct IORegistryIterator : OSObject { static IORegistryIterator *iterateOver(const IORegistryPlane *, int) { return nullptr; } IORegistryEntry *getNextObject() { return nullptr; } };
static const char *const gIOInterruptSpecifiersKey = "s", *const gIOInterruptControllersKey = "c";
struct IOPMPowerState { unsigned long a, b, c, d, e[8]; };
struct IOService : IORegistryEntry {
    IOService *under;
    IOService *getProvider() const { return under; }
    virtual bool init() { return true; }
    virtual bool attach(IOService *p) { under = p; return true; }
    virtual void detach(IOService *) { under = nullptr; }
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
    virtual bool willTerminate(IOService *, IOOptionBits) { return true; }
    virtual IOReturn setPowerState(unsigned long, IOService *) { return 0; }
    void registerService() {}
    void PMinit() {} void PMstop() {} void joinPMtree(IOService *) {} void makeUsable() {}
    void registerPowerDriver(IOService *, IOPMPowerState *, unsigned) {}
    unsigned getState() const { return kIOServiceRegisteredState; } unsigned getBusyState() const { return 0; }
    OSIterator *getClientIterator() { return nullptr; }
    static OSDictionary *resourceMatching(const char *) { return nullptr; }
    static IOService *waitForMatchingService(OSDictionary *, uint64_t) { return nullptr; }
};
struct IOPCIDevice : IOService {
    uint32_t configRead32(int) { return 0; } void configWrite32(int, uint32_t) {} bool findPCICapability(int, UInt8 *) { return false; }
    void enablePCIPowerManagement(int) {} void setMemoryEnable(bool) {} void setBusMasterEnable(bool) {}
    struct IOMemoryMap *mapDeviceMemoryWithRegister(int) { return nullptr; }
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
struct IOMemoryMap : OSObject { uintptr_t getVirtualAddress() { return (uintptr_t)registers; } size_t getLength() { return sizeof(registers); } };
struct IOMemoryDescriptor : OSObject {
    std::vector<uint8_t> b;
    static IOMemoryDescriptor *withPhysicalAddress(uint32_t, size_t, int) { if (refused()) return nullptr; return new IOMemoryDescriptor; }
    IOMemoryMap *map(int) { if (refused()) return nullptr; return new IOMemoryMap; }
    int prepare() { return 0; } void complete() {}
    size_t readBytes(size_t at, void *p, size_t n) { if (at + n > b.size()) n = at < b.size() ? b.size() - at : 0; memcpy(p, b.data() + at, n); return n; }
    size_t writeBytes(size_t at, const void *p, size_t n) { if (at + n > b.size()) n = at < b.size() ? b.size() - at : 0; memcpy(b.data() + at, p, n); return n; }
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
    static IOBufferMemoryDescriptor *withBytes(const void *p, size_t n, int) { if (refused()) return nullptr; auto *d = new IOBufferMemoryDescriptor; d->b.assign((const uint8_t *)p, (const uint8_t *)p + n); return d; }
    static IOBufferMemoryDescriptor *withCapacity(size_t n, int) { if (refused()) return nullptr; auto *d = new IOBufferMemoryDescriptor; d->b.resize(n); return d; }
    void *getBytesNoCopy() { return b.data(); } void setLength(size_t n) { b.resize(n); }
};
struct IOHIDDevice : IOService {
    bool stopped; unsigned got, late;       // reports; those that came after it was stopped
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const = 0;
    virtual OSString *newTransportString() const { return nullptr; } virtual OSString *newManufacturerString() const { return nullptr; }
    virtual OSString *newProductString() const { return nullptr; } virtual OSString *newSerialNumberString() const { return nullptr; }
    virtual OSNumber *newVendorIDNumber() const { return nullptr; } virtual OSNumber *newProductIDNumber() const { return nullptr; }
    virtual OSNumber *newVersionNumber() const { return nullptr; } virtual OSNumber *newLocationIDNumber() const { return nullptr; }
    virtual OSNumber *newPrimaryUsagePageNumber() const { return nullptr; } virtual OSNumber *newPrimaryUsageNumber() const { return nullptr; }
    virtual IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits = 0) { return 0; }
    virtual IOReturn getReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits = 0) { return 0; }
    IOReturn handleReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) { got++; late += stopped; return 0; }
    void stop(IOService *p) override { stopped = true; IOService::stop(p); }
};
struct IOWorkLoop;
struct IOEventSource : OSObject { IOWorkLoop *in; bool on; void enable() { on = true; } void disable() { on = false; } };
struct IOWorkLoop : OSObject {
    typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *);
    std::recursive_mutex gate; std::set<IOEventSource *> sources;
    static IOWorkLoop *workLoop() { if (refused()) return nullptr; return new IOWorkLoop; }
    int addEventSource(IOEventSource *s) { s->in = this; s->retain(); sources.insert(s); return 0; }
    int removeEventSource(IOEventSource *s) { std::lock_guard<std::recursive_mutex> g(gate); if (sources.erase(s)) { s->in = nullptr; s->release(); } return 0; }
    IOReturn runAction(Action a, OSObject *t, void *x = nullptr, void *y = nullptr, void *z = nullptr, void *w = nullptr) { std::lock_guard<std::recursive_mutex> g(gate); return a(t, x, y, z, w); }
};
struct IOTimerEventSource : IOEventSource {
    typedef void (*Action)(OSObject *, IOTimerEventSource *);
    OSObject *owner; Action action; std::atomic<bool> armed;
    static IOTimerEventSource *timerEventSource(OSObject *o, Action a) { if (refused()) return nullptr; auto *t = new IOTimerEventSource; t->owner = o; t->action = a; return t; }
    void setTimeoutMS(uint32_t) { armed = true; } void cancelTimeout() { armed = false; }
};
struct IOInterruptEventSource : IOEventSource {
    typedef void (*Action)(OSObject *, IOInterruptEventSource *, int);
    OSObject *owner; Action action;
    static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a, IOService *, int) { if (refused()) return nullptr; auto *t = new IOInterruptEventSource; t->owner = o; t->action = a; return t; }
};
struct IOLock { std::mutex m; };
static std::atomic<int> locks;
static thread_local std::function<void()> beforeLock;   // what happens at the next lock this thread takes
static IOLock *IOLockAlloc() { if (refused()) return nullptr; locks++; return new IOLock; }
static void IOLockFree(IOLock *l) { locks--; delete l; }
static void IOLockLock(IOLock *l) { if (beforeLock) beforeLock(); l->m.lock(); }
static void IOLockUnlock(IOLock *l) { l->m.unlock(); }
static void *IOMallocData(size_t n) { if (refused()) return nullptr; return malloc(n); }
static void IOFreeData(void *p, size_t) { free(p); }
static void IOSleep(unsigned) {} static void IODelay(unsigned) {}
static bool loud;
static void IOLog(const char *f, ...) { if (!loud) return; va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
static std::atomic<uint64_t> clockNs;
static uint64_t mach_absolute_time() { return clockNs; }
static void clock_get_uptime(uint64_t *t) { *t = clockNs; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) { *n = a; }
static bool PE_parse_boot_argn(const char *, void *, int) { return false; }

struct Controller; struct DWBus;
static int play_init(Controller *, DWBus *, uint8_t);
static int play_transfer(Controller *, DWBus *, const uint8_t *, size_t, uint8_t *, size_t);
#include "driver.inc"

// ---------------------------------------------------------------- the touchpad: one finger a report, two registers of commands
struct Pad {
    std::vector<uint8_t> descriptor;
    uint8_t mode, surface, buttons;             // as it was last told
    std::vector<std::vector<uint8_t>> waiting;  // reports not read yet
    int refuses;                                // so many accesses are not answered
    unsigned commands;
    std::function<void()> inRead;               // happens in the middle of the next read of a report
} pad;
static int play_init(Controller *, DWBus *b, uint8_t) { b->stuck = false; return 1; }
static int play_transfer(Controller *, DWBus *, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) {
    if (pad.refuses && pad.refuses--) return 0;
    if (wn == 2) {
        const unsigned reg = w[0];
        uint8_t h[30] = {30, 0, 0, 1};
        h[4] = (uint8_t)pad.descriptor.size(); h[6] = 2; h[8] = 3; h[10] = 64; h[16] = 5; h[18] = 6; h[20] = 0x88; h[24] = 1;
        const uint8_t *from = reg == 1 ? h : pad.descriptor.data();
        const size_t have = reg == 1 ? sizeof(h) : pad.descriptor.size();
        for (size_t i = 0; i < rn; i++) r[i] = i < have ? from[i] : 0;
    } else if (wn >= 4) {
        pad.commands++;
        if (w[3] == 1) pad.mode = 0;                                    // reset
        if (w[3] == 3 && (w[2] & 15) == 4) pad.mode = w[9];
    } else if (rn > 2) {
        if (pad.inRead) { auto f = pad.inRead; pad.inRead = nullptr; f(); }
        memset(r, 0, rn);
        if (!pad.waiting.empty()) {
            const auto p = pad.waiting.front(); pad.waiting.erase(pad.waiting.begin());
            r[0] = (uint8_t)(p.size() + 2);
            memcpy(r + 2, p.data(), p.size());
        }
    }
    return 1;
}
static void finger(bool tip, int x, unsigned scan) {
    pad.waiting.push_back({1, (uint8_t)(tip ? 3 : 2), (uint8_t)x, (uint8_t)(x >> 8), 100, 0, (uint8_t)scan, (uint8_t)(scan >> 8), 1, 0});
}

static void mouse(bool button) { static uint8_t x; pad.waiting.push_back({2, (uint8_t)button, ++x, 0}); }

// ---------------------------------------------------------------- the scenes
static int failed;
static void check(bool ok, const char *what) { printf("  %s: %s\n", ok ? "ok" : "FAILED", what); failed += !ok; }

struct Machine {
    IOACPIPlatformDevice *bus = new IOACPIPlatformDevice, *node = new IOACPIPlatformDevice;
    AnathemaI2CHID *d; bool up = true;
    int before = objects, locked = locks;
    Machine() {
        clockNs = 1000000000;
        const uint8_t memory[] = {0x86, 9, 0, 1, 0, 0, 0, 0xfe, 0, 0x10, 0, 0, 0x79, 0};
        const uint8_t serial[] = {0x8e, 19, 0, 1, 0, 1, 2, 0, 0, 1, 6, 0, 0x80, 0x1a, 6, 0, 0x2c, 0, 'A', 'B', 'C', 0, 0x79, 0};
        bus->says["_CRS"] = OSData::withBytes(memory, sizeof(memory));
        node->names = {"PNP0C50"};
        node->says["_CRS"] = OSData::withBytes(serial, sizeof(serial));
        node->says["_DSM"] = OSNumber::withNumber(1, 32);
        bus->children = {node};
        pad = Pad{};
        pad.descriptor = {0x05,0x0d,0x09,0x05,0xa1,1,0x85,1,0x09,0x22,0xa1,2,0x15,0,0x25,1,0x75,1,0x95,2,0x09,0x42,0x09,0x47,0x81,2,0x75,6,0x95,1,0x09,0x51,0x81,2,
            0x05,1,0x26,0xe8,3,0x46,0xe8,3,0x55,0x0e,0x65,0x11,0x75,16,0x09,0x30,0x81,2,0x09,0x31,0x81,2,0xc0,
            0x05,0x0d,0x26,0xff,0x7f,0x75,16,0x09,0x56,0x81,2,0x75,8,0x09,0x54,0x81,2,0x05,9,0x09,1,0x75,1,0x81,2,0x75,7,0x81,3,0xc0,
            0x05,0x0d,0x09,0x0e,0xa1,1,0x85,4,0x09,0x52,0x75,8,0x95,1,0xb1,2,0xc0};
        before = objects;
        registers[DW_COMP_TYPE / 4] = DW_MAGIC;
        d = new AnathemaI2CHID;
        d->attach(bus);
        if (refuseAt) { starting = true; up = d->start(bus); starting = false; return; }
        if (!d->start(bus) || d->count != 1 || !d->devices[0]->trackpad) { printf("the driver did not start: %s\n", d->stage); exit(2); }
    }
    AnathemaI2CDevice *dev() { return d->devices[0]; }
    AnathemaTrackpad *track() { return dev()->trackpad; }
    // its interrupt works after all: the pad of this machine is wired to one
    void wire() {
        AnathemaI2CDevice *h = dev();
        h->interrupt = IOInterruptEventSource::interruptEventSource(d, AnathemaI2CHID::raised, bus, 0);
        d->loop->addEventSource(h->interrupt);
        h->interrupt->enable();
        h->polled = false;
    }
    void tick() { std::lock_guard<std::recursive_mutex> g(d->loop->gate); clockNs += 8000000; d->timer->armed = false; AnathemaI2CHID::fired(d, d->timer); }
    void multitouch(bool on) {
        const uint8_t b[2] = {2, on};
        auto *m = IOBufferMemoryDescriptor::withBytes(b, 2, kIODirectionOut);
        track()->setReport(m, kIOHIDReportTypeFeature, 2);
        m->release();
    }
    // what IOKit does when the driver is taken away: tells everybody, stops from the top down, lets go
    void unload() {
        AnathemaI2CDevice *h = dev(); AnathemaTrackpad *t = track();
        d->willTerminate(bus, 0);
        t->stop(h); h->stop(d);
        t->detach(h); h->detach(d);
        d->stop(bus); d->detach(bus);
    }
};
// a second thread whose turn comes in the middle of something of the first: goes on when it is done, or if it has to wait
struct Other {
    std::thread t; std::atomic<bool> done{false};
    void run(std::function<void()> f) { t = std::thread([this, f] { f(); done = true; }); for (int i = 0; i < 200 && !done; i++) usleep(1000); }
    void end() { if (t.joinable()) t.join(); }
};

int main(int argc, char **) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    loud = argc > 1;
    puts("Apple's driver switches multitouch while the pad is set up again");
    for (int on = 0; on < 2; on++) {
        bool right = true;
        for (int at = 1; at <= 6; at++) {               // before each lock that setting it up takes after the reset
            Machine m; Other o;
            m.multitouch(on);
            const unsigned had = pad.commands;
            int lock = 0;
            beforeLock = [&] { if (pad.commands >= had + 2 && ++lock == at) o.run([&] { m.multitouch(!on); }); };
            m.dev()->startUp();
            beforeLock = nullptr;
            o.end();
            if (!o.done) m.multitouch(!on);             // fewer locks than that
            if (pad.mode != (on ? 0 : 3)) { right = false; printf("    lock %d: the pad is in mode %d, multitouch is %s\n", at, pad.mode, on ? "off" : "on"); }
        }
        check(right, on ? "off: it is a mouse then" : "on: it gives fingers then");
    }
    puts("the pad sleeps and refuses the first access");
    {
        Machine m;
        pad.refuses = 1; m.multitouch(true); check(pad.mode == 3, "it gives fingers all the same");
        pad.refuses = 1; m.multitouch(false); check(pad.mode == 0, "and is a mouse again after");
        pad.refuses = 100; m.multitouch(true); check(pad.refuses > 80, "one that never answers is not asked for ever");
    }
    puts("multitouch goes off with a finger down, and comes back");
    {
        Machine m;
        m.multitouch(true); m.tick();
        for (int i = 0; i < 5; i++) { finger(true, 100 + i, 80 * i); m.tick(); }
        check(m.track()->track.down() && m.track()->got, "a finger is down");
        m.multitouch(false); for (int i = 0; i < 100; i++) m.tick();
        const unsigned got = m.track()->got;
        m.multitouch(true);
        for (int i = 0; i < 100; i++) m.tick();
        check(!m.track()->track.down() && m.track()->got > got, "it is told as lifted, and is not there any more");
    }
    puts("the pad resets by itself and is a mouse again");
    {
        Machine m;
        m.wire(); m.multitouch(true);
        auto read = [&] { while (!pad.waiting.empty()) AnathemaI2CHID::raised(m.d, m.dev()->interrupt, 1); };
        finger(true, 100, 0); read();
        pad.mode = 0;
        for (int i = 0; i < 20; i++) mouse(true);
        read();
        check(pad.mode == 0, "nothing is asked while its button is down: macOS would never hear of the lift");
        mouse(false); read();
        check(pad.mode == 3 && !m.dev()->trackpad->track.down(), "then it is asked for fingers, and none is left over");
        const unsigned had = pad.commands;
        for (int i = 0; i < 1000; i++) mouse(false);
        read();
        check(pad.commands > had && pad.commands - had < 30, "a stick beside the pad: it is asked now and then, not at each report");
        finger(true, 100, 100); finger(false, 100, 200); read();
        const unsigned then = pad.commands;
        for (int i = 0; i < 7; i++) mouse(false);
        read();
        check(pad.commands == then, "a few reports are no reason");
        pad.mode = 0; mouse(false); read();
        check(pad.mode == 3, "a second reset is seen as fast as the first");
        m.multitouch(false);
        const unsigned off = pad.commands;
        for (int i = 0; i < 100; i++) mouse(false);
        read();
        check(pad.mode == 0 && pad.commands == off, "a mouse that is meant to be one stays one");
    }
    puts("sleep comes in the middle of a read");
    for (int paused = 0; paused < 2; paused++) {
        Machine m; Other o;
        m.wire();
        AnathemaI2CDevice *h = m.dev();
        if (paused) { h->paused = true; h->pause.run = 1; h->interrupt->disable(); }
        h->due = m.d->now;
        pad.inRead = [&] { o.run([&] { m.d->setPowerState(0, nullptr); }); };
        m.tick(); o.end();
        check(!m.d->timer->armed && !h->interrupt->on, paused ? "a pad that answers again: timer and interrupt are off" : "timer and interrupt are off");
        m.d->setPowerState(1, nullptr); m.tick();
        check(m.d->timer->armed && h->interrupt->on, "both are on after waking");
    }
    puts("the controller has no power yet when the machine wakes");
    {
        Machine m;
        m.wire(); m.multitouch(true);
        m.d->setPowerState(0, nullptr);
        registers[DW_COMP_TYPE / 4] = 0xffffffff; pad.refuses = 1 << 30; pad.mode = 0;
        const int had = pad.refuses;
        m.d->setPowerState(1, nullptr);
        check(pad.refuses == had, "waking itself does not wait for the bus");
        for (int i = 0; i < 200; i++) { m.dev()->due = m.d->now; m.tick(); }
        check(had - pad.refuses < 1000, "a dead bus is not asked without end");
        registers[DW_COMP_TYPE / 4] = DW_MAGIC; pad.refuses = 0;
        for (int i = 0; i < 100; i++) { m.dev()->due = m.d->now; m.tick(); }
        check(pad.mode == 3 && m.dev()->interrupt->on, "it gives fingers again once the controller is back");
        const unsigned got = m.track()->got;
        finger(true, 100, 0); AnathemaI2CHID::raised(m.d, m.dev()->interrupt, 1);
        check(m.track()->got > got, "and they arrive");
    }
    puts("the machine wakes, and an interrupt comes before the pad is set up again");
    {
        Machine m;
        m.wire(); m.multitouch(true);
        m.d->setPowerState(0, nullptr);
        pad.mode = 0;
        m.d->setPowerState(1, nullptr);
        finger(true, 100, 0);
        const size_t left = pad.waiting.size();
        AnathemaI2CHID::raised(m.d, m.dev()->interrupt, 1);
        check(pad.waiting.size() == left, "nothing is read from a pad without its settings");
        m.tick();
        check(pad.mode == 3 && m.dev()->interrupt->on, "then it is set up");
        const unsigned had = pad.commands;
        m.d->setPowerState(1, nullptr); m.tick();
        check(pad.commands == had, "told to be awake once more, it changes nothing");
    }
    puts("the driver is unloaded while it wakes");
    {
        Machine m; Other o;
        m.wire(); m.multitouch(true);
        m.d->setPowerState(0, nullptr);
        const unsigned had = pad.commands;
        beforeLock = [&] { if (pad.commands > had && !o.t.joinable()) o.run([&] { m.d->willTerminate(m.bus, 0); }); };
        m.d->setPowerState(1, nullptr); m.tick();
        beforeLock = nullptr; o.end();
        check(o.done && !m.d->timer->armed && !m.dev()->interrupt->on, "timer and interrupt stay off");
    }
    puts("the driver is unloaded in the middle of a read");
    {
        Machine m; Other o;
        m.wire(); m.multitouch(true);
        AnathemaI2CDevice *h = m.dev(); AnathemaTrackpad *t = m.track();
        IOTimerEventSource *timer = m.d->timer; IOInterruptEventSource *irq = h->interrupt;
        h->retain(); t->retain(); timer->retain(); irq->retain();
        h->due = m.d->now;
        finger(true, 100, 0); finger(true, 110, 80);
        pad.inRead = [&] { o.run([&] { m.unload(); }); };
        m.tick(); o.end();
        check(!t->late && !h->late, "no report reaches a device that is stopped");
        check(!timer->armed && !irq->on, "timer and interrupt are off");
        const unsigned had = pad.commands;
        m.d->setPowerState(0, nullptr); m.d->setPowerState(1, nullptr);
        check(!timer->armed && !irq->on && pad.commands == had, "waking does not start it again");
        m.d->release();
        check(!timer->in && !irq->in, "the work loop has let go of them");
        const uint8_t off[2] = {2, 0};
        auto *r = IOBufferMemoryDescriptor::withBytes(off, 2, kIODirectionOut);
        t->setReport(r, kIOHIDReportTypeFeature, 2);
        r->release();
        check(pad.commands == had, "Apple's driver switches off late: nothing goes to the pad");
        h->release(); t->release(); timer->release(); irq->release();
        check(objects == m.before && locks == m.locked, "nothing is left over");
        if (objects != m.before || locks != m.locked) printf("    %d objects, %d locks\n", objects - m.before, locks - m.locked);
    }
    puts("memory runs out in a start, at each place, once and from there on, and in use");
    {
        int starts = 0, without = 0, pads = 0, left = 0, silent = 0, places = 0;
        for (int on = 0; on < 2; on++) for (long at = 1; ; at++) {
            asked = 0; refuseAt = at; refuseOn = on;
            Machine m; const bool hit = asked >= at; const long need = asked;
            if (!hit) { m.d->release(); break; }
            places++;
            if (m.up) {
                starts++;
                if (m.track()) pads++; else without++;
                asked = 0; refuseAt = 3; starting = refuseOn = true;       // and again while it runs
                finger(true, 100, 0); m.tick(); m.d->setPowerState(0, nullptr); m.d->setPowerState(1, nullptr); m.tick();
                refuseAt = 0; starting = false; pad.waiting.clear();
                if (m.track()) m.multitouch(true);
                const unsigned had = m.track() ? m.track()->got : m.dev()->got;
                for (int i = 0; i < 5; i++) { if (m.track()) finger(true, 100 + i * 20, i * 80); else mouse(false); for (int k = 0; k < 20; k++) m.tick(); }
                silent += (m.track() ? m.track()->got : m.dev()->got) == had;
                AnathemaI2CDevice *h = m.dev(); AnathemaTrackpad *t = m.track();
                m.d->willTerminate(m.bus, 0);
                if (t) { t->stop(h); t->detach(h); }
                h->stop(m.d); h->detach(m.d); m.d->stop(m.bus); m.d->detach(m.bus);
            }
            refuseAt = 0; m.d->release();
            if (objects != m.before || locks != m.locked) { if (!left++) printf("    request %ld of %ld%s: %d objects, %d locks left\n", at, need, on ? " and all after" : "", objects - m.before, locks - m.locked); }
        }
        refuseAt = 0;
        printf("    %d places, %d starts all the same: %d with the trackpad, %d as a mouse\n", places, starts, pads, without);
        check(places > 40 && pads > 5 && without > 0, "the requests were refused, and it goes on without what it can do without");
        check(!left, "nothing is left over, however far it came");
        check(!silent, "what started gives reports once there is memory again");
    }
    puts(failed ? "driver: FAILED" : "driver: ok");
    fflush(stdout);
    _exit(failed != 0);
}
