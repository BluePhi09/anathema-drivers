/* Every start in AnathemaPlatform.cpp with each of its steps refused in turn: the driver itself, on a made-up IOKit whose
 * n-th request fails. A start that fails has to leave the power tree, no timer, and nothing it took. Run: test_start.sh */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
static int failAt; static std::string failed;       // which request is refused; what it was
static bool refused(const char *what) { if (!failAt || --failAt) return false; failed = what; return true; }

typedef int IOReturn; typedef uint32_t IOOptionBits, UInt32; typedef uint8_t UInt8; typedef int32_t SInt32; typedef uint64_t UInt64; typedef size_t vm_size_t;
typedef uint64_t clock_sec_t; typedef uint32_t clock_nsec_t, clock_usec_t; typedef int IOHIDReportType;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported, kIOReturnNotFound, kIOReturnNotResponding, kIOReturnTimeout, kIOReturnNoMemory, kIOReturnNotReady };
enum { kIOPMPowerStateVersion1 = 1, kIOPMDeviceUsable = 0x8000, kIOPMPowerOn = 2, IOPMAckImplied = 0, kIORegistryIterateRecursively = 1,
       kIOACPIMessageDeviceNotification = 77, kIOACPIAddressSpaceIDEmbeddedController = 3, kIODirectionOut = 2, kIOHIDReportTypeInput = 0,
       kIODisplayPowerStateOff = 0, kIODisplayPowerStateMinUsable, kIODisplayPowerStateOn, kIOPMClamshellClosed = 1, kIOPMClamshellOpened = 2,
       kIOPMMessageClamshellStateChange = 3, kClamshellStateBit = 1, kClamshellSleepBit = 2 };
#define kIODisplayParametersKey "IODisplayParameters"
#define iokit_vendor_specific_msg(n) (0x1000 + (n))
#define kIODisplayBrightnessKey "brightness"
#define kIODisplayLinearBrightnessKey "linear-brightness"
#define kIODisplayBrightnessProbeKey "brightness-probe"
#define kIODisplayLinearBrightnessProbeKey "linear-brightness-probe"
#define kIODisplayPowerStateKey "dsyp"
#define kIODisplayEDIDKey "IODisplayEDID"
#define kAppleClamshellStateKey "AppleClamshellState"
#define kAppleClamshellCausesSleepKey "AppleClamshellCausesSleep"

