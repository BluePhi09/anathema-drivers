// AnathemaPlatform: what a PC laptop keeps behind ACPI.
//   AnathemaEC        PNP0C09  serves the embedded controller's address space to the firmware's AML
//   AnathemaBattery   PNP0C0A  publishes an AppleSmartBattery power source for powerd and the menu bar
//   AnathemaLid       PNP0C0D  reports the lid switch to the root domain, which may sleep the machine (boot-arg anlid_sleep=0: it does not)
//   AnathemaASUSWMI   PNP0C14   ASUS's WMI device (_UID ATK): Fn key codes, the keyboard backlight
//   AnathemaBacklight          the panel's _BCL/_BCM/_BQC as its display's brightness parameter, and its keys
// They follow the firmware's Notify()s. Without ACPI events (boot-arg anacpi_events) they poll, and on a machine with an
// embedded controller they do both: its firmware sends most Notify()s from the controller's query methods (_Qxx), which
// AnathemaEC runs when the controller raises an event (SCI_EVT; it looks every 100 ms on ASUS firmware; on any other only with
// boot-arg anec_query=<ms>; 0: off).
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
#include "ec_query.h"
#include "edp_backlight.h"
#include "hotkeys.h"
#include "asus_wmi.h"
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

/* The DSDT's OEM ID, from the platform's "ACPI Tables" (asus_firmware in asus_wmi.h) */
static bool asusMachine(void) {
    static int is = -1;
    if (is < 0) {
        IOService *platform = IOService::getPlatform();
        OSObject *o = platform ? platform->copyProperty("ACPI Tables") : nullptr;
        OSDictionary *tables = OSDynamicCast(OSDictionary, o);
        OSData *dsdt = tables ? OSDynamicCast(OSData, tables->getObject("DSDT")) : nullptr;
        is = dsdt && asus_firmware((const uint8_t *)dsdt->getBytesNoCopy(), dsdt->getLength());
        OSSafeReleaseNULL(o);
    }
    return is == 1;
}

// ---------------------------------------------------------------- base: read the firmware again when it says so

class AnathemaPolled : public IOService {
    OSDeclareAbstractStructors(AnathemaPolled)
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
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
        if (p->period) p->timer->setTimeoutMS(p->period);
    }
protected:
    virtual void poll() = 0;
    virtual void ready() {}         // once, before the first poll: every device of the namespace exists by now
    void again() { if (timer) timer->setTimeoutMS(1); }
    // `polling`: how often, in ms, where notifications are missing (an embedded controller, or no ACPI events)
    // and `anyway` what any machine does (0: nothing)
    bool run(UInt32 first, UInt32 polling, UInt32 anyway) {
        every = polling;
        period = anyway;
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
        timer->setTimeoutMS(first);
        return true;
    }
    static IOReturn interested(void *target, void *, UInt32 type, IOService *, void *, vm_size_t) {
        if (type == kIOACPIMessageDeviceNotification) ((AnathemaPolled *)target)->again();
        return kIOReturnSuccess;
    }
    // notifications of another device than the provider
    void follow(IOService *other) { other->registerInterest(gIOGeneralInterest, interested, this); }
public:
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

static void postHotKey(IOService *on, HotKey key);      // after AnathemaHotKeys
static bool hotKeysOn(void);

class AnathemaEC : public IOService {
    OSDeclareDefaultStructors(AnathemaEC)
    IOLock *lock;
    uint16_t dataPort, commandPort;
    int failures;
    // the protocol itself is in ec_query.h (host-tested against a model of the controller); these are its ports
    EcPorts ports;
    static uint8_t portIn(void *, uint16_t port) { return inb_(port); }
    static void portOut(void *, uint16_t port, uint8_t value) { outb_(port, value); }
    static void portDelay(void *, unsigned us) { IODelay(us); }
    void setPorts() { ports = EcPorts{this, portIn, portOut, portDelay, dataPort, commandPort}; }

    bool wait(uint8_t mask, uint8_t want) { return ec_wait(&ports, mask, want); }
    bool inputFree() { return wait(EC_IBF, 0); }
    bool outputReady() { return wait(EC_OBF, EC_OBF); }
    bool access(uint8_t address, uint8_t *value, bool write) { return ec_access(&ports, address, value, write); }

