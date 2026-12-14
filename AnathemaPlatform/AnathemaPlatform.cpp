// AnathemaPlatform: what a PC laptop keeps behind ACPI.
//   AnathemaEC        PNP0C09  serves the embedded controller's address space to the firmware's AML
//   AnathemaBattery   PNP0C0A  publishes an AppleSmartBattery power source for powerd and the menu bar
//   AnathemaLid       PNP0C0D  reports the lid switch (it does not sleep the machine)
//   AnathemaBacklight          panel brightness through the firmware's _BCL/_BCM
// All polled; embedded controller query events (_Qxx, used by hot keys) are not handled.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include "acpi_power.h"
#include "storage_trace.h"

// IOACPIFamily has no header in the SDK. These calls are made directly to its exported functions (not through the
// vtable), so only the signatures have to match.
union IOACPIAddress { UInt64 addr64; };
typedef IOReturn (*IOACPIAddressSpaceHandler)(UInt32 operation, IOACPIAddress address, UInt64 *value,
                                              UInt32 bitWidth, UInt32 bitOffset, void *context);
class IOACPIPlatformDevice : public IOService {
public:
    IOReturn validateObject(const char *name);
    IOReturn evaluateObject(const char *name, OSObject **result, OSObject **params, IOItemCount count, IOOptionBits);
    IOReturn registerAddressSpaceHandler(UInt32 space, IOACPIAddressSpaceHandler, void *context, IOOptionBits);
};
enum { kECSpace = 3 };

static IOACPIPlatformDevice *acpiDevice(IORegistryEntry *e) {
    return e && e->metaCast("IOACPIPlatformDevice") ? static_cast<IOACPIPlatformDevice *>(e) : nullptr;
}
static OSObject *evaluate(IOACPIPlatformDevice *d, const char *name, OSObject **args = nullptr, int count = 0) {
    OSObject *result = nullptr;
    if (!d || d->IOACPIPlatformDevice::evaluateObject(name, &result, args, count, 0) != kIOReturnSuccess)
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

// ---------------------------------------------------------------- polled base

class AnathemaPolled : public IOService {
    OSDeclareAbstractStructors(AnathemaPolled)
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    static void fired(OSObject *owner, IOTimerEventSource *) {
        AnathemaPolled *p = (AnathemaPolled *)owner;
        p->poll();
        p->timer->setTimeoutMS(p->period);
    }
protected:
    UInt32 period;
    virtual void poll() = 0;
    bool run(UInt32 first, UInt32 every) {
        period = every;
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
        timer->setTimeoutMS(first);
        return true;
    }
};
OSDefineMetaClassAndAbstractStructors(AnathemaPolled, IOService)

// ---------------------------------------------------------------- embedded controller

static inline uint8_t inb_(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb_(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }

class AnathemaEC : public IOService {
    OSDeclareDefaultStructors(AnathemaEC)
    IOLock *lock;
    uint16_t dataPort, commandPort;
    int failures;

    bool wait(uint8_t mask, uint8_t want) {
        for (int i = 0; i < 2000; i++, IODelay(i < 100 ? 2 : 50))
            if ((inb_(commandPort) & mask) == want) return true;
        return false;
    }
    bool inputFree() { return wait(2, 0); }
    bool outputReady() { return wait(1, 1); }
    bool access(uint8_t address, uint8_t *value, bool write) {
        if (!inputFree()) return false;
        outb_(commandPort, write ? 0x81 : 0x80);
        if (!inputFree()) return false;
        outb_(dataPort, address);
        if (write) {
            if (!inputFree()) return false;
            outb_(dataPort, *value);
            return inputFree();
        }
        if (!outputReady()) return false;
        *value = inb_(dataPort);
        return true;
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
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *d = acpiDevice(provider);
        if (!d || !IOService::start(provider) || !(lock = IOLockAlloc())) return false;
        dataPort = 0x62;
        commandPort = 0x66;
        OSObject *o = evaluate(d, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            ec_ports((const uint8_t *)crs->getBytesNoCopy(), crs->getLength(), &dataPort, &commandPort);
        OSSafeReleaseNULL(o);
        IOReturn r = d->IOACPIPlatformDevice::registerAddressSpaceHandler(kECSpace, handle, this, 0);
        IOLog("AnathemaEC: ports 0x%x/0x%x, address space handler 0x%x\n", dataPort, commandPort, r);
        if (r != kIOReturnSuccess) return false;
        // tell the AML the space is there: many firmwares test this flag before touching the controller
        OSObject *args[2] = {OSNumber::withNumber(kECSpace, 32), OSNumber::withNumber(1, 32)};
        OSObject *res = evaluate(d, "_REG", args, 2);
        OSSafeReleaseNULL(res);
        OSSafeReleaseNULL(args[0]);
        OSSafeReleaseNULL(args[1]);
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaEC, IOService)

// ---------------------------------------------------------------- battery

// the class name is the point: powerd and tools look the power source up as AppleSmartBattery
class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)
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
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

class AnathemaBattery : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaBattery)
    IOACPIPlatformDevice *device, *adapter;
    AppleSmartBattery *source;
    BatteryInfo info;
    bool haveInfo, logged;

    static bool isAdapter(IOACPIPlatformDevice *d) { return d->validateObject("_PSR") == kIOReturnSuccess; }

    void poll() override {
        uint64_t status = 0;
        if (integer(device, "_STA", &status) && !(status & 0x10)) { haveInfo = false; return; }  // slot empty
        uint64_t n[24];
        if (!haveInfo) {
            size_t c = numbers(device, "_BIX", n, 24);
            haveInfo = c && battery_info(n, c, 1, &info);
            if (!haveInfo) {
                c = numbers(device, "_BIF", n, 24);
                haveInfo = c && battery_info(n, c, 0, &info);
            }
            if (!haveInfo) return;
        }
        uint64_t online = 0;
        if (!adapter) adapter = findDevice(isAdapter);
        bool knowAC = adapter && integer(adapter, "_PSR", &online);
        BatteryState s;
        size_t c = numbers(device, "_BST", n, 4);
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
        if (!logged) {
            logged = true;
            IOLog("AnathemaBattery: %u%%, %u/%u mAh, %s\n", s.percent, s.current_mah, info.full_mah,
                  online ? "on ac" : "on battery");
        }
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        registerService();
        return run(1000, 10000);
    }
};
OSDefineMetaClassAndStructors(AnathemaBattery, AnathemaPolled)

// ---------------------------------------------------------------- lid

class AnathemaLid : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaLid)
    IOACPIPlatformDevice *device;
    int closed;

    void poll() override {
        uint64_t open = 1;
        if (!integer(device, "_LID", &open)) return;
        int now = open == 0;
        if (now == closed) return;
        closed = now;
        setProperty("AppleClamshellState", now ? kOSBooleanTrue : kOSBooleanFalse);
        IOLog("AnathemaLid: lid %s\n", now ? "closed" : "open");
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        closed = -1;
        registerService();
        return run(1000, 1000);
    }
};
OSDefineMetaClassAndStructors(AnathemaLid, AnathemaPolled)

