// AnathemaPlatform: what a PC laptop keeps behind ACPI.
//   AnathemaEC        PNP0C09  serves the embedded controller's address space to the firmware's AML
//   AnathemaBattery   PNP0C0A  publishes an AppleSmartBattery power source for powerd and the menu bar, and an
//                              AnathemaBatteryEmpty when it is time to shut down (launchd starts what does it)
//   AnathemaLid       PNP0C0D  a closed lid turns the screen off, and the root domain is told of it, which sleeps the PC if
//                              it can (boot-arg anlid_sleep=0: never)
//   AnathemaButtons            the power and Sleep buttons of the PC's case, as keys (boot-arg anbuttons=0: not)
//   AnathemaBacklight          the panel's _BCL/_BCM/_BQC as its display's brightness parameter, and its keys
// They follow the firmware's Notify()s. Without ACPI events (boot-arg anacpi_events) they poll, and on a machine with an
// embedded controller they do both: its firmware sends most Notify()s from the controller's query methods (_Qxx), which
// AnathemaEC runs only with boot-arg anec_query=<ms>.
#include <IOKit/IOService.h>
// RootDomain.h in this SDK uses these without declaring them
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/graphics/IODisplay.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <pexpert/pexpert.h>
#include "acpi_power.h"
#include "buttons.h"
#include "ec_query.h"
#include "panel_call.h"
#include "laptop_glue.h"
#include "storage_trace.h"

static IOACPIPlatformDevice *acpiDevice(IORegistryEntry *e) {
    return e && e->metaCast("IOACPIPlatformDevice") ? static_cast<IOACPIPlatformDevice *>(e) : nullptr;
}
static OSObject *evaluate(IOACPIPlatformDevice *d, const char *name, OSObject **args = nullptr, int count = 0) {
    OSObject *result = nullptr;
    if (!d || d->evaluateObject(name, &result, args, count, 0) != kIOReturnSuccess)
        return nullptr;
    return result;
}
static bool integer(IOACPIPlatformDevice *d, const char *name, uint64_t *out) {
    OSObject *o = evaluate(d, name);
    OSNumber *n = OSDynamicCast(OSNumber, o);
    if (n) *out = n->unsigned64BitValue();
    bool ok = n != nullptr;
    OSSafeReleaseNULL(o);
    return ok;
}
/* a package's numbers (other element types read as 0) */
static size_t numbers(IOACPIPlatformDevice *d, const char *name, uint64_t *out, size_t max) {
    OSObject *o = evaluate(d, name);
    OSArray *a = OSDynamicCast(OSArray, o);
    size_t n = 0;
    if (a)
        for (; n < a->getCount() && n < max; n++) {
            OSNumber *v = OSDynamicCast(OSNumber, a->getObject((unsigned)n));
            out[n] = v ? v->unsigned64BitValue() : 0;
        }
    OSSafeReleaseNULL(o);
    return n;
}
/* the first device in the ACPI plane that `want` accepts, retained */
static IOACPIPlatformDevice *findDevice(bool (*want)(IOACPIPlatformDevice *)) {
    const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
    IORegistryIterator *it = plane ? IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively) : nullptr;
    IOACPIPlatformDevice *found = nullptr;
    while (it) {
        IORegistryEntry *e = it->getNextObject();
        if (!e) break;
        IOACPIPlatformDevice *d = acpiDevice(e);
        if (d && want(d)) { d->retain(); found = d; break; }
    }
    OSSafeReleaseNULL(it);
    return found;
}

static bool isEC(IOACPIPlatformDevice *d) {
    OSString *matched = nullptr, *id = OSString::withCString("PNP0C09");
    bool yes = id && d->compareName(id, &matched);
    OSSafeReleaseNULL(id);
    return yes;
}

// ---------------------------------------------------------------- base: read the firmware again when it says so

class AnathemaPolled : public IOService {
    OSDeclareAbstractStructors(AnathemaPolled)
public:
    // kextunload: the firmware holds on to the address space handler, timers run and others ask for these for good
    bool terminate(IOOptionBits) override { return false; }
private:
    IOWorkLoop *loop;
    IOTimerEventSource *made, *timer;   // `timer` is set when it may run: nothing asks for a poll before
    UInt32 period;                  // 0: only when notified
    UInt32 every;                   // what it polls with if notifications do not say it all
    bool looked;
    static void fired(OSObject *owner, IOTimerEventSource *) {
        AnathemaPolled *p = (AnathemaPolled *)owner;
        if (!p->looked) {
            p->looked = true;
            IOACPIPlatformDevice *ec = findDevice(isEC);
            if (ec || p->getPlatform()->getProperty("AnathemaACPIEvents") != kOSBooleanTrue) p->period = p->every;
            OSSafeReleaseNULL(ec);
            p->ready();
        }
        p->poll();
        UInt32 next = p->hurry && (!p->period || p->hurry < p->period) ? p->hurry : p->period;
        if (next) p->timer->setTimeoutMS(next);
    }
protected:
    UInt32 hurry;                   // for now more often than `period`; 0: no
    virtual void poll() = 0;
    virtual void ready() {}         // once, before the first poll: every device of the namespace exists by now
    void again() { if (timer) timer->setTimeoutMS(1); }
    static void bootArg(const char *name, uint32_t *value) { PE_parse_boot_argn(name, value, sizeof(*value)); }
    // in turn with poll()
    void between(IOWorkLoop::Action action) { if (loop) loop->runAction(action, this); }
    // setPowerState() is called around a sleep
    void hearOfSleep(IOService *provider) {
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1, 0, 0, 0},
            {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
        };
        PMinit();
        provider->joinPMtree(this);
        registerPowerDriver(this, states, 2);
        makeUsable();
    }
    static uint64_t uptime() {
        clock_sec_t seconds;
        clock_nsec_t rest;
        clock_get_system_nanotime(&seconds, &rest);
        return seconds;
    }
    // `polling`: how often, in ms, where notifications are missing (an embedded controller, or no ACPI events)
    // and `anyway` what any machine does (0: nothing)
    void run(UInt32 first, UInt32 polling, UInt32 anyway) {
        every = polling;
        period = anyway;
        timer = made;
        timer->setTimeoutMS(first);
    }
    void free() override {
        if (made && loop) loop->removeEventSource(made);
        OSSafeReleaseNULL(made);
        OSSafeReleaseNULL(loop);
        IOService::free();
    }
    static IOReturn interested(void *target, void *, UInt32 type, IOService *, void *, vm_size_t) {
        if (type == kIOACPIMessageDeviceNotification) ((AnathemaPolled *)target)->again();
        return kIOReturnSuccess;
    }
    // notifications of another device than the provider
    void follow(IOService *other) { other->registerInterest(gIOGeneralInterest, interested, this); }