    // ---- events: the controller's SCI_EVT, answered with a query and the firmware's _Qxx for it
    IOACPIPlatformDevice *device;
    IOWorkLoop *queryLoop;
    IOTimerEventSource *queryTimer;
    uint32_t queryPeriod, trace, logged, queryFailures;
    uint64_t queries;
    uint8_t seen[256];          // how often each query came in, for the log
    void runQuery(uint8_t query) {
        char name[5];
        ec_query_method(query, name);
        // F7 on an ASUS laptop: the firmware's _Q11 types LeftWin+P into the keyboard controller, which macOS takes for Cmd+P. Not run, the
        // AirPlay key is sent instead (anahotkeys=0 runs it as before)
        if (asusMachine() && hk_ec_skips_aml(query) && hotKeysOn()) {
            queries++;
            postHotKey(this, hk_from_ec_query(query));
            if (trace || seen[query] < 4) IOLog("AnathemaEC: event 0x%02x, %s not run (it types Win+P): AirPlay key sent\n", query, name);
            if (seen[query] < 255) seen[query]++;
            setProperty("AnathemaECQueries", queries, 64);
            setProperty("AnathemaECLastQuery", query, 32);
            return;
        }
        // a query without a method (UM5606WA: 0xd0, every second or so from some point on) is what Windows ignores too:
        // no AML to run, and a line in the log for the first few only
        bool has = device->validateObject(name) == kIOReturnSuccess;
        IOReturn r = has ? device->evaluateObject(name) : kIOReturnNotFound;
        queries++;
        uint8_t n = seen[query] < 255 ? ++seen[query] : 255;
        // the first four of each query on every boot (a repeating one would fill the log), every one with anec_trace=1
        if (trace || n <= 4) {
            logged++;
            IOLog("AnathemaEC: event 0x%02x, %s%s: 0x%x%s\n", query, name, has ? "" : " (no such method)", r,
                  !trace && n == 4 ? " (not logged again)" : "");
        }
        setProperty("AnathemaECQueries", queries, 64);
        setProperty("AnathemaECLastQuery", query, 32);
    }
    static void queryFired(OSObject *owner, IOTimerEventSource *) {
        AnathemaEC *ec = (AnathemaEC *)owner;
        // a few in a row: the firmware queues several at once (plugging in the adapter: _QA0, then the battery's)
        for (int n = 0; n < 16; n++) {
            uint8_t query = 0;
            IOLockLock(ec->lock);
            int r = ec_query(&ec->ports, &query);
            IOLockUnlock(ec->lock);
            if (r < 0) {
                if (ec->queryFailures++ < 8)
                    IOLog("AnathemaEC: query timed out (status 0x%02x)\n", inb_(ec->commandPort));
                break;
            }
            if (r == 0) break;
            ec->runQuery(query);       // not under the lock: the method reads and writes the controller through handle()
        }
        ec->queryTimer->setTimeoutMS(ec->queryPeriod);
    }
    void startQueries() {
        uint32_t ms = 0;
        bool given = PE_parse_boot_argn("anec_query", &ms, sizeof(ms));
        queryPeriod = ec_query_period(given, ms, asusMachine());
        trace = 0;
        PE_parse_boot_argn("anec_trace", &trace, sizeof(trace));
        if (!queryPeriod) { IOLog("AnathemaEC: events not queried (%s)\n", given ? "anec_query=0" : "not ASUS firmware: anec_query=<ms> turns it on"); return; }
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
        for (UInt32 i = 0; i < (bitWidth + 7) / 8; i++)
            if (!ec->access((uint8_t)(address.addr64 + i), bytes + i, write)) {
                if (ec->failures++ < 8)
                    IOLog("AnathemaEC: %s 0x%02llx timed out (status 0x%02x)\n", write ? "write" : "read",
                          address.addr64 + i, inb_(ec->commandPort));
                r = kIOReturnTimeout;
                break;
            }
        IOLockUnlock(ec->lock);
        return r;
    }

public:
    // IOKit tells every service when the system is going down (leaf to root); log it for the halt path (kprintf: the log
    // must show how far a shutdown got), and change nothing
    void systemWillShutdown(IOOptionBits specifier) override {
        kprintf("AnathemaEC: systemWillShutdown(%#x) after %llu queries\n", (unsigned)specifier, (unsigned long long)queries);
        IOService::systemWillShutdown(specifier);
    }
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *d = acpiDevice(provider);
        if (!d || !IOService::start(provider) || !(lock = IOLockAlloc())) return false;
        dataPort = 0x62;
        commandPort = 0x66;
        OSObject *o = evaluate(d, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            ec_ports((const uint8_t *)crs->getBytesNoCopy(), crs->getLength(), &dataPort, &commandPort);
        OSSafeReleaseNULL(o);
        setPorts();
        device = d;
        IOReturn r = d->registerAddressSpaceHandler(kIOACPIAddressSpaceIDEmbeddedController, handle, this, 0);
        IOLog("AnathemaEC: ports 0x%x/0x%x, address space handler 0x%x\n", dataPort, commandPort, r);
        if (r != kIOReturnSuccess) return false;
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

class AnathemaBattery : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaBattery)
    IOACPIPlatformDevice *device, *adapter;
    AppleSmartBattery *source;
    BatteryInfo info;
    bool haveInfo, newInfo, logged, psrBroken;
    uint8_t psrFails;
    uint64_t lastBst;
    int lastOnline;