static int objects, locks;
struct OSObject {
    mutable int refs;
    void *operator new(size_t n) { return calloc(1, n); }
    void operator delete(void *p) { ::free(p); }
    OSObject() : refs(1) { objects++; }
    virtual ~OSObject() { objects--; }
    virtual void free() { delete this; }
    void retain() const { refs++; }
    void release() const { if (!--refs) const_cast<OSObject *>(this)->free(); }
    virtual const char *kind() const { return ""; }
    const OSObject *metaCast(const char *k) const { return strcmp(k, kind()) ? nullptr : this; }
};
#define OSDynamicCast(T, o) dynamic_cast<T *>((OSObject *)(o))
#define OSSafeReleaseNULL(o) do { if (o) (o)->release(); (o) = nullptr; } while (0)
#define OSTypeAlloc(T) (refused("alloc " #T) ? nullptr : new T)
#define OSDeclareDefaultStructors(T)
#define OSDeclareAbstractStructors(T)
#define OSDefineMetaClassAndStructors(T, S)
#define OSDefineMetaClassAndAbstractStructors(T, S)
static SInt32 OSIncrementAtomic(volatile SInt32 *v) { return (*v)++; }
static SInt32 OSDecrementAtomic(volatile SInt32 *v) { return (*v)--; }
struct OSString : OSObject { std::string s; template <class T = OSString> static T *make(const char *c) { if (refused("string")) return nullptr; T *o = new T; o->s = c; return o; } static OSString *withCString(const char *c) { return make(c); } };
struct OSSymbol : OSString { static OSSymbol *withCString(const char *c) { return make<OSSymbol>(c); } };
struct OSNumber : OSObject { uint64_t v; static OSNumber *withNumber(uint64_t n, unsigned) { if (refused("number")) return nullptr; auto *o = new OSNumber; o->v = n; return o; } uint64_t unsigned64BitValue() { return v; } uint32_t unsigned32BitValue() { return (uint32_t)v; } };
struct OSData : OSObject { std::vector<uint8_t> b; const void *getBytesNoCopy() { return b.data(); } unsigned getLength() { return (unsigned)b.size(); } };
struct OSArray : OSObject { std::vector<OSObject *> a; unsigned getCount() { return (unsigned)a.size(); } OSObject *getObject(unsigned i) { return a[i]; } void free() override { for (auto *o : a) o->release(); OSObject::free(); } };
static int told; static OSObject *given;      // changes the driver told of; the level handed to it
enum { kIOMessageServicePropertyChange = 0x130, kIOReturnBadArgument = 0x2c2, kIOReturnBusy = 0x2d5 };
static OSObject *facp, *acpiTables;
struct OSDictionary : OSObject {
    static OSDictionary *withCapacity(unsigned) { return new OSDictionary; } static OSDictionary *withDictionary(OSDictionary *) { return new OSDictionary; }
    template <class K, class V> bool setObject(K, V) { return true; } template <class K> void removeObject(K) {} template <class K> OSObject *getObject(K k) { if constexpr (std::is_convertible_v<K, const char *>) return !strcmp(k, "FACP") ? facp : !strcmp(k, "AnathemaBrightnessLevel") ? given : nullptr; return nullptr; }
};
struct OSBoolean : OSObject {}; static OSBoolean yes, no; static OSBoolean *kOSBooleanTrue = &yes, *kOSBooleanFalse = &no;
struct OSIterator : OSObject { OSObject *getNextObject() { return nullptr; } };