public:
    // everything that can fail: a start that fails after hearOfSleep() leaves a dead service in the power tree
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        loop = IOWorkLoop::workLoop();
        made = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (made && loop->addEventSource(made) == kIOReturnSuccess) return true;
        IOLog("%s: no timer, not started\n", getName());
        IOService::stop(provider);
        return false;
    }
    IOReturn message(UInt32 type, IOService *provider, void *argument) override {
        if (type != kIOACPIMessageDeviceNotification) return IOService::message(type, provider, argument);
        again();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndAbstractStructors(AnathemaPolled, IOService)

// ---------------------------------------------------------------- embedded controller

static inline uint8_t inb_(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb_(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }

static inline uint16_t inw_(uint16_t port) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outw_(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port)); }

class AnathemaEC : public IOService {
    OSDeclareDefaultStructors(AnathemaEC)
public:
    bool terminate(IOOptionBits) override { return false; }
private:
    IOLock *lock;
    uint16_t dataPort, commandPort;
    int failures;
    // the protocol itself is in ec_query.h (host-tested against a model of the controller); these are its ports
    EcPorts ports;
    EcHealth health;
    static uint8_t portIn(void *, uint16_t port) { return inb_(port); }
    static void portOut(void *, uint16_t port, uint8_t value) { outb_(port, value); }
    static void portDelay(void *, unsigned us) { if (us < 1000) IODelay(us); else IOSleep(us / 1000); }
    static uint64_t now() {
        uint64_t t, ns;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &ns);
        return ns / 1000000;
    }
    // after every transaction, under the lock
    void result(bool ok, const char *what, unsigned address) {
        if (!ok && failures++ < 8)
            IOLog("AnathemaEC: %s 0x%02x timed out (status 0x%02x)\n", what, address, inb_(commandPort));
        int change = ec_result(&health, now(), ok);
        if (change == 1) IOLog("AnathemaEC: the controller does not answer (status 0x%02x): left alone, tried again now and then\n", inb_(commandPort));
        if (change == 2) IOLog("AnathemaEC: the controller answers again\n");
        if (change) setProperty("AnathemaECSilent", change == 1);
    }

    // ---- events: the controller's SCI_EVT, answered with a query and the firmware's _Qxx for it
    IOACPIPlatformDevice *device;
    IOWorkLoop *queryLoop;
    IOTimerEventSource *queryTimer;
    EcBudget budget;
    uint32_t queryPeriod, trace, skip;
    uint64_t queries;
    bool held;
    uint8_t lastQuery;
    uint8_t seen[256];          // how often each query came in, for the log
    void runQuery(uint8_t query) {
        char name[5];
        ec_query_method(query, name);
        bool skipped = ec_skipped(skip, query);
        // firmware also queries numbers it has no method for: those are ignored
        bool has = !skipped && device->validateObject(name) == kIOReturnSuccess;
        IOReturn r = has ? device->evaluateObject(name) : kIOReturnNotFound;
        queries++;
        uint8_t n = seen[query] < 255 ? ++seen[query] : 255;
        // the first four of each (a repeating one would fill the log), every one with anec_trace=1
        if (trace || n <= 4)
            IOLog("AnathemaEC: event 0x%02x, %s%s: 0x%x%s\n", query, name,
                  skipped ? " (not run: anec_skip)" : has ? "" : " (no such method)", r, !trace && n == 4 ? " (not logged again)" : "");
        setProperty("AnathemaECQueries", queries, 64);
        setProperty("AnathemaECLastQuery", query, 32);
    }
    static void queryFired(OSObject *owner, IOTimerEventSource *) {
        AnathemaEC *ec = (AnathemaEC *)owner;
        // a few in a row: the firmware queues several at once (plugging in the adapter: its own, then the battery's)
        for (int n = 0; n < 16; n++) {
            uint8_t query = 0;
            int r = 0;
            IOLockLock(ec->lock);
            if (!ec_quiet(&ec->health, now()) && ec_event_pending(&ec->ports)) {
                if (ec_may_query(&ec->budget, now())) {
                    r = ec_query(&ec->ports, &query);
                    ec->result(r >= 0, "query", EC_QUERY);
                } else if (!ec->held) {
                    ec->held = true;
                    IOLog("AnathemaEC: events without end (the last one 0x%02x): %d a second are answered\n",
                          ec->lastQuery, EC_QUERIES_PER_SECOND);
                }
            }
            IOLockUnlock(ec->lock);
            if (r <= 0) break;
            ec->lastQuery = query;
            ec->runQuery(query);        // not under the lock: the method reads and writes the controller through handle()
        }
        ec->queryTimer->setTimeoutMS(ec->queryPeriod);
    }
    void startQueries() {
        uint32_t ms = 0;
        bool given = PE_parse_boot_argn("anec_query", &ms, sizeof(ms));
        queryPeriod = ec_query_period(given, ms, 0);
        PE_parse_boot_argn("anec_trace", &trace, sizeof(trace));
        PE_parse_boot_argn("anec_skip", &skip, sizeof(skip));
        if (!queryPeriod) { IOLog("AnathemaEC: events not queried (anec_query=<ms> turns it on)\n"); return; }
        queryLoop = IOWorkLoop::workLoop();
        queryTimer = queryLoop ? IOTimerEventSource::timerEventSource(this, queryFired) : nullptr;
        if (!queryTimer || queryLoop->addEventSource(queryTimer) != kIOReturnSuccess) {
            IOLog("AnathemaEC: no work loop for events\n");
            OSSafeReleaseNULL(queryTimer);
            OSSafeReleaseNULL(queryLoop);
            return;
        }
        setProperty("AnathemaECQueryPeriod", queryPeriod, 32);
        IOLog("AnathemaEC: events queried every %u ms%s\n", queryPeriod, ec_event_pending(&ports) ? ", one pending" : "");
        queryTimer->setTimeoutMS(1);
    }
    static IOReturn handle(UInt32 operation, IOACPIAddress address, UInt64 *value, UInt32 bitWidth, UInt32,
                           void *context) {
        AnathemaEC *ec = (AnathemaEC *)context;
        uint8_t *bytes = (uint8_t *)value;
        bool write = operation == 1;
        if (!write && bitWidth <= 64) *value = 0;
        IOReturn r = kIOReturnSuccess;
        IOLockLock(ec->lock);
        for (UInt32 i = 0; i < (bitWidth + 7) / 8 && r == kIOReturnSuccess; i++) {
            uint8_t at = (uint8_t)(address.addr64 + i);
            if (ec_quiet(&ec->health, now())) { r = kIOReturnNotResponding; break; }
            bool ok = ec_access(&ec->ports, at, bytes + i, write);
            ec->result(ok, write ? "write" : "read", at);
            if (!ok) r = kIOReturnTimeout;
        }
        IOLockUnlock(ec->lock);
        return r;
    }

