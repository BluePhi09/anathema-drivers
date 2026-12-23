// AnathemaI2CHID: laptop touchpads and keyboards that sit on an I2C bus (ACPI PNP0C50, "HID over I2C").
//   AnathemaI2CHID     drives one DesignWare controller: Intel LPSS (PCI, or ACPI INT33C2/3 on Haswell and
//                      INT3432/3 on Broadwell) or AMD FCH (ACPI AMDI0010)
//   AnathemaI2CDevice  an IOHIDDevice for each HID device the firmware declares on that bus
// A device whose _CRS names an I/O APIC interrupt is read when it raises it. One with a GPIO interrupt (GpioInt) is
// read when the pin asks, if a driver for its GPIO controller publishes an interrupt controller (AnathemaAMDGPIO);
// else it is polled every 8 ms. A precision touchpad stays in its mouse mode.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include "i2chid.h"

enum { kPollMs = 8, kMaxDevices = 4, kMaxInput = 1024 };

static OSObject *evaluate(IORegistryEntry *e, const char *name, OSObject **args = nullptr, IOItemCount count = 0) {
    if (!e || !e->metaCast("IOACPIPlatformDevice")) return nullptr;
    OSObject *result = nullptr;
    IOACPIPlatformDevice *d = static_cast<IOACPIPlatformDevice *>(e);
    if (d->evaluateObject(name, &result, args, count, 0) != kIOReturnSuccess) return nullptr;
    return result;
}
static void run(IORegistryEntry *e, const char *method) { OSObject *o = evaluate(e, method); OSSafeReleaseNULL(o); }

/* where the HID descriptor is: _DSM {3CDFF6F7-4267-4555-AD05-B30A3D8938DE} revision 1 function 1 */
static bool descriptorRegister(IORegistryEntry *e, uint16_t *reg) {
    static const uint8_t uuid[16] = {0xf7, 0xf6, 0xdf, 0x3c, 0x67, 0x42, 0x55, 0x45,
                                     0xad, 0x05, 0xb3, 0x0a, 0x3d, 0x89, 0x38, 0xde};
    OSObject *args[4] = {OSData::withBytes(uuid, 16), OSNumber::withNumber(1, 32), OSNumber::withNumber(1, 32),
                         OSArray::withCapacity(1)};
    OSObject *o = args[0] && args[1] && args[2] && args[3] ? evaluate(e, "_DSM", args, 4) : nullptr;
    OSNumber *n = OSDynamicCast(OSNumber, o);
    if (n) *reg = (uint16_t)n->unsigned32BitValue();
    OSSafeReleaseNULL(o);
    for (OSObject *a : args) OSSafeReleaseNULL(a);
    return n != nullptr;
}

struct Controller {
    DWBus bus;
    bool lpss;
    volatile uint8_t *base;
    IOLock *lock;
    DWTiming timing;
};
static uint32_t mmioRead(void *c, uint32_t r) { return *(volatile uint32_t *)(((Controller *)c)->base + r); }
static void mmioWrite(void *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)(((Controller *)c)->base + r) = v; }
static void mmioDelay(void *, uint32_t us) { IODelay(us); }

static bool transfer(Controller *c, uint8_t address, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) {
    IOLockLock(c->lock);
    bool ok = dw_init(&c->bus, address) && dw_transfer(&c->bus, w, wn, r, rn);
    IOLockUnlock(c->lock);
    return ok;
}
static bool readRegister(Controller *c, uint8_t address, uint16_t reg, uint8_t *out, size_t n) {
    uint8_t w[2] = {(uint8_t)reg, (uint8_t)(reg >> 8)};
    return transfer(c, address, w, 2, out, n);
}

// ---------------------------------------------------------------- one HID device