    static bool isAdapter(IOACPIPlatformDevice *d) { return d->validateObject("_PSR") == kIOReturnSuccess; }

    void ready() override {
        adapter = findDevice(isAdapter);
        if (adapter) follow(adapter);       // plugging it in or out changes what the battery does
    }
    void poll() override {
        uint64_t status = 0;
        uint64_t n[24];
        if (integer(device, "_STA", &status) && !(status & 0x10)) {       // slot empty
            if (source && source->batteryInstalled()) {
                // powerd goes on showing the last state: no Mac has a battery that comes out while it runs. Taking the
                // power source away does not help, the next one is then called InternalBattery-1.
                uint64_t online = 1;
                if (adapter) integer(adapter, "_PSR", &online);
                source->removed(online);
                IOLog("AnathemaBattery: removed\n");
            }
            haveInfo = logged = false;
            return;
        }
        if (!haveInfo || newInfo) {
            newInfo = false;
            size_t c = numbers(device, "_BIX", n, 24);
            haveInfo = c && battery_info(n, c, 1, &info);
            if (!haveInfo) {
                c = numbers(device, "_BIF", n, 24);
                haveInfo = c && battery_info(n, c, 0, &info);
            }
            if (!haveInfo) return;
        }
        uint64_t online = 0;
        bool knowAC = false;
        if (adapter && !psrBroken) {
            knowAC = integer(adapter, "_PSR", &online);
            if (knowAC) psrFails = 0;
            else if (++psrFails >= 2) {         // there, but it does not run (UM5606WA): the battery's own state says it
                psrBroken = true;
                IOLog("AnathemaBattery: AC _PSR unavailable, using _BST discharging state\n");
            }
        }
        BatteryState s;
        size_t c = numbers(device, "_BST", n, 4);
        if (!knowAC && c >= 1) online = (n[0] & 1) == 0;
        if (!battery_state(n, c, &info, (int)online, &s)) return;
        if (!knowAC) online = !s.discharging;
        if (!source) {
            source = OSTypeAlloc(AppleSmartBattery);
            if (!source || !source->init() || !source->attach(this)) { OSSafeReleaseNULL(source); return; }
            source->start(this);
            source->publish(info, s, online);
            source->registerService();
        } else {
            source->publish(info, s, online);
        }
        if (!logged || n[0] != lastBst || (int)online != lastOnline) {      // the first reading and every change of state
            logged = true;
            lastBst = n[0];
            lastOnline = (int)online;
            IOLog("AnathemaBattery: %u%%, %u/%u mAh, %s (bst=0x%llx chg=%d dis=%d rate=%llu)\n", s.percent, s.current_mah,
                  info.full_mah, online ? "on ac" : "on battery", (unsigned long long)n[0], (int)s.charging, (int)s.discharging,
                  (unsigned long long)(c >= 2 ? n[1] : 0));
        }
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        registerService();
        return run(1000, 3000, 60000);          // the menu bar follows the adapter within 3 s
    }
    IOReturn message(UInt32 type, IOService *provider, void *argument) override {
        // 0x80: the state changed; 0x81: the information (another battery, another full charge)
        if (type == kIOACPIMessageDeviceNotification && argument && *(UInt32 *)argument == 0x81) newInfo = true;
        return AnathemaPolled::message(type, provider, argument);
    }
};
OSDefineMetaClassAndStructors(AnathemaBattery, AnathemaPolled)