public:
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *d = acpiDevice(provider);
        if (!d || !IOService::start(provider)) return false;
        if (!(lock = IOLockAlloc())) { IOLog("AnathemaEC: no lock, not started\n"); IOService::stop(provider); return false; }
        dataPort = 0x62;
        commandPort = 0x66;
        OSObject *o = evaluate(d, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            ec_ports((const uint8_t *)crs->getBytesNoCopy(), crs->getLength(), &dataPort, &commandPort);
        OSSafeReleaseNULL(o);
        ports = EcPorts{this, portIn, portOut, portDelay, dataPort, commandPort};
        device = d;
        IOReturn r = d->registerAddressSpaceHandler(kIOACPIAddressSpaceIDEmbeddedController, handle, this, 0);
        IOLog("AnathemaEC: ports 0x%x/0x%x, address space handler 0x%x\n", dataPort, commandPort, r);
        if (r != kIOReturnSuccess) { IOService::stop(provider); return false; }
        // tell the AML the space is there: many firmwares test this flag before touching the controller
        OSObject *args[2] = {OSNumber::withNumber(3, 32), OSNumber::withNumber(1, 32)};
        OSObject *res = evaluate(d, "_REG", args, 2);
        OSSafeReleaseNULL(res);
        OSSafeReleaseNULL(args[0]);
        OSSafeReleaseNULL(args[1]);
        registerService();
        startQueries();
        return true;
    }
    void free() override {
        if (lock) IOLockFree(lock);
        lock = nullptr;
        IOService::free();
    }
};
OSDefineMetaClassAndStructors(AnathemaEC, IOService)

// ---------------------------------------------------------------- battery

// the class name is the point: powerd and tools look the power source up as AppleSmartBattery
class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)
    const OSSymbol *updateTime;
    void number(const char *key, uint64_t v) {
        if (OSNumber *n = OSNumber::withNumber(v, 32)) { setProperty(key, n); n->release(); }
    }