class AnathemaI2CDevice : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaI2CDevice)
public:
    Controller *controller;
    I2CHIDDescriptor hid;
    IORegistryEntry *node;          // in the ACPI plane
    uint8_t address;
    uint8_t buffer[kMaxInput];
    IOInterruptEventSource *interrupt;      // none: polled

    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withCapacity(hid.report_desc_length, kIODirectionOut);
        if (!d) return kIOReturnNoMemory;
        if (!readRegister(controller, address, hid.report_desc_register, (uint8_t *)d->getBytesNoCopy(),
                          hid.report_desc_length)) {
            d->release();
            return kIOReturnIOError;
        }
        size_t n = hid_mouse_only((uint8_t *)d->getBytesNoCopy(), hid.report_desc_length);
        if (n != hid.report_desc_length) d->setLength(n);
        *descriptor = d;
        return kIOReturnSuccess;
    }
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Anathema"); }
    OSString *newProductString() const override { return OSString::withCString("I2C HID Device"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(hid.vendor, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(hid.product, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x49320000u | address, 32); }

    void command(uint8_t value, uint8_t opcode) {
        uint8_t w[4] = {(uint8_t)hid.command_register, (uint8_t)(hid.command_register >> 8), value, opcode};
        transfer(controller, address, w, 4, nullptr, 0);
    }
    void startUp() {
        command(0, 0x08);           // set power: on
        command(0, 0x01);           // reset
        IOSleep(100);
        uint8_t ack[2];
        transfer(controller, address, nullptr, 0, ack, 2);
    }
    void poll() {
        size_t max = hid.max_input_length < kMaxInput ? hid.max_input_length : kMaxInput;
        if (!transfer(controller, address, nullptr, 0, buffer, max)) return;
        size_t n = hid_input(buffer, max);
        if (!n) return;
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(buffer + 2, n, kIODirectionOut);
        if (!d) return;
        handleReport(d, kIOHIDReportTypeInput, 0);
        d->release();
    }
};
OSDefineMetaClassAndStructors(AnathemaI2CDevice, IOHIDDevice)

// ---------------------------------------------------------------- the controller

class AnathemaI2CHID : public IOService {
    OSDeclareDefaultStructors(AnathemaI2CHID)
    Controller c;
    IOMemoryMap *map;
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    AnathemaI2CDevice *devices[kMaxDevices];
    int count;
    bool polled, asleep;
    IOPCIDevice *pci;
    IORegistryEntry *node;          // the controller in the ACPI plane

    void enablePCI() {
        pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
        pci->setMemoryEnable(true);
        pci->setBusMasterEnable(true);
    }
    // intel lpss private registers: take the function out of reset
    void leaveReset() {
        if (!c.lpss) return;
        mmioWrite(&c, 0x204, 0);
        IODelay(10);
        mmioWrite(&c, 0x204, 7);
    }

    bool mapRegisters(IOService *provider) {
        if ((pci = OSDynamicCast(IOPCIDevice, provider))) {
            enablePCI();
            map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
            if (!map) return false;
            c.lpss = map->getLength() >= 0x208;
            c.base = (volatile uint8_t *)map->getVirtualAddress();
            leaveReset();
            return true;
        }
        uint32_t phys = 0;
        OSObject *o = evaluate(provider, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            phys = crs_memory32((const uint8_t *)crs->getBytesNoCopy(), crs->getLength());
        OSSafeReleaseNULL(o);
        if (!phys) return false;
        IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(phys, 0x1000, kIODirectionInOut);
        if (!d) return false;
        map = d->map(kIOMapInhibitCache);
        d->release();
        if (!map) return false;
        c.base = (volatile uint8_t *)map->getVirtualAddress();
        openClock(provider);
        return true;
    }

    /* Haswell's and Broadwell's LPSS in ACPI mode: the clock gate in the private registers at 0x800. OpenBSD's
     * dwiic_acpi opens it on Broadwell, where it can be shut after boot or S3; Linux's LPSS code does so on Haswell
     * too, so here on all four. */
    void openClock(IOService *provider) {
        static const char *const ids[] = {"INT33C2", "INT33C3", "INT3432", "INT3433"};
        for (const char *id : ids) {
            OSString *s = OSString::withCString(id);
            bool match = s && provider->compareName(s);
            OSSafeReleaseNULL(s);
            if (match) { mmioWrite(&c, 0x800, 1); return; }
        }
    }

    /* Bus timing from the firmware's SSCN and FMCN (high count, low count, SDA hold), as OpenBSD's dwiic_acpi, and
     * standard mode if a device on the bus is no faster than 100 kHz in its _CRS, as Linux does. */
    void readTiming(IORegistryEntry *node, OSIterator *children) {
        static const char *const methods[2] = {"SSCN", "FMCN"};
        uint32_t slowest = 0, nodes = 0;
        for (int i = 0; i < 2; i++) {
            OSObject *o = evaluate(node, methods[i]);
            OSArray *a = OSDynamicCast(OSArray, o);
            OSNumber *n[3] = {};
            for (unsigned k = 0; a && k < 3 && k < a->getCount(); k++) n[k] = OSDynamicCast(OSNumber, a->getObject(k));
            if (n[0] && n[1]) {
                (i ? c.timing.fs_hcnt : c.timing.ss_hcnt) = (uint16_t)n[0]->unsigned32BitValue();
                (i ? c.timing.fs_lcnt : c.timing.ss_lcnt) = (uint16_t)n[1]->unsigned32BitValue();
                if (i && n[2]) c.timing.sda_hold = n[2]->unsigned32BitValue();
            }
            OSSafeReleaseNULL(o);
        }
        while (IORegistryEntry *child = OSDynamicCast(IORegistryEntry, children->getNextObject())) {
            OSObject *o = evaluate(child, "_CRS");
            OSData *crs = OSDynamicCast(OSData, o);
            uint32_t hz = crs ? crs_i2c_speed((const uint8_t *)crs->getBytesNoCopy(), crs->getLength()) : 0;
            if (hz && (!slowest || hz < slowest)) slowest = hz;
            nodes++;
            OSSafeReleaseNULL(o);
        }
        children->reset();
        c.timing.standard = slowest && slowest <= 100000;
        c.bus.timing = &c.timing;
        IOLog("AnathemaI2CHID: %u device%s in ACPI, %s mode%s%s\n", (unsigned)nodes, nodes == 1 ? "" : "s",
              c.timing.standard ? "standard" : "fast", c.timing.ss_hcnt ? ", SSCN" : "", c.timing.fs_hcnt ? ", FMCN" : "");
    }

    void addDevice(IORegistryEntry *child) {
        uint8_t address = 0, raw[30];
        uint16_t reg = 0;
        OSObject *o = evaluate(child, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            address = crs_i2c_address((const uint8_t *)crs->getBytesNoCopy(), crs->getLength());
        OSSafeReleaseNULL(o);
        if (!address || count >= kMaxDevices) return;
        if (!descriptorRegister(child, &reg)) {
            IOLog("AnathemaI2CHID: %s at 0x%x: no HID descriptor register (_DSM)\n", child->getName(), address);
            return;
        }
        run(child, "_PS0");
        IOSleep(60);
        AnathemaI2CDevice *h = OSTypeAlloc(AnathemaI2CDevice);
        if (!h) return;
        h->controller = &c;
        h->address = address;
        if (!readRegister(&c, address, reg, raw, sizeof(raw)) || !hid_descriptor(raw, &h->hid)) {
            IOLog("AnathemaI2CHID: no HID descriptor at address 0x%x register 0x%x\n", address, reg);
            h->release();
            return;
        }
        h->startUp();
        if (!h->init()) { h->release(); return; }
        const char *failed = nullptr;
        // 27's IOHIDEventDriver matches this property, which IOHIDInterface takes from the device: without it nothing
        // turns the reports into events
        h->setProperty("HIDDefaultBehavior", "");
        if (!h->attach(this)) failed = "attach";
        else if (!h->start(this)) { h->detach(this); failed = "start (report descriptor)"; }
        if (failed) {
            IOLog("AnathemaI2CHID: %04x:%04x at 0x%x: %s failed\n", h->hid.vendor, h->hid.product, address, failed);
            h->release();
            return;
        }
        h->registerService();
        devices[count++] = h;
        child->retain();
        h->node = child;
        IOService *nub = OSDynamicCast(IOService, child);
        if (nub && nub->getProperty(gIOInterruptSpecifiersKey))
            h->interrupt = IOInterruptEventSource::interruptEventSource(this, raised, nub, 0);
        if (!h->interrupt) h->interrupt = gpioInterrupt(h, child);
        if (h->interrupt && loop->addEventSource(h->interrupt) != kIOReturnSuccess) OSSafeReleaseNULL(h->interrupt);
        if (h->interrupt) h->interrupt->enable(); else polled = true;
        IOLog("AnathemaI2CHID: %04x:%04x at 0x%x, %s\n", h->hid.vendor, h->hid.product, address,
              h->interrupt ? "interrupt" : "polled");
    }

    /* a child of @scope in the ACPI plane by its 4-character name (nubs drop the trailing underscores); retained */
    static IORegistryEntry *acpiChild(IORegistryEntry *scope, const char want[4], const IORegistryPlane *plane) {
        IORegistryEntry *found = nullptr;
        OSIterator *it = scope->getChildIterator(plane);
        while (IORegistryEntry *e = it && !found ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : nullptr) {
            char have[4] = {'_', '_', '_', '_'};
            const char *name = e->getName(plane);
            for (int k = 0; k < 4 && name && name[k]; k++) have[k] = name[k];
            if (!memcmp(have, want, 4)) { e->retain(); found = e; }
        }
        OSSafeReleaseNULL(it);
        return found;
    }

    /* The node a namespace path in a _CRS names: absolute (\_SB.GPIO), with ^ for a parent scope, or relative to
     * the device, a single name searched upwards as ACPI does. Retained, or none. */
    static IORegistryEntry *acpiLookup(IORegistryEntry *device, const char *path) {
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!plane) return nullptr;
        bool search = path[0] != '\\' && path[0] != '^' && !strchr(path, '.');
        IORegistryEntry *at = path[0] == '\\' ? IORegistryEntry::getRegistryRoot() : device;
        if (path[0] == '\\') path++;
        at->retain();
        for (; *path == '^'; path++) {
            IORegistryEntry *up = at->copyParentEntry(plane);
            at->release();
            if (!(at = up)) return nullptr;
        }
        while (*path) {
            char want[4] = {'_', '_', '_', '_'};
            for (int k = 0; k < 4 && *path && *path != '.'; k++) want[k] = *path++;
            if (*path && *path != '.') { at->release(); return nullptr; }       // longer than a name
            if (*path == '.') path++;
            IORegistryEntry *found = acpiChild(at, want, plane);
            while (!found && search) {
                IORegistryEntry *up = at->copyParentEntry(plane);
                if (!up) break;
                at->release();
                at = up;
                found = acpiChild(at, want, plane);
            }
            at->release();
            if (!(at = found)) return nullptr;
        }
        return at;
    }

    /* The interrupt controller the GPIO controller's driver published (InterruptControllerName on it). Waits until
     * matching on that node is over: the controller may start after this one. */
    static const OSSymbol *gpioController(IOService *gpio) {
        for (int ms = 0; ms < 10000; ms += 20) {
            const OSSymbol *name = nullptr;
            if (OSIterator *it = gpio->getClientIterator()) {
                while (OSObject *o = it->getNextObject()) {
                    IOService *s = OSDynamicCast(IOService, o);
                    OSSymbol *n = s && s->metaCast("IOInterruptController") ?
                        OSDynamicCast(OSSymbol, s->getProperty("InterruptControllerName")) : nullptr;
                    if (n) { n->retain(); name = n; break; }
                }
                it->release();
            }
            if (name || ((gpio->getState() & kIOServiceRegisteredState) && !gpio->getBusyState())) return name;
            IOSleep(20);
        }
        return nullptr;
    }

    /* A GpioInt in the device's _CRS, made an ordinary interrupt source of the HID device: its pin and flags are the
     * specifier the GPIO controller's driver reads. None if no driver took that controller. */
    IOInterruptEventSource *gpioInterrupt(AnathemaI2CDevice *h, IORegistryEntry *child) {
        uint16_t pin = 0, flags = 0;
        char path[64];
        OSObject *o = evaluate(child, "_CRS");
        OSData *crs = OSDynamicCast(OSData, o);
        bool has = crs && crs_gpio_int((const uint8_t *)crs->getBytesNoCopy(), crs->getLength(), &pin, &flags, path,
                                       sizeof(path));
        OSSafeReleaseNULL(o);
        if (!has) return nullptr;
        IORegistryEntry *node = acpiLookup(child, path);
        IOService *gpio = OSDynamicCast(IOService, node);
        const OSSymbol *name = gpio ? gpioController(gpio) : nullptr;
        OSSafeReleaseNULL(node);
        if (!name) {
            IOLog("AnathemaI2CHID: GPIO %u of %s has no driver: polled\n", pin, path);
            return nullptr;
        }
        uint32_t spec[2] = {pin, flags};
        OSData *d = OSData::withBytes(spec, sizeof(spec));
        OSArray *specs = d ? OSArray::withObjects((const OSObject **)&d, 1) : nullptr;
        OSArray *names = OSArray::withObjects((const OSObject **)&name, 1);
        if (specs && names) {
            h->setProperty(gIOInterruptSpecifiersKey, specs);
            h->setProperty(gIOInterruptControllersKey, names);
        }
        OSSafeReleaseNULL(d);
        OSSafeReleaseNULL(specs);
        OSSafeReleaseNULL(names);
        IOInterruptEventSource *source = IOInterruptEventSource::interruptEventSource(this, raised, h, 0);
        IOLog("AnathemaI2CHID: %04x:%04x uses GPIO %u of %s (%s, %s)%s\n", h->hid.vendor, h->hid.product, pin, path,
              (flags & GPIO_INT_EDGE) ? "edge" : "level", (flags & GPIO_INT_POLARITY) == GPIO_INT_ACTIVE_LOW ?
              "active low" : "active high", source ? "" : ": could not register it");
        name->release();
        return source;
    }

    /* AnathemaACPIPlatform registers a device's nub before it makes the nubs below it, so this can start before the
     * touchpad's node exists (seen on two of seven boots in QEMU: the bus found empty). The platform publishes the
     * resource "ACPI" once the whole namespace is there. */
    static void waitForNamespace() {
        OSDictionary *m = resourceMatching("ACPI");
        IOService *acpi = m ? waitForMatchingService(m, 10ULL * 1000 * 1000 * 1000) : nullptr;
        if (!acpi) IOLog("AnathemaI2CHID: the ACPI platform did not finish within 10 s\n");
        OSSafeReleaseNULL(acpi);
        OSSafeReleaseNULL(m);
    }

    /* the controller's node in the ACPI plane: the provider itself, or a PCI device's: the child of the PCI root with
     * its _ADR. (Apple's ACPI platform names it in "acpi-path"; AnathemaACPIPlatform sets no such property.) */
    IORegistryEntry *acpiNode(IOService *provider) {
        if (provider->metaCast("IOACPIPlatformDevice")) { provider->retain(); return provider; }
        IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!pci || !plane || pci->getBusNumber()) return nullptr;         // these sit on bus 0
        uint64_t address = (uint64_t)pci->getDeviceNumber() << 16 | pci->getFunctionNumber();
        IORegistryIterator *it = IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively);
        IORegistryEntry *found = nullptr;
        while (IORegistryEntry *e = it && !found ? it->getNextObject() : nullptr) {
            OSNumber *adr = OSDynamicCast(OSNumber, e->getProperty("_ADR"));
            if (!adr || adr->unsigned64BitValue() != address) continue;
            IORegistryEntry *parent = e->copyParentEntry(plane);
            IOACPIPlatformDevice *root = OSDynamicCast(IOACPIPlatformDevice, parent);
            OSString *hid = root ? OSDynamicCast(OSString, root->getProperty("_HID")) : nullptr;
            if (hid && (hid->isEqualTo("PNP0A08") || hid->isEqualTo("PNP0A03"))) { e->retain(); found = e; }
            OSSafeReleaseNULL(parent);
        }
        OSSafeReleaseNULL(it);
        return found;
    }

    void poll() {
        if (asleep) return;         // setPowerState starts the timer again
        for (int i = 0; i < count; i++) if (!devices[i]->interrupt) devices[i]->poll();
        timer->setTimeoutMS(kPollMs);
    }
    // on the work loop's thread; a device with more to say keeps the line up and this runs again
    static void raised(OSObject *owner, IOInterruptEventSource *source, int) {
        AnathemaI2CHID *self = (AnathemaI2CHID *)owner;
        if (self->asleep) return;
        for (int i = 0; i < self->count; i++) if (self->devices[i]->interrupt == source) self->devices[i]->poll();
    }
    static void fired(OSObject *owner, IOTimerEventSource *) { ((AnathemaI2CHID *)owner)->poll(); }

public:
    bool start(IOService *provider) override {
        waitForNamespace();
        if (!IOService::start(provider)) return false;
        node = acpiNode(provider);
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!node || !plane) { OSSafeReleaseNULL(node); return false; }
        run(node, "_PS0");
        c.bus = {mmioRead, mmioWrite, mmioDelay, &c};
        c.lock = IOLockAlloc();
        loop = IOWorkLoop::workLoop();
        bool ready = c.lock && loop && mapRegisters(provider) && mmioRead(&c, DW_COMP_TYPE) == DW_MAGIC;
        OSIterator *it = ready ? node->getChildIterator(plane) : nullptr;
        if (it) readTiming(node, it);
        while (it) {
            IORegistryEntry *child = OSDynamicCast(IORegistryEntry, it->getNextObject());
            if (!child) break;
            addDevice(child);
        }
        OSSafeReleaseNULL(it);
        if (!count) return false;
        if (polled) {
            timer = IOTimerEventSource::timerEventSource(this, fired);
            if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
            timer->setTimeoutMS(kPollMs);
        }
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1, 0, 0, 0},
            {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
        };
        PMinit();
        provider->joinPMtree(this);
        registerPowerDriver(this, states, 2);
        makeUsable();
        registerService();
        return true;
    }

    /* a system sleep takes the power of the controller and of what is on its bus */
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (asleep == (state == 0)) return IOPMAckImplied;
        if (!state) {
            asleep = true;
            for (int i = 0; i < count; i++) if (devices[i]->interrupt) devices[i]->interrupt->disable();
            if (timer) timer->cancelTimeout();
            return IOPMAckImplied;
        }
        run(node, "_PS0");
        if (pci) enablePCI();
        leaveReset();
        for (int i = 0; i < count; i++) run(devices[i]->node, "_PS0");
        IOSleep(60);
        for (int i = 0; i < count; i++) devices[i]->startUp();
        asleep = false;
        for (int i = 0; i < count; i++) if (devices[i]->interrupt) devices[i]->interrupt->enable();
        if (timer) timer->setTimeoutMS(kPollMs);
        IOLog("AnathemaI2CHID: wake: controller %s, %d device%s set up again\n",
              mmioRead(&c, DW_COMP_TYPE) == DW_MAGIC ? "back" : "NOT back", count, count == 1 ? "" : "s");
        return IOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(AnathemaI2CHID, IOService)