// ---------------------------------------------------------------- lid

class AnathemaLid : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaLid)
    enum { kIOPMSetValue = 1 << 16 };       // xnu iokit/IOKit/pwr_mgt/IOPMPrivate.h
    IOACPIPlatformDevice *device;
    int closed;
    bool maySleep, woke, asleep;

    void poll() override {
        uint64_t open = 1;
        if (!integer(device, "_LID", &open)) return;
        int now = open == 0;
        bool opened = closed == 1 && !now, said = !woke && now == closed;
        woke = false;
        if (said) return;
        closed = now;
        setProperty("AppleClamshellState", now ? kOSBooleanTrue : kOSBooleanFalse);
        IOPMrootDomain *root = getPMRootDomain();
        if (root && maySleep) {
            // IOGraphics waits for this resource (IOFramebuffer.cpp, clamshellHandler) and only then tells the root domain
            // that a closed lid may sleep the machine (kIOPMEnableClamshell); without it the lid never counts
            publishResource(kAppleClamshellStateKey, now ? kOSBooleanTrue : kOSBooleanFalse);
            // with kIOPMSetValue somebody opened it, which counts as the user and lights the display; without, it is open
            root->receivePowerNotification(now ? kIOPMClamshellClosed : kIOPMClamshellOpened | (opened ? kIOPMSetValue : 0));
        } else if (root) {
            // What the root domain would publish and tell its clients, without it taking part: once it knows of a lid it
            // sleeps when that closes. kIOPMDisableClamshell does not hold it back, since IOGraphics turns that off
            // again for a built-in display.
            root->setProperty("AppleClamshellState", now ? kOSBooleanTrue : kOSBooleanFalse);
            root->setProperty("AppleClamshellCausesSleep", kOSBooleanFalse);
            root->messageClients(kIOPMMessageClamshellStateChange, (void *)(uintptr_t)(now ? kClamshellStateBit : 0));
        }
        IOLog("AnathemaLid: lid %s\n", now ? "closed" : "open");
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        closed = -1;
        // The root domain hears of the lid and decides whether a closed one sleeps the machine, unless boot-arg
        // anlid_sleep=0 keeps it out. Where there is no S3, macOS only turns the display off until the lid opens.
        uint32_t on = 1;
        PE_parse_boot_argn("anlid_sleep", &on, sizeof(on));
        maySleep = on;
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1, 0, 0, 0},
            {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
        };
        PMinit();
        provider->joinPMtree(this);
        registerPowerDriver(this, states, 2);
        makeUsable();
        registerService();
        return run(1000, 1000, 0);
    }
    // the lid may have moved during the sleep, and the root domain wants to hear where it is after every wake
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (state && asleep) { woke = true; again(); }
        asleep = state == 0;
        return IOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(AnathemaLid, AnathemaPolled)

// ---------------------------------------------------------------- ASUS WMI