public:
    void publish(const BatteryInfo &i, const BatteryState &s, bool online) {
        setBatteryInstalled(true);
        setExternalConnected(online);
        setExternalChargeCapable(online);
        setIsCharging(s.charging);
        setCurrentCapacity(s.percent);
        setMaxCapacity(100);
        setVoltage(s.voltage_mv);
        setAmperage(s.amperage_ma);
        setCycleCount(i.cycles);
        setTimeRemaining(s.minutes < 0 ? 0 : s.minutes);
        setAtCriticalLevel(s.critical);
        number("AppleRawCurrentCapacity", s.current_mah);
        number("AppleRawMaxCapacity", i.full_mah);
        number("NominalChargeCapacity", i.full_mah);
        number("DesignCapacity", i.design_mah);
        number("InstantAmperage", (uint32_t)s.amperage_ma);
        number("AvgTimeToEmpty", s.discharging && s.minutes >= 0 ? s.minutes : 65535);
        number("AvgTimeToFull", s.charging && s.minutes >= 0 ? s.minutes : 65535);
        setProperty("FullyCharged", s.full ? kOSBooleanTrue : kOSBooleanFalse);
        // powerd gives no time remaining for a minute after the power source changed, and then not before it hears of
        // the battery again: with this in it every publication is news, also when nothing changed
        clock_sec_t seconds;
        clock_usec_t microseconds;
        clock_get_calendar_microtime(&seconds, &microseconds);
        if (OSNumber *n = OSNumber::withNumber(seconds, 32)) {
            if (!updateTime) updateTime = OSSymbol::withCString("UpdateTime");
            setPSProperty(updateTime, n);
            n->release();
        }
        updateStatus();
    }
    void removed(bool online) {
        setBatteryInstalled(false);
        setExternalConnected(online);
        setIsCharging(false);
        setCurrentCapacity(0);
        setAmperage(0);
        setTimeRemaining(0);
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

// There while the battery is empty: launchd starts net.summyt.anathema.battery-empty on it, which warns and shuts down.
class AnathemaBatteryEmpty : public IOService {
    OSDeclareDefaultStructors(AnathemaBatteryEmpty)
};
OSDefineMetaClassAndStructors(AnathemaBatteryEmpty, IOService)

class AnathemaBattery : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaBattery)
    // what poll() decides, and when: laptop_glue.h
    friend struct BatteryGlue;
    static Charges charges;             // the batteries poll on work loops of their own; a torn read costs one poll
    static SInt32 slots, empties;       // empties: batteries with a notice up
    BatteryGlue glue;
    AnathemaBatteryEmpty *up;

    bool value(const char *method, uint64_t *out) { return integer(device, method, out); }
    size_t package(const char *method, uint64_t *out, size_t max) { return numbers(device, method, out, max); }
    bool adapter(uint64_t *online) { return ac && integer(ac, "_PSR", online); }
    uint64_t seconds() { return uptime(); }
    void pace(unsigned ms) { hurry = ms; }
    // On the adapter a closed lid does not put a PC with another screen to sleep; on the battery it does.
    void charger(bool in) {
        enum { kIOPMSetValue = 1 << 16, kIOPMSetACAdaptorConnected = 1 << 18 };     // xnu iokit/IOKit/pwr_mgt/IOPMPrivate.h
        if (IOPMrootDomain *root = getPMRootDomain()) root->receivePowerNotification(kIOPMSetACAdaptorConnected | (in ? kIOPMSetValue : 0));
    }
    void notice(bool is) {
        if (is && !up) {
            up = OSTypeAlloc(AnathemaBatteryEmpty);
            if (up && up->init() && up->attach(this)) {
                up->start(this);
                up->registerService();
                OSIncrementAtomic(&empties);
                IOLog("AnathemaBattery: empty, time to shut down\n");
            } else OSSafeReleaseNULL(up);
        } else if (!is && up) {
            up->terminate();
            OSDecrementAtomic(&empties);
            OSSafeReleaseNULL(up);
            IOLog("AnathemaBattery: no longer empty\n");
        }
    }
    IOACPIPlatformDevice *device, *ac;
    AppleSmartBattery *source;
    bool logged;

    static bool isAdapter(IOACPIPlatformDevice *d) { return d->validateObject("_PSR") == kIOReturnSuccess; }

    void ready() override {
        ac = findDevice(isAdapter);
        if (ac) follow(ac);       // plugging it in or out changes what the battery does
    }
    void poll() override { glue.poll(*this, charges); }
    void removed(bool online) {
        // powerd goes on showing the last state: no Mac has a battery that comes out while it runs. Taking the
        // power source away does not help, the next one is then called InternalBattery-1.
        if (source) source->removed(online);
        logged = false;
        IOLog("AnathemaBattery: removed\n");
    }
    void publish(const BatteryInfo &info, const BatteryState &s, bool online) {
        bool first = !source;
        if (first) {
            source = OSTypeAlloc(AppleSmartBattery);
            if (!source || !source->init() || !source->attach(this)) { OSSafeReleaseNULL(source); return; }
            source->start(this);
        }
        source->publish(info, s, online);
        if (first) {
            // IOPSPowerSourceSupported("Battery Power") looks for builtin-battery under /product, which our device
            // tree leaves empty: without it System Information has no Battery Information section
            if (IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane)) {
                uint32_t yes = 1;
                product->setProperty("builtin-battery", &yes, sizeof(yes));
                product->release();
            }
            source->registerService();
        }
        if (!logged) {
            logged = true;
            IOLog("AnathemaBattery: %u%%, %u/%u mAh%s, %s\n", s.percent, s.current_mah, info.full_mah,
                  info.guessed ? " (by design)" : "", online ? "on ac" : "on battery");
        }
    }
    static IOReturn sleeping(OSObject *me, void *, void *, void *, void *) {
        AnathemaBattery *b = (AnathemaBattery *)me;
        b->glue.sleeps(*b);
        return kIOReturnSuccess;
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        glue = BatteryGlue();
        glue.begin(*this, OSIncrementAtomic(&slots));
        hearOfSleep(provider);
        registerService();
        run(1000, 10000, 60000);
        return true;
    }
    IOReturn message(UInt32 type, IOService *provider, void *argument) override {
        // 0x80: the state changed; 0x81: the information (another battery, another full charge)
        if (type == kIOACPIMessageDeviceNotification && argument && *(UInt32 *)argument == 0x81) glue.newInfo = true;
        return AnathemaPolled::message(type, provider, argument);
    }
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (state) again();
        else between(sleeping);
        return IOPMAckImplied;
    }
    static bool anyEmpty() { return empties > 0; }
};
OSDefineMetaClassAndStructors(AnathemaBattery, AnathemaPolled)
Charges AnathemaBattery::charges;
SInt32 AnathemaBattery::slots, AnathemaBattery::empties;

// ---------------------------------------------------------------- lid

// To the panel's AnathemaBacklight: the lid closed (argument not null) or opened.
enum { kAnathemaMessageLid = iokit_vendor_specific_msg(0x1d) };