struct IORegistryPlane {}; static IORegistryPlane *gIOServicePlane, devicePlane, *gIODTPlane = &devicePlane;
struct IORegistryEntry : OSObject {
    static const IORegistryPlane *getPlane(const char *) { static IORegistryPlane p; return &p; }
    const char *getName() { return "test"; } void setName(const char *) {}
    IORegistryEntry *copyParentEntry(const IORegistryPlane *) { return nullptr; } IORegistryEntry *getParentEntry(const IORegistryPlane *) { return nullptr; }
    template <class K, class V> void setProperty(K, V, int = 0) {} template <class K> OSObject *getProperty(K k) { if constexpr (std::is_convertible_v<K, const char *>) return strcmp(k, "ACPI Tables") ? nullptr : acpiTables; return nullptr; } template <class K> OSObject *copyProperty(K) { return nullptr; }
    template <class K> void removeProperty(K) {}
    // the device tree's /product, for as long as a test puts one there
    static inline IORegistryEntry *product; uint32_t battery; int says;
    static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *p) { if (!product || p != gIODTPlane || strcmp(path, "/product")) return nullptr; product->retain(); return product; }
    void setProperty(const char *k, uint32_t *v, size_t n) { if (strcmp(k, "builtin-battery")) return; says++; battery = 0; memcpy(&battery, v, n < 4 ? n : 4); }
};
static std::vector<IORegistryEntry *> plane;        // the devices in the ACPI plane
struct IORegistryIterator : OSObject { size_t at; static IORegistryIterator *iterateOver(const IORegistryPlane *, int) { return refused("iterator") ? nullptr : new IORegistryIterator; } IORegistryEntry *getNextObject() { return at < plane.size() ? plane[at++] : nullptr; } };
struct IOPMPowerState { unsigned long a, b, c, d, e[8]; };
struct IOService; struct IOPMrootDomain;
static std::set<IOService *> powerTree;             // who is called at a sleep
static int gIOGeneralInterest;
struct IOService : IORegistryEntry {
    typedef IOReturn (*Interest)(void *, void *, UInt32, IOService *, void *, vm_size_t);
    IOService *under; int attached;
    virtual bool init() { return !refused("init"); }
    virtual bool attach(IOService *p) { if (refused("attach")) return false; under = p; attached++; return true; }
    virtual void detach(IOService *) { attached--; }
    virtual bool start(IOService *) { return !refused("start"); }
    virtual void stop(IOService *) {}
    virtual bool terminate(IOOptionBits = 0) { return true; }
    virtual IOReturn setPowerState(unsigned long, IOService *) { return 0; }
    virtual IOReturn message(UInt32, IOService *, void * = nullptr) { return kIOReturnUnsupported; }
    virtual IOReturn setProperties(OSObject *) { return kIOReturnUnsupported; }
    virtual IOReturn callPlatformFunction(const char *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
    int shown; void registerService() { shown = product ? 1 + product->says : 1; }     // 2: /product had been told by then
    void PMinit() { powerTree.insert(this); } void PMstop() { powerTree.erase(this); }
    void joinPMtree(IOService *) {} void makeUsable() {} void registerPowerDriver(IOService *, IOPMPowerState *, unsigned) {}
    unsigned long getPowerState() { return 2; }
    template <class A> void registerInterest(int, A, void *) {}
    IOService *getPlatform() { return this; }
    static IOPMrootDomain *getPMRootDomain() { return nullptr; }
    static OSDictionary *serviceMatching(const char *) { return nullptr; } static OSIterator *getMatchingServices(OSDictionary *) { return nullptr; }
    static IOService *copyMatchingService(OSDictionary *) { return nullptr; }
    template <class A, class B> static void publishResource(A, B) {} template <class... A> IOReturn messageClient(A...) { return 0; } template <class... A> IOReturn messageClients(A...) { told++; return 0; }
    void free() override { if (powerTree.count(this)) { puts("  FAILED: freed while in the power tree"); exit(1); } OSObject::free(); }
};
struct IOPMrootDomain : IOService { IOReturn receivePowerNotification(UInt32) { return 0; } };
struct IOACPIAddress { uint64_t addr64; };
struct IOACPIPlatformDevice : IOService {
    std::map<std::string, std::function<OSObject *()>> says; std::string id;
    const char *kind() const override { return "IOACPIPlatformDevice"; }
    bool compareName(OSString *s, OSString **) { return s->s == id; }
    IOReturn validateObject(const char *n) { return says.count(n) ? kIOReturnSuccess : kIOReturnNotFound; }
    IOReturn evaluateObject(const char *n, OSObject **r = nullptr, OSObject **a = nullptr, int c = 0, int = 0) { if (c == 1 && a && *a && !strcmp(n, "_BCM")) level = (int)((OSNumber *)*a)->v; if (!says.count(n)) return kIOReturnNotFound; if (refused(n)) return kIOReturnNoMemory; if (r) *r = says[n](); return 0; }
    static inline int level = -1;       // what _BCM was last told
    template <class H> IOReturn registerAddressSpaceHandler(int, H, void *who, int) { if (refused("handler")) return kIOReturnNoMemory; handler = who; return 0; }
    void *handler;
};
static uint16_t pm1, pm1on; static int reports;
struct IOPMPowerSource : IOService {
    void setBatteryInstalled(bool) {} void setExternalConnected(bool) {} void setExternalChargeCapable(bool) {} void setIsCharging(bool) {} void setCurrentCapacity(unsigned) {}
    void setMaxCapacity(unsigned) {} void setVoltage(unsigned) {} void setAmperage(int) {} void setCycleCount(unsigned) {} void setTimeRemaining(int) {} void setAtCriticalLevel(bool) {}
    void setAtWarnLevel(bool) {} void updateStatus() {} void setAdapterInfo(int) {} void setLocation(int) {} void setManufacturer(const OSSymbol *) {} void setModel(const OSSymbol *) {} void setDeviceName(const OSSymbol *) {} void setSerial(const OSSymbol *) {}
    bool settingsChangedSinceUpdate; template <class... A> void setPSProperty(A...) {}
};
struct IOMemoryDescriptor : OSObject {};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor { static IOBufferMemoryDescriptor *withBytes(const void *, size_t, int) { return refused("buffer") ? nullptr : new IOBufferMemoryDescriptor; } };
struct IOHIDDevice : IOService {
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const = 0;
    bool start(IOService *p) override { IOMemoryDescriptor *d = nullptr; if (!IOService::start(p) || newReportDescriptor(&d) || !d) return false; d->release(); return true; }
    virtual OSString *newTransportString() const { return nullptr; } virtual OSString *newManufacturerString() const { return nullptr; } virtual OSString *newProductString() const { return nullptr; }
    virtual OSNumber *newVendorIDNumber() const { return nullptr; } virtual OSNumber *newProductIDNumber() const { return nullptr; } virtual OSNumber *newLocationIDNumber() const { return nullptr; }
    IOReturn handleReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) { reports++; return 0; }
};
static std::map<std::string, int> offered;      // the display's parameters, as macOS reads them
struct IODisplay : IOService { static bool addParameter(OSDictionary *, const OSSymbol *k, int, int) { offered[k->s] = -1; return true; }
    static bool setParameter(OSDictionary *, const OSSymbol *k, int v) { if (!offered.count(k->s)) return false; offered[k->s] = v; return true; } };