// The firmware queues a code and does Notify (ATKD, 0xFF); _WED (0xFF) hands the codes out. Not every machine that
// matches PNP0C14 is one of these: the DSDT must be ASUS's and WMNB must be there. Codes and calls: asus_wmi.h. What this does with them: the
// keyboard backlight keys move the backlight through DEVS (0..3); the others are logged, the first 32 on every boot and
// all of them with boot-arg anasus_trace=1, so that the next ones to handle are known from a real run.
class AnathemaASUSWMI : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaASUSWMI)
    IOACPIPlatformDevice *device;
    bool kbd;
    uint32_t kbdLevel, kbdLast, trace, logged, keys;

    // WMNB (0, method, five dwords): the integer it returns, ASUS_NO_EVENT if the call failed
    uint32_t call(uint32_t method, uint32_t device_id, uint32_t value) {
        uint8_t bytes[ASUS_ARGS_LEN];
        asus_args(bytes, device_id, value);
        OSObject *args[3] = {OSNumber::withNumber((uint64_t)0, 32), OSNumber::withNumber((uint64_t)method, 32),
                             OSData::withBytes(bytes, sizeof(bytes))};
        uint32_t out = ASUS_NO_EVENT;
        if (args[0] && args[1] && args[2]) {
            OSObject *r = evaluate(device, "WMNB", args, 3);
            if (OSNumber *n = OSDynamicCast(OSNumber, r)) out = (uint32_t)n->unsigned64BitValue();
            OSSafeReleaseNULL(r);
        }
        for (OSObject *a : args) OSSafeReleaseNULL(a);
        return out;
    }
    void setKeyboard(uint32_t level) {
        call(ASUS_METHOD_DEVS, ASUS_DEVID_KBD_BACKLIGHT, asus_kbd_value(level));
        if (level) kbdLast = level;
        kbdLevel = level;
        setProperty("AnathemaKeyboardBacklight", level, 32);
    }
    void handle(uint32_t code) {
        AsusKey key = asus_key(code);
        keys++;
        if (trace || logged < 32) {
            logged++;
            IOLog("AnathemaASUSWMI: key 0x%02x (%s)\n", code & 0xff, key == ASUS_KEY_NONE ? "unknown" : key == ASUS_KEY_OTHER ? "noted" : "handled");
        }
        setProperty("AnathemaASUSLastKey", code & 0xff, 32);
        if (key == ASUS_KEY_KBD_UP || key == ASUS_KEY_KBD_DOWN || key == ASUS_KEY_KBD_TOGGLE) {
            if (kbd) setKeyboard(asus_kbd_next(kbdLevel, key, kbdLast));
        }
        // media keys, and the keys macOS has no name for (microphone F18, camera F19): the HID side of hotkeys.h
        HotKey hot = hk_from_atk(code);
        if (hot != HK_NONE && hotKeysOn()) {
            postHotKey(this, hot);
            if (trace || logged < 32) IOLog("AnathemaASUSWMI: key 0x%02x sent as hot key %d\n", code & 0xff, (int)hot);
        }
    }
    void poll() override {
        for (int n = 0; n < 16; n++) {          // a few queued at once (the firmware's queue holds 16)
            OSObject *arg = OSNumber::withNumber((uint64_t)0xFF, 32);
            OSObject *r = arg ? evaluate(device, "_WED", &arg, 1) : nullptr;
            OSSafeReleaseNULL(arg);
            OSNumber *code = OSDynamicCast(OSNumber, r);
            uint32_t v = code ? (uint32_t)code->unsigned64BitValue() : ASUS_NO_EVENT;
            OSSafeReleaseNULL(r);
            if (v == ASUS_NO_EVENT) break;
            handle(v);
        }
    }
public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !asusMachine() || device->validateObject("WMNB") != kIOReturnSuccess || !AnathemaPolled::start(provider)) return false;
        trace = logged = keys = 0;
        PE_parse_boot_argn("anasus_trace", &trace, sizeof(trace));
        // INIT: from now on the firmware queues its key codes (ATKP)
        uint32_t init = call(ASUS_METHOD_INIT, 0, 0);
        uint32_t state = call(ASUS_METHOD_DSTS, ASUS_DEVID_KBD_BACKLIGHT, 0);
        kbd = asus_kbd_present(state);
        kbdLevel = kbd ? asus_kbd_level(state) : 0;
        kbdLast = kbdLevel ? kbdLevel : 1;
        IOLog("AnathemaASUSWMI: INIT 0x%x, keyboard backlight %s%s\n", init, kbd ? "at level " : "not present",
              kbd ? (kbdLevel == 0 ? "0" : kbdLevel == 1 ? "1" : kbdLevel == 2 ? "2" : "3") : "");
        if (kbd) setProperty("AnathemaKeyboardBacklight", kbdLevel, 32);
        registerService();
        return run(1000, 0, 0);     // only when the firmware notifies; one look at the start for what was queued before
    }
};
OSDefineMetaClassAndStructors(AnathemaASUSWMI, AnathemaPolled)

// ---------------------------------------------------------------- brightness keys

// The firmware only says that a key was pressed. Sent on as the keyboard usages macOS knows, so that it moves the
// brightness itself, with its usual picture on the screen.
class AnathemaHotKeys : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaHotKeys)
    HotKeyState state;