class AnathemaLid : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaLid)
    enum { kIOPMSetValue = 1 << 16 };       // xnu iokit/IOKit/pwr_mgt/IOPMPrivate.h
    IOACPIPlatformDevice *device;
    // what poll() decides: laptop_glue.h
    friend struct LidGlue;
    LidGlue glue;
    volatile SInt32 wakes;              // counted by the power management's thread
    SInt32 wakesSeen;
    bool asleep;

    bool lid(uint64_t *open) { return integer(device, "_LID", open); }
    uint64_t seconds() { return uptime(); }
    bool batteryEmpty() { return AnathemaBattery::anyEmpty(); }

    bool external() {
        Screen screens[8] = {};
        int count = 0;
        OSDictionary *match = serviceMatching("IODisplay");
        OSIterator *it = match ? getMatchingServices(match) : nullptr;
        while (OSObject *o = it && count < 8 ? it->getNextObject() : nullptr) {
            Screen &screen = screens[count++];
            screen.builtIn = o->metaCast("IOBacklightDisplay") != nullptr;
            OSObject *property = ((IORegistryEntry *)o)->copyProperty(kIODisplayEDIDKey);
            if (OSData *edid = OSDynamicCast(OSData, property))
                screen.external = edid_external((const uint8_t *)edid->getBytesNoCopy(), edid->getLength());
            OSSafeReleaseNULL(property);
            for (IORegistryEntry *e = (IORegistryEntry *)o; e; e = e->getParentEntry(gIOServicePlane)) {
                if (e->metaCast("IONDRVFramebuffer") || e->metaCast("IOBootFramebuffer")) screen.firmware = true;
                OSObject *looked = e->copyProperty(kReportsUnplugKey);       // the driver may take it away at any time
                if (OSNumber *at = OSDynamicCast(OSNumber, looked))
                    if (monitor_seen(at->unsigned64BitValue(), uptime())) screen.unplug = true;
                OSSafeReleaseNULL(looked);
            }
        }
        OSSafeReleaseNULL(it);
        OSSafeReleaseNULL(match);
        return other_screen(screens, count);
    }
    // What the display idle timer does, now: every display goes dark, loginwindow locks if the user's settings say so.
    // Until it lights again, by a key or by us.
    void darken(bool dark) {
        IOService *wrangler = nullptr;
        if (OSDictionary *match = serviceMatching("IODisplayWrangler")) {
            wrangler = copyMatchingService(match);
            match->release();
        }
        OSDictionary *request = wrangler ? OSDictionary::withCapacity(1) : nullptr;
        // a number: for so many ms nothing lights it, since a lid touches keys and pad when it closes. 15 s is the most
        // IOGraphics grants. false: light, and forget the rest of them.
        OSNumber *hold = OSNumber::withNumber(15000, 32);
        if (request && hold) {
            request->setObject("IORequestIdle", dark ? (OSObject *)hold : kOSBooleanFalse);
            IOReturn r = wrangler->setProperties(request);
            IOLog("AnathemaLid: display %s, 0x%x\n", dark ? "off" : "on", r);
        }
        OSSafeReleaseNULL(hold);
        OSSafeReleaseNULL(request);
        OSSafeReleaseNULL(wrangler);
        panel(dark);
    }
    // On the firmware's screen "display off" stops nothing: the panel goes on showing the last picture.
    void panel(bool dark) {
        OSDictionary *match = serviceMatching("AnathemaBacklight");
        IOService *b = match ? copyMatchingService(match) : nullptr;
        if (b) messageClient(kAnathemaMessageLid, b, (void *)(uintptr_t)dark);
        OSSafeReleaseNULL(b);
        OSSafeReleaseNULL(match);
    }
    unsigned long screenPower() {               // IODisplayWrangler.cpp: 0 and 1 are dark
        unsigned long power = 0;
        if (OSDictionary *match = serviceMatching("IODisplayWrangler")) {
            if (IOService *wrangler = copyMatchingService(match)) {
                power = wrangler->getPowerState();
                wrangler->release();
            }
            match->release();
        }
        return power;
    }

    void poll() override {
        if (wakes != wakesSeen) { wakesSeen = wakes; glue.woke(); }
        glue.poll(*this);
    }
    void root(RootWord word, bool closed) {
        setProperty("AppleClamshellState", closed ? kOSBooleanTrue : kOSBooleanFalse);
        IOPMrootDomain *root = getPMRootDomain();
        if (root && word != kRootNotTold) {
            // IOGraphics waits for this resource (IOFramebuffer.cpp, clamshellHandler) and only then tells the root domain
            // that a closed lid may sleep the machine (kIOPMEnableClamshell); without it the lid never counts
            publishResource(kAppleClamshellStateKey, closed ? kOSBooleanTrue : kOSBooleanFalse);
            // with kIOPMSetValue somebody opened it, which counts as the user and lights the display; without, it is open
            root->receivePowerNotification(word == kRootClosed ? kIOPMClamshellClosed
                                                               : kIOPMClamshellOpened | (word == kRootOpened ? kIOPMSetValue : 0));
        } else if (root) {
            // What the root domain would publish and tell its clients, without it taking part: it sleeps on a closed lid.
            // kIOPMDisableClamshell does not hold it back, since IOGraphics turns that off again for a built-in display.
            root->setProperty("AppleClamshellState", closed ? kOSBooleanTrue : kOSBooleanFalse);
            root->setProperty("AppleClamshellCausesSleep", kOSBooleanFalse);
            root->messageClients(kIOPMMessageClamshellStateChange, (void *)(uintptr_t)(closed ? kClamshellStateBit : 0));
        }
        IOLog("AnathemaLid: lid %s%s\n", closed ? "closed" : "open", closed && word == kRootNotTold ? ", not for sleep" : "");
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        glue = LidGlue();
        glue.begin(*this);
        hearOfSleep(provider);
        registerService();
        run(1000, 1000, 0);
        return true;
    }
    // the lid may have moved during the sleep, and the root domain wants to hear where it is after every wake
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (state && asleep) { OSIncrementAtomic(&wakes); again(); }
        asleep = state == 0;
        return IOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(AnathemaLid, AnathemaPolled)

// ---------------------------------------------------------------- brightness keys