struct IODisplayParameterHandler : IOService {
    virtual bool setDisplay(IODisplay *) { return true; } virtual bool doIntegerSet(OSDictionary *, const OSSymbol *, UInt32) { return false; }
    virtual bool doDataSet(const OSSymbol *, OSData *) { return false; } virtual bool doUpdate() { return true; }
};
struct IOEventSource : OSObject {};
struct IOWorkLoop : OSObject {
    typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *); std::set<IOEventSource *> in;
    static IOWorkLoop *workLoop() { return refused("work loop") ? nullptr : new IOWorkLoop; }
    IOReturn addEventSource(IOEventSource *s) { if (refused("event source")) return kIOReturnNoMemory; s->retain(); in.insert(s); return 0; }
    IOReturn removeEventSource(IOEventSource *s) { if (in.erase(s)) s->release(); return 0; }
    IOReturn runAction(Action a, OSObject *t) { return a(t, nullptr, nullptr, nullptr, nullptr); }
};
static int armed;
struct IOTimerEventSource : IOEventSource { bool on; template <class A> static IOTimerEventSource *timerEventSource(OSObject *, A) { return refused("timer") ? nullptr : new IOTimerEventSource; }
    void setTimeoutMS(UInt32) { armed += !on; on = true; } void free() override { armed -= on; OSObject::free(); } };
struct IOLock {}; static IOLock *IOLockAlloc() { if (refused("lock")) return nullptr; locks++; return new IOLock; } static void IOLockFree(IOLock *l) { locks--; delete l; } static void IOLockLock(IOLock *) {} static void IOLockUnlock(IOLock *) {}
static int lines; static void IOLog(const char *, ...) { lines++; }
static void IODelay(unsigned) {} static void IOSleep(unsigned) {} static void clock_get_uptime(uint64_t *t) { *t = 0; } static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) { *n = a; }
static void clock_get_system_nanotime(clock_sec_t *s, clock_nsec_t *n) { *s = 0; *n = 0; }
static void clock_get_calendar_microtime(clock_sec_t *s, clock_usec_t *u) { *s = 0; *u = 0; }
static bool queries; static bool PE_parse_boot_argn(const char *n, void *v, int) { if (!queries || strcmp(n, "anec_query")) return false; *(uint32_t *)v = 100; return true; }

#define protected public      // poll() by hand
#define private public
#include "driver.inc"
#undef protected
#undef private