public:
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        *descriptor = IOBufferMemoryDescriptor::withBytes(hk_descriptor, sizeof(hk_descriptor), kIODirectionOut);
        return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    OSString *newTransportString() const override { return OSString::withCString("ACPI"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Anathema"); }
    OSString *newProductString() const override { return OSString::withCString("Laptop Hot Keys"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x1209, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0xa703, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x41435049, 32); }
    // the firmware says "pressed" once, never "released": down and up in a row
    void post(HotKey key) {
        for (int down = 1; down >= 0; down--) {
            uint8_t report[3];
            size_t n = hk_report(&state, key, down, report);
            IOBufferMemoryDescriptor *d = n ? IOBufferMemoryDescriptor::withBytes(report, n, kIODirectionOut) : nullptr;
            if (d) { handleReport(d, kIOHIDReportTypeInput, 0); d->release(); }
        }
    }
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
    // one device for every producer (the backlight, the EC, ASUS WMI), made by the first
    static AnathemaHotKeys *shared(IOService *on) {
        static AnathemaHotKeys *only;
        static IOLock *lock;
        if (!lock) lock = IOLockAlloc();
        if (!lock) return nullptr;
        IOLockLock(lock);
        if (!only) only = publish(on);
        IOLockUnlock(lock);
        return only;
    }
};
OSDefineMetaClassAndStructors(AnathemaHotKeys, IOHIDDevice)

// anahotkeys=0 leaves the function keys to the firmware alone: no AirPlay/microphone/camera/media keys, F7 as it types
static bool hotKeysOn(void) {
    static int on = -1;
    if (on < 0) {
        uint32_t v = 1;
        PE_parse_boot_argn("anahotkeys", &v, sizeof(v));
        on = v != 0;
    }
    return on;
}
static void postHotKey(IOService *on, HotKey key) {
    if (AnathemaHotKeys *h = AnathemaHotKeys::shared(on)) h->post(key);
}

// ---------------------------------------------------------------- backlight

// What IOGraphics (its published source) wants of a laptop: a service named "backlight" before the first framebuffer is
// opened, a framebuffer that says its connection is built in (AnathemaFB does, for the display adapter named in
// AnathemaPanelAdapter), and then, below "backlight", the IODisplayParameterHandler that makes the display's
// "brightness" parameter: here the panel's _BCL/_BCM/_BQC. It also makes the "dsyp" one (the display's power: off, dimmed,
// on): without it IOGraphics takes brightness for that, on a scale of 255, and the panel wakes up at a quarter.
//
// 27's own brightness slider does not get here: its corebrightnessd keeps the value to itself on this machine, and
// nothing in the registry changes. So a brightness key moves the panel here as well as the slider there.
enum { kBrightnessRange = 1024, kBrightnessStep = kBrightnessRange / 16 };

class AnathemaBacklight : public IODisplayParameterHandler {
    OSDeclareDefaultStructors(AnathemaBacklight)
    IOACPIPlatformDevice *output;
    IODisplay *display;
    AnathemaHotKeys *keys;
    uint64_t levels[103];       // [0] and [1] are the defaults on AC and on battery
    size_t count;
    uint32_t value;             // 0..kBrightnessRange, as last set or read
    uint32_t power;             // kIODisplayPowerState...

    void range(uint64_t *min, uint64_t *max) {
        *min = ~0ull; *max = 0;
        for (size_t i = 2; i < count; i++) {
            if (levels[i] > *max) *max = levels[i];
            if (levels[i] < *min) *min = levels[i];
        }
    }
    void set(uint32_t v) {
        value = v > kBrightnessRange ? kBrightnessRange : v;
        apply();
    }
    void apply() {
        uint64_t min, max, best = levels[2];
        range(&min, &max);
        uint32_t shown = power == kIODisplayPowerStateOff ? 0 : power == kIODisplayPowerStateMinUsable ? value / 2 : value;
        uint64_t want = min + ((max - min) * shown + kBrightnessRange / 2) / kBrightnessRange;
        for (size_t i = 2; i < count; i++) {
            uint64_t a = levels[i] > want ? levels[i] - want : want - levels[i];
            uint64_t b = best > want ? best - want : want - best;
            if (a < b) best = levels[i];
        }
        OSObject *arg = OSNumber::withNumber(best, 32);
        OSObject *result = evaluate(output, "_BCM", &arg, 1);
        OSSafeReleaseNULL(result);
        OSSafeReleaseNULL(arg);
        setProperty("AnathemaBrightness", best, 32);
        setProperty("AnathemaBrightnessSlider", shown, 32);       // 0..kBrightnessRange, what a display driver turns into its own value
        // On this laptop (UM5606WA) _BCM ends in the GPU's ATIF method: a notification for the GPU's driver, which is
        // what moves the panel (edp_backlight.h). With none loaded, only this number changes.
        setProperty("AnathemaBacklightActuator", "ACPI _BCM only; the panel needs the display driver (see docs/zenbook-power-plan.md)");
    }
    void read() {
        uint64_t min, max, now;
        range(&min, &max);
        if (!integer(output, "_BQC", &now) || now < min || now > max || max == min) return;
        value = (uint32_t)(((now - min) * kBrightnessRange + (max - min) / 2) / (max - min));
        setProperty("AnathemaBrightness", now, 32);
    }
    const OSSymbol *brightnessKey, *powerKey;
    void publish() {
        if (!display) return;
        OSDictionary *old = OSDynamicCast(OSDictionary, display->getProperty(kIODisplayParametersKey));
        OSDictionary *all = old ? OSDictionary::withDictionary(old) : OSDictionary::withCapacity(2);
        if (!all) return;
        all->removeObject(brightnessKey);       // a copy of the dictionary still shares what is in it
        IODisplay::addParameter(all, brightnessKey, 0, kBrightnessRange);
        IODisplay::setParameter(all, brightnessKey, value);
        IODisplay::addParameter(all, powerKey, kIODisplayPowerStateOff, kIODisplayPowerStateOn);
        IODisplay::setParameter(all, powerKey, power);
        display->setProperty(kIODisplayParametersKey, all);
        all->release();
    }
    void step(int by, HotKey pressed) {
        int v = (int)value + by;
        set(v < 0 ? 0 : (uint32_t)v);
        publish();
        if (keys) keys->post(pressed);
    }
    static IOReturn notified(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t) {
        AnathemaBacklight *self = (AnathemaBacklight *)target;
        if (type != kIOACPIMessageDeviceNotification || !argument) return kIOReturnSuccess;
        switch (*(UInt32 *)argument) {
        case 0x86: self->step(kBrightnessStep, HK_BRIGHT_UP); break;
        case 0x87: self->step(-kBrightnessStep, HK_BRIGHT_DOWN); break;
        default:   if (self->power == kIODisplayPowerStateOn) { self->read(); self->publish(); } break;  // set by the firmware
        }
        return kIOReturnSuccess;
    }

public:
    bool startPanel(IOService *provider, IOACPIPlatformDevice *panel) {
        brightnessKey = OSSymbol::withCString(kIODisplayBrightnessKey);
        powerKey = OSSymbol::withCString(kIODisplayPowerStateKey);
        output = panel;
        count = numbers(output, "_BCL", levels, 103);
        if (count < 4 || !start(provider)) return false;
        value = kBrightnessRange;
        if (output->validateObject("_BQC") == kIOReturnNotFound) {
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
        keys = AnathemaHotKeys::shared(this);
        output->registerInterest(gIOGeneralInterest, notified, this);
        IOLog("AnathemaBacklight: %zu levels, now %u/%u\n", count - 2, value, kBrightnessRange);
        registerService();
        return true;
    }
    bool setDisplay(IODisplay *d) override { display = d; return true; }
    bool doIntegerSet(OSDictionary *, const OSSymbol *name, UInt32 v) override {
        if (name == powerKey) { power = v; apply(); return true; }
        if (name != brightnessKey) return false;
        set(v);
        return true;
    }
    bool doDataSet(const OSSymbol *, OSData *) override { return false; }
    bool doUpdate() override { publish(); return true; }
    // without a display: IORegistryEntrySetCFProperty(service, CFSTR("AnathemaBrightness"), percent)
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *d = OSDynamicCast(OSDictionary, properties);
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
    static bool hasBrightness(IOACPIPlatformDevice *d) {
        return d->validateObject("_BCL") == kIOReturnSuccess && d->validateObject("_BCM") == kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *panel = findDevice(hasBrightness);
        if (!panel || !IOService::start(provider)) return false;
        // the display adapter is the parent in the namespace; its _ADR is the device and function on PCI bus 0
        IORegistryEntry *adapter = panel->copyParentEntry(IORegistryEntry::getPlane("IOACPIPlane"));
        if (OSObject *address = adapter ? adapter->getProperty("_ADR") : nullptr) setProperty("AnathemaPanelAdapter", address);
        OSSafeReleaseNULL(adapter);
        AnathemaBacklight *b = OSTypeAlloc(AnathemaBacklight);
        if (!b || !b->init() || !b->attach(this)) { OSSafeReleaseNULL(b); return false; }
        if (!b->startPanel(this, panel)) { b->detach(this); b->release(); return false; }
        setName("backlight");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaPanel, IOService)