// The firmware only says that a key was pressed. Sent on as the keyboard usages macOS knows, so that it moves the
// brightness itself, with its usual picture on the screen.
class AnathemaHotKeys : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaHotKeys)
public:
    enum { kBrightnessUp = 1, kBrightnessDown = 2, kPower = 4, kSleep = 8 };
    static constexpr uint8_t kDescriptor[] = {
        0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,                                     // a keyboard, so that it is one to macOS
        0x05, 0x0c, 0x15, 0x00, 0x25, 0x01, 0x09, 0x6f, 0x09, 0x70,             // consumer: brightness up, down
        0x09, 0x30, 0x09, 0x32,                                                 // power, sleep
        0x75, 0x01, 0x95, 0x04, 0x81, 0x02, 0x95, 0x04, 0x81, 0x01, 0xc0,
    };
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        *descriptor = IOBufferMemoryDescriptor::withBytes(kDescriptor, sizeof(kDescriptor), kIODirectionOut);
        return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    OSString *newTransportString() const override { return OSString::withCString("ACPI"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Anathema"); }
    OSString *newProductString() const override { return OSString::withCString("Laptop Hot Keys"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x1209, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0xa703, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x41435049, 32); }
    void hold(uint8_t keys) {           // until the next call
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(&keys, 1, kIODirectionOut);
        if (d) { handleReport(d, kIOHIDReportTypeInput, 0); d->release(); }
    }
    void press(uint8_t keys) { hold(keys); hold(0); }
    static AnathemaHotKeys *publish(IOService *on) {
        AnathemaHotKeys *h = OSTypeAlloc(AnathemaHotKeys);
        if (h && h->init()) {
            h->setProperty("HIDDefaultBehavior", "");       // what 27's IOHIDEventDriver matches
            if (h->attach(on)) {
                if (h->start(on)) { h->registerService(); return h; }
                h->detach(on);
            }
        }
        OSSafeReleaseNULL(h);
        return nullptr;
    }
};
constexpr uint8_t AnathemaHotKeys::kDescriptor[];
OSDefineMetaClassAndStructors(AnathemaHotKeys, IOHIDDevice)

// ---------------------------------------------------------------- the buttons of the case: buttons.h

class AnathemaButtons : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaButtons)
    enum { kEvery = 250 };          // ms. A press latches, so none is lost in between
    FixedButtons buttons;
    ButtonHold held;
    AnathemaHotKeys *keys;
    bool asleep;
    volatile bool fresh;            // just started or woken: what is latched is old

protected:
    void poll() override {
        if (asleep) return;
        if (fresh) { fresh = false; buttons.woke(*this); if (held.letGo()) tell(); return; }
        const uint16_t pressed = buttons.poll(*this);
        if (held.tick(pressed, kEvery, canSleep())) tell();
        if (!pressed) return;
        IOLog("AnathemaButtons:%s%s pressed\n", pressed & kButtonPower ? " power" : "", pressed & kButtonSleep ? " sleep" : "");
    }
    void tell() { keys->hold((held.down & kButtonPower ? AnathemaHotKeys::kPower : 0) | (held.down & kButtonSleep ? AnathemaHotKeys::kSleep : 0)); }
    // the question IOPMrootDomain asks; no answer: another platform driver, take it that it can
    bool canSleep() {
        IOService *platform = getPlatform();
        return platform->callPlatformFunction("IOPMSetSleepSupported", false, nullptr, nullptr, nullptr, nullptr) != kIOReturnNotReady;
    }
public:
    uint16_t in(uint16_t port) { return inw_(port); }
    void out(uint16_t port, uint16_t value) { outw_(port, value); }

    bool start(IOService *provider) override {
        uint32_t wanted = 1;
        bootArg("anbuttons", &wanted);
        OSDictionary *tables = wanted ? OSDynamicCast(OSDictionary, getPlatform()->getProperty("ACPI Tables")) : nullptr;
        OSData *fadt = tables ? OSDynamicCast(OSData, tables->getObject("FACP")) : nullptr;
        buttons = FixedButtons();
        held = ButtonHold();
        if (!fadt || !buttons.take((const uint8_t *)fadt->getBytesNoCopy(), fadt->getLength())) return false;
        if (!AnathemaPolled::start(provider)) return false;
        keys = AnathemaHotKeys::publish(this);
        if (!keys) { IOService::stop(provider); return false; }
        fresh = true;
        setProperty("AnathemaButtons", buttons.has, 16);
        hearOfSleep(provider);
        registerService();
        run(1000, kEvery, kEvery);
        return true;
    }
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (state && asleep) fresh = true;
        asleep = state == 0;
        if (state) again();
        return IOPMAckImplied;
    }
    void free() override { OSSafeReleaseNULL(keys); AnathemaPolled::free(); }
};
OSDefineMetaClassAndStructors(AnathemaButtons, AnathemaPolled)

// ---------------------------------------------------------------- backlight

// What IOGraphics (its published source) wants of a laptop: a service named "backlight" before the first framebuffer is
// opened, a framebuffer that says its connection is built in (AnathemaFB does, for the display adapter named in
// AnathemaPanelAdapter), and then, below "backlight", the IODisplayParameterHandler that makes the display's
// "brightness" parameter: here the panel's _BCL/_BCM/_BQC. It also makes the "dsyp" one (the display's power: off, dimmed,
// on): without it IOGraphics takes brightness for that, on a scale of 255, and the panel wakes up at a quarter.
//
// The slider (and macOS's own answer to a brightness key) comes in two steps, seen in 26C62: corebrightnessd asks with
// "brightness-probe" = the slider's place, reads "linear-brightness-probe" = the light that would be, and only then sets
// "linear-brightness" to that. Without an answer it sets nothing and the panel stays. Our two scales are the same one: the
// firmware's levels are steps for the eye already. A question must not move the panel.
enum { kBrightnessRange = 1024, kBrightnessStep = kBrightnessRange / 16 };
// The level kept from the last session is never given back darker than this: the login window has to be seen.
enum { kBrightnessAtLogin = kBrightnessRange / 5 };
#define kLevelKey "AnathemaBrightnessLevel"

class AnathemaBacklight : public IODisplayParameterHandler {
    OSDeclareDefaultStructors(AnathemaBacklight)
    IOACPIPlatformDevice *output;       // the firmware's way to set the light
    IOService *light;                   // or, where it has none, the display driver's (panel_call.h)
    IODisplay *display;
    AnathemaHotKeys *keys;
    uint64_t levels[103];       // [0] and [1] are the defaults on AC and on battery
    size_t count;
    uint32_t value;             // 0..kBrightnessRange, as last set or read
    uint32_t asked;             // the last "brightness-probe"
    bool macSets;               // macOS sets the light itself: a key is only passed on
    uint32_t power;             // kIODisplayPowerState...
    bool chosen;                // somebody has set the light since the start: too late to give back the last session's