// a display driver with the panel's own PWM
struct Light : IOACPIPlatformDevice {
    bool taken = false, silent = false; int level = 80, sets = 0;
    IOReturn callPlatformFunction(const char *n, bool, void *what, void *v, void *out, void *) override {
        if (strcmp(n, kPanelLightCall)) return kIOReturnUnsupported;
        if ((uintptr_t)what == kPanelLightTake) { if (refused("take")) return kIOReturnUnsupported; taken = true; return 0; }
        if (!taken || silent) return kIOReturnNotResponding;
        if ((uintptr_t)what == kPanelLightSet) { level = (unsigned)(uintptr_t)v == kPanelLightOff ? -2 : (int)(uintptr_t)v; sets++; return 0; }
        *(uint32_t *)out = (uint32_t)level; return 0;
    }
};
static int bad;
static int holders() { int n = 0; for (auto *e : plane) n += e->refs; return n; }
template <class T> static void every(const char *name, IOACPIPlatformDevice *on)
{
    int n = 1;
    for (bool more = true; more; n++) {
        const int had = objects, held = locks, ticking = armed, hold = holders(), own = on->refs;
        on->handler = nullptr; failed.clear(); failAt = n; T *d = new T; lines = 0;
        const bool up = d->start(on); more = !failAt; failAt = 0;
        auto wrong = [&](const char *what) { printf("  FAILED: %s, request %d (%s): %s\n", name, n, failed.c_str(), what); bad++; };
        if (up && failed == "take") wrong("goes on though the driver refused its light");
        if (up) {           // it does without that one, or nothing was refused; it stays, like the real ones
            if (!more && powerTree.count(d) != (dynamic_cast<AnathemaPolled *>(d) != nullptr)) wrong("does not hear of a sleep");
            continue;
        }
        if (powerTree.count(d)) { wrong("a dead service in the power tree"); powerTree.erase(d); }
        if (on->handler) wrong("its handler stays with the firmware");
        d->release();
        if (objects != had) { printf("  %d objects left: ", objects - had); wrong("objects are left"); }
        if (holders() != hold || on->refs != own) wrong("a device is still held");
        if (locks != held) wrong("a lock is left");
        if (armed != ticking) wrong("a timer still runs");
    }
    printf("%s: %d requests refused in turn\n", name, n - 2);
    if (n < 4) { puts("  FAILED: too few"); bad++; }
}
int main()
{
    auto number = [](uint64_t v) { return [v]() -> OSObject * { auto *o = new OSNumber; o->v = v; return o; }; };
    auto *ec = new IOACPIPlatformDevice; ec->id = "PNP0C09"; ec->says["_REG"] = number(0);
    auto *lid = new IOACPIPlatformDevice; lid->says["_LID"] = number(1);
    auto *battery = new IOACPIPlatformDevice;
    auto *panel = new IOACPIPlatformDevice; panel->says["_BCM"] = number(0); panel->says["_BQC"] = number(50);
    panel->says["_BCL"] = []() -> OSObject * { auto *a = new OSArray; for (int v : {100, 50, 10, 50, 100}) { auto *n = new OSNumber; n->v = v; a->a.push_back(n); } return a; };
    plane = {ec, lid, battery, panel};
    every<AnathemaEC>("embedded controller", ec);
    queries = true; every<AnathemaEC>("embedded controller with queries", ec); queries = false;
    every<AnathemaBattery>("battery", battery);
    {   // /product says "a built-in battery" once the first one is found, before anybody can see its power source, and once only
        auto check = [&](bool ok, const char *what) { if (!ok) { printf("  FAILED: battery in the device tree: %s\n", what); bad++; } };
        auto *p = IORegistryEntry::product = new IORegistryEntry; const int had = p->refs;
        auto *d = new AnathemaBattery; d->start(battery); d->poll();
        check(!d->source && !p->says, "said without a battery");
        d->publish(BatteryInfo(), BatteryState(), true); check(p->says == 1 && p->battery == 1, "not said"); check(d->source && d->source->shown == 2, "said after the power source was shown");
        d->publish(BatteryInfo(), BatteryState(), false); check(p->says == 1, "said again"); check(p->refs == had, "still held");
        IORegistryEntry::product = nullptr; d = new AnathemaBattery; d->start(battery);
        d->publish(BatteryInfo(), BatteryState(), true); check(d->source && d->source->shown, "no power source without /product");
    }
    every<AnathemaLid>("lid", lid);
    every<AnathemaPanel>("panel", panel);
    {   // the display driver's light: only without the firmware's own
        auto *gpu = new Light;
        if ((new AnathemaPanelDirect)->start(gpu) || gpu->taken) { puts("  FAILED: took the display driver's light beside the firmware's"); bad++; }
        plane = {ec, lid, battery};
        every<AnathemaPanelDirect>("the display driver's light", gpu);
        gpu = new Light; gpu->taken = true; gpu->retain(); offered.clear();
        auto *l = new AnathemaBacklight; auto *d = new IODisplay; d->setProperty(kIODisplayParametersKey, new OSDictionary); l->init(); l->startPanel(gpu, nullptr, gpu); l->setDisplay(d); l->doUpdate();
        auto is = [&](const char *what, int want, int value) { if (gpu->level != want || (int)l->value != value) { printf("  FAILED: driver's light, %s: %d, value %u\n", what, gpu->level, l->value); bad++; } };
        is("found as it was", 80, 819); if (gpu->sets) { puts("  FAILED: driver's light: set at the start"); bad++; }
        auto slider = [&](int v) { l->doIntegerSet(nullptr, l->askKey, v); l->doUpdate(); l->doIntegerSet(nullptr, l->linearKey, offered["linear-brightness-probe"]); };
        slider(1024); is("top", 100, 1024); slider(0); is("lowest step, still lit", 4, 0);
        l->doIntegerSet(nullptr, l->powerKey, 0); is("off", -2, 0); l->doIntegerSet(nullptr, l->powerKey, 2); is("on again", 4, 0);
        gpu->level = 50; l->macSets = false; l->step(kBrightnessStep, 0); is("a key after the firmware set it", 56, 576);
        gpu->silent = true; slider(1024); is("no answer", 56, 1024); gpu->silent = false; slider(1024); is("answers again", 100, 1024);
        const int had = gpu->refs; l->release(); if (gpu->refs != had - 1) { puts("  FAILED: driver's light: still held after the end"); bad++; }
        plane = {ec, lid, battery, panel};
    }
    auto *fadt = new OSData; fadt->b.resize(116); fadt->b[57] = 6; fadt->b[88] = 4;
    facp = fadt; acpiTables = new OSDictionary;
    every<AnathemaButtons>("buttons", panel);
    auto *b = new AnathemaButtons; b->start(panel);
    auto look = [&](int want, const char *what) { reports = 0; b->poll(); if (reports != want) { printf("  FAILED: buttons, %s: %d reports\n", what, reports); bad++; } };
    pm1 = 0x100; look(0, "pressed before the start"); pm1 = 0x100; look(1, "a press"); look(0, "still held"); look(0, "still held"); look(1, "let go"); look(0, "once only");
    pm1 = 0x200; look(1, "Sleep");
    b->setPowerState(0, nullptr); pm1 = 0x100; look(0, "while asleep"); look(0, "while asleep"); look(0, "while asleep");
    b->setPowerState(1, nullptr); look(1, "let go at the wake, and the press that woke it is none"); pm1 = 0x100; look(1, "the first after a sleep"); if (pm1on != 0x300) { printf("  FAILED: buttons, events on: %x\n", pm1on); bad++; }
    fadt->b[112] = 0x30; if ((new AnathemaButtons)->start(panel)) { puts("  FAILED: started without buttons"); bad++; }
    // the slider: macOS asks, reads the answer, sets what the answer says; nothing answered = nothing set
    for (auto list : {std::vector<int>{100, 50, 0, 1, 5, 10, 50, 100}, std::vector<int>{255, 40, 12, 40, 128, 255}}) {
        panel->says["_BCL"] = [list]() -> OSObject * { auto *a = new OSArray; for (int v : list) { auto *n = new OSNumber; n->v = v; a->a.push_back(n); } return a; };
        panel->says["_BQC"] = number(list.back()); offered.clear(); auto &level = IOACPIPlatformDevice::level; level = -1;
        auto *l = new AnathemaBacklight; auto *d = new IODisplay; d->setProperty(kIODisplayParametersKey, new OSDictionary); panel->retain(); l->init(); l->startPanel(panel, panel); l->setDisplay(d); l->doUpdate();
        auto is = [&](const char *what, int want) { if (level != want) { printf("  FAILED: brightness, %s: the panel is at %d, not %d\n", what, level, want); bad++; } };
        auto slider = [&](int v) { level = -1; l->doIntegerSet(nullptr, l->askKey, v); is("only asked", -1); l->doUpdate(); if (offered.count("linear-brightness-probe")) l->doIntegerSet(nullptr, l->linearKey, offered["linear-brightness-probe"]); };
        int low = list[2] ? list[2] : 5, full = list.back();
        slider(1024); is("slider at the top", full); slider(512); is("slider in the middle", list[2] ? 128 : 50); slider(0); is("lowest step, still lit", low);
        l->doIntegerSet(nullptr, l->powerKey, 0); is("display off", list[2]); l->doIntegerSet(nullptr, l->powerKey, 2); is("on again", low);
        slider(1024); level = -1; UInt32 down = 0x87; AnathemaBacklight::notified(l, nullptr, kIOACPIMessageDeviceNotification, nullptr, &down, 0); is("a key, macOS sets the light", -1);
        l->macSets = false; for (int i = 0; i < 20; i++) AnathemaBacklight::notified(l, nullptr, kIOACPIMessageDeviceNotification, nullptr, &down, 0); is("20 times the key, nobody else sets it", low);
    }
    // the level of the last session, handed over by the helper: only before anybody chose one, and never a dark login window
    panel->says["_BCL"] = []() -> OSObject * { auto *a = new OSArray; for (int v = 0; v < 103; v++) { auto *n = new OSNumber; n->v = v < 2 ? 100 : v - 2; a->a.push_back(n); } return a; };
    panel->says["_BQC"] = number(80);
    auto kept = [&](uint32_t give, bool chosen, IOReturn say, int want, unsigned shown) {
        auto *l = new AnathemaBacklight; auto *d = new IODisplay; d->setProperty(kIODisplayParametersKey, new OSDictionary); panel->retain(); l->init(); told = 0;
        l->startPanel(panel, panel); l->setDisplay(d); if (told != 1) { puts("  FAILED: kept level: a new display is not told of"); bad++; } told = 0; l->doUpdate(); auto &level = IOACPIPlatformDevice::level;
        if (l->value != 819 || told) { printf("  FAILED: kept level: starts at %u, told %d\n", l->value, told); bad++; }
        if (chosen) l->doIntegerSet(nullptr, l->linearKey, 512);
        level = -1; auto *n = new OSNumber; n->v = give; given = n; IOReturn got = l->setProperties(new OSDictionary); given = nullptr;
        if (got != say || level != want || offered["linear-brightness"] != (int)shown || (want >= 0 && !told)) { printf("  FAILED: kept level %u: %x, panel %d, shown %d, told %d\n", give, got, level, offered["linear-brightness"], told); bad++; }
    };
    kept(410, false, 0, 40, 410); kept(1024, false, 0, 100, 1024); kept(0, false, 0, 20, 204); kept(30, false, 0, 20, 204);
    kept(1025, false, kIOReturnBadArgument, -1, 819); kept(0xffffffff, false, kIOReturnBadArgument, -1, 819); kept(410, true, kIOReturnBusy, -1, 512);
    puts(bad ? "start: FAILED" : "start: ok");
    return bad != 0;
}