// ---------------------------------------------------------------- backlight

class AnathemaBacklight : public IOService {
    OSDeclareDefaultStructors(AnathemaBacklight)
    IOACPIPlatformDevice *output;
    uint64_t levels[103];
    size_t count;

    static bool hasBrightness(IOACPIPlatformDevice *d) {
        return d->validateObject("_BCL") == kIOReturnSuccess && d->validateObject("_BCM") == kIOReturnSuccess;
    }

public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        output = findDevice(hasBrightness);
        if (!output) return false;
        count = numbers(output, "_BCL", levels, 103);
        if (count < 3) return false;
        uint64_t max = 0;
        for (size_t i = 2; i < count; i++) if (levels[i] > max) max = levels[i];   // [0],[1] are the defaults
        setProperty("AnathemaBrightnessMax", max, 32);
        IOLog("AnathemaBacklight: %zu levels, max %llu\n", count - 2, max);
        registerService();
        return true;
    }
    // IORegistryEntrySetCFProperty(service, CFSTR("AnathemaBrightness"), number in percent)
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *d = OSDynamicCast(OSDictionary, properties);
        OSNumber *n = d ? OSDynamicCast(OSNumber, d->getObject("AnathemaBrightness")) : nullptr;
        if (!n) return kIOReturnBadArgument;
        uint64_t max = 0, min = 100, want = n->unsigned32BitValue(), best = 0;
        if (want > 100) want = 100;
        for (size_t i = 2; i < count; i++) {
            if (levels[i] > max) max = levels[i];
            if (levels[i] < min) min = levels[i];
        }
        want = min + (max - min) * want / 100;
        for (size_t i = 2; i < count; i++) {
            uint64_t a = levels[i] > want ? levels[i] - want : want - levels[i];
            uint64_t b = best > want ? best - want : want - best;
            if (i == 2 || a < b) best = levels[i];
        }
        OSObject *arg = OSNumber::withNumber(best, 32);
        OSObject *result = evaluate(output, "_BCM", &arg, 1);
        OSSafeReleaseNULL(result);
        OSSafeReleaseNULL(arg);
        setProperty("AnathemaBrightness", n->unsigned32BitValue(), 32);
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(AnathemaBacklight, IOService)