    void range(uint64_t *min, uint64_t *max) {
        *min = ~0ull; *max = 0;
        for (size_t i = 2; i < count; i++) {
            if (levels[i] > *max) *max = levels[i];
            if (levels[i] < *min) *min = levels[i];
        }
    }
    void set(uint32_t v) {
        value = v > kBrightnessRange ? kBrightnessRange : v;
        chosen = true;
        apply();
        tell();
    }
    // For the helper that keeps the level over a restart (a property and a message, it writes the file).
    void tell() {
        setProperty(kLevelKey, value, 32);
        messageClients(kIOMessageServicePropertyChange);
    }
    void apply() {
        uint64_t min, max, best = levels[2];
        range(&min, &max);
        uint32_t shown = power == kIODisplayPowerStateOff ? 0 : power == kIODisplayPowerStateMinUsable ? value / 2 : value;
        uint64_t want = min + ((max - min) * shown + kBrightnessRange / 2) / kBrightnessRange;
        // the lowest level is a dark panel on many laptops: while the display is on nothing under 4 % of the highest
        uint64_t least = max;
        for (size_t i = 2; i < count; i++) if (levels[i] * 25 >= max && levels[i] < least) least = levels[i];
        if (power != kIODisplayPowerStateOff) best = max;
        for (size_t i = 2; i < count; i++) {
            if (power != kIODisplayPowerStateOff && levels[i] < least) continue;
            uint64_t a = levels[i] > want ? levels[i] - want : want - levels[i];
            uint64_t b = best > want ? best - want : want - best;
            if (a < b) best = levels[i];
        }
        if (light) {
            if (power == kIODisplayPowerStateOff) best = kPanelLightOff;
            if (ask(kPanelLightSet, (uint32_t)best) != kIOReturnSuccess) return;
        } else {
            OSObject *arg = OSNumber::withNumber(best, 32);
            OSObject *result = evaluate(output, "_BCM", &arg, 1);
            OSSafeReleaseNULL(result);
            OSSafeReleaseNULL(arg);
        }
        setProperty("AnathemaBrightness", best == kPanelLightOff ? 0 : best, 32);
    }
    IOReturn ask(uintptr_t what, uint32_t level = 0, uint32_t *out = nullptr) {
        return light->callPlatformFunction(kPanelLightCall, false, (void *)what, (void *)(uintptr_t)level, out, nullptr);
    }
    void read() {
        uint64_t min, max, now;
        range(&min, &max);
        if (light) {
            uint32_t l = 0;
            if (ask(kPanelLightGet, 0, &l) != kIOReturnSuccess) return;
            now = l;
        } else if (!integer(output, "_BQC", &now)) return;
        if (now < min || now > max || max == min) return;
        value = (uint32_t)(((now - min) * kBrightnessRange + (max - min) / 2) / (max - min));
        setProperty("AnathemaBrightness", now, 32);
    }
    const OSSymbol *brightnessKey, *powerKey, *linearKey, *askKey, *answerKey;
    void publish() {
        if (!display) return;
        OSDictionary *old = OSDynamicCast(OSDictionary, display->getProperty(kIODisplayParametersKey));
        OSDictionary *all = old ? OSDictionary::withDictionary(old) : OSDictionary::withCapacity(2);
        if (!all) return;
        const struct { const OSSymbol *key; uint32_t now; } ours[] = {
            {brightnessKey, value}, {linearKey, value}, {askKey, asked}, {answerKey, asked} };
        for (auto &o : ours) {
            all->removeObject(o.key);           // a copy of the dictionary still shares what is in it
            IODisplay::addParameter(all, o.key, 0, kBrightnessRange);
            IODisplay::setParameter(all, o.key, o.now);
        }
        IODisplay::addParameter(all, powerKey, kIODisplayPowerStateOff, kIODisplayPowerStateOn);
        IODisplay::setParameter(all, powerKey, power);
        display->setProperty(kIODisplayParametersKey, all);
        all->release();
    }
    void step(int by, uint8_t pressed) {
        if (!display || !macSets || !keys) {
            if (light && power == kIODisplayPowerStateOn) read();       // nobody tells when the firmware has set it
            int v = (int)value + by;
            set(v < 0 ? 0 : (uint32_t)v);
            publish();
        }
        if (keys) keys->press(pressed);
    }
    static IOReturn notified(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t) {
        AnathemaBacklight *self = (AnathemaBacklight *)target;
        if (type != kIOACPIMessageDeviceNotification || !argument) return kIOReturnSuccess;
        switch (*(UInt32 *)argument) {
        case 0x86: self->step(kBrightnessStep, AnathemaHotKeys::kBrightnessUp); break;
        case 0x87: self->step(-kBrightnessStep, AnathemaHotKeys::kBrightnessDown); break;
        default:   if (self->power == kIODisplayPowerStateOn) { self->read(); self->publish(); } break;  // set by the firmware
        }
        return kIOReturnSuccess;
    }

public:
    // one of the two; the caller's reference is ours now, also if this fails
    bool startPanel(IOService *provider, IOACPIPlatformDevice *panel, IOService *driver = nullptr) {
        output = panel;
        light = driver;
        brightnessKey = OSSymbol::withCString(kIODisplayBrightnessKey);
        powerKey = OSSymbol::withCString(kIODisplayPowerStateKey);
        linearKey = OSSymbol::withCString(kIODisplayLinearBrightnessKey);
        askKey = OSSymbol::withCString(kIODisplayBrightnessProbeKey);
        answerKey = OSSymbol::withCString(kIODisplayLinearBrightnessProbeKey);
        if (!brightnessKey || !powerKey || !linearKey || !askKey || !answerKey) return false;
        if (light) {
            count = 103;
            for (size_t i = 0; i < count; i++) levels[i] = i < 2 ? 100 : i - 2;
        } else {
            count = numbers(output, "_BCL", levels, 103);
        }
        if (count < 4 || !start(provider)) return false;
        value = kBrightnessRange;
        if (output && output->validateObject("_BQC") == kIOReturnNotFound) {
            auto *adapter = findDevice([](IOACPIPlatformDevice *d) {
                return d->validateObject("_PSR") == kIOReturnSuccess;
            });
            uint64_t online = 0;
            if (adapter && integer(adapter, "_PSR", &online) && online <= 1)
                value = initial_brightness(levels, count, online != 0, kBrightnessRange);
            OSSafeReleaseNULL(adapter);
        }
        power = kIODisplayPowerStateOn;
        read();
        asked = value;
        keys = AnathemaHotKeys::publish(this);
        if (output) output->registerInterest(gIOGeneralInterest, notified, this);
        IOLog("AnathemaBacklight: %zu levels, now %u/%u\n", count - 2, value, kBrightnessRange);
        registerService();
        return true;
    }
    void free() override {
        OSSafeReleaseNULL(brightnessKey);
        OSSafeReleaseNULL(powerKey);
        OSSafeReleaseNULL(linearKey);
        OSSafeReleaseNULL(askKey);
        OSSafeReleaseNULL(answerKey);
        OSSafeReleaseNULL(output);
        OSSafeReleaseNULL(light);
        OSSafeReleaseNULL(keys);
        IODisplayParameterHandler::free();
    }
    bool setDisplay(IODisplay *d) override {
        display = d;
        if (!d) macSets = false;
        else messageClients(kIOMessageServicePropertyChange);   // the helper: macOS's slider starts at 100 %, wherever we are
        return true;
    }
    // A built-in display's power comes through "dsyp"; without one (the firmware's screen) nobody else turns the panel off.
    IOReturn message(UInt32 type, IOService *provider, void *argument) override {
        if (type != kAnathemaMessageLid) return IODisplayParameterHandler::message(type, provider, argument);
        if (display) return kIOReturnSuccess;
        power = argument ? kIODisplayPowerStateOff : kIODisplayPowerStateOn;
        apply();
        IOLog("AnathemaBacklight: panel %s with the lid\n", argument ? "off" : "on");
        return kIOReturnSuccess;
    }
    bool doIntegerSet(OSDictionary *, const OSSymbol *name, UInt32 v) override {
        if (name == powerKey) { power = v; apply(); return true; }
        if (name == askKey) { asked = v > kBrightnessRange ? kBrightnessRange : v; publish(); return true; }
        if (name != brightnessKey && name != linearKey) return false;
        if (name == linearKey) macSets = true;
        set(v);
        publish();
        return true;
    }
    bool doDataSet(const OSSymbol *, OSData *) override { return false; }
    bool doUpdate() override { publish(); return true; }
    // without a display: IORegistryEntrySetCFProperty(service, CFSTR("AnathemaBrightness"), percent)
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *d = OSDynamicCast(OSDictionary, properties);
        if (OSNumber *kept = d ? OSDynamicCast(OSNumber, d->getObject(kLevelKey)) : nullptr) {
            uint32_t v = kept->unsigned32BitValue();
            if (v > kBrightnessRange) return kIOReturnBadArgument;
            if (chosen) return kIOReturnBusy;
            set(v < kBrightnessAtLogin ? (uint32_t)kBrightnessAtLogin : v);
            publish();
            return kIOReturnSuccess;
        }
        OSNumber *n = d ? OSDynamicCast(OSNumber, d->getObject("AnathemaBrightness")) : nullptr;
        if (!n) return kIOReturnUnsupported;
        uint32_t percent = n->unsigned32BitValue();
        set((percent > 100 ? 100 : percent) * kBrightnessRange / 100);
        publish();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(AnathemaBacklight, IODisplayParameterHandler)

class AnathemaPanel : public IOService {
    OSDeclareDefaultStructors(AnathemaPanel)
public:
    bool terminate(IOOptionBits) override { return false; }
    static bool hasBrightness(IOACPIPlatformDevice *d) {
        return d->validateObject("_BCL") == kIOReturnSuccess && d->validateObject("_BCM") == kIOReturnSuccess;
    }
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *panel = findDevice(hasBrightness);
        if (!panel || !IOService::start(provider)) { OSSafeReleaseNULL(panel); return false; }
        // the display adapter is the parent in the namespace; its _ADR is the device and function on PCI bus 0
        IORegistryEntry *adapter = panel->copyParentEntry(IORegistryEntry::getPlane("IOACPIPlane"));
        if (OSObject *address = adapter ? adapter->getProperty("_ADR") : nullptr) setProperty("AnathemaPanelAdapter", address);
        OSSafeReleaseNULL(adapter);
        AnathemaBacklight *b = OSTypeAlloc(AnathemaBacklight);
        if (!b || !b->init() || !b->attach(this)) {
            OSSafeReleaseNULL(b);
            panel->release();
            IOService::stop(provider);
            return false;
        }
        if (!b->startPanel(this, panel)) { b->detach(this); b->release(); IOService::stop(provider); return false; }
        setName("backlight");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaPanel, IOService)

// The firmware's tables offer no brightness, but the display driver has found the panel's own PWM (AnathemaFB's panel_light.cpp).
// Below that driver, so it leaves with it.
class AnathemaPanelDirect : public IOService {
    OSDeclareDefaultStructors(AnathemaPanelDirect)
public:
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *acpi = findDevice(AnathemaPanel::hasBrightness);
        const bool firmware = acpi != nullptr;
        OSSafeReleaseNULL(acpi);
        if (firmware || !IOService::start(provider)) return false;
        AnathemaBacklight *b = OSTypeAlloc(AnathemaBacklight);
        if (!b || !b->init() || !b->attach(this)) { OSSafeReleaseNULL(b); IOService::stop(provider); return false; }
        provider->retain();
        bool ok = provider->callPlatformFunction(kPanelLightCall, false, (void *)(uintptr_t)kPanelLightTake, nullptr, nullptr, nullptr) == kIOReturnSuccess;
        if (!ok) provider->release();
        else ok = b->startPanel(this, nullptr, provider);
        if (!ok) { b->detach(this); b->release(); IOService::stop(provider); return false; }
        b->release();
        if (OSObject *address = provider->getProperty("AnathemaPanelAdapter")) setProperty("AnathemaPanelAdapter", address);
        setName("backlight");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaPanelDirect, IOService)
