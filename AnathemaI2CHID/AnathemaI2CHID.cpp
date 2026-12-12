// AnathemaI2CHID: laptop touchpads and keyboards that sit on an I2C bus (ACPI PNP0C50, "HID over I2C").
//   AnathemaI2CHID     drives one DesignWare controller: Intel LPSS (PCI) or AMD FCH (ACPI AMDI0010)
//   AnathemaI2CDevice  an IOHIDDevice for each HID device the firmware declares on that bus
// Inputs are polled every 8 ms (no GPIO interrupt driver). A precision touchpad stays in its mouse mode.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include "i2chid.h"

// IOACPIFamily has no header in the SDK; direct calls to its exported functions
class IOACPIPlatformDevice : public IOService {
public:
    IOReturn evaluateObject(const char *name, OSObject **result, OSObject **params, IOItemCount count, IOOptionBits);
};

enum { kPollMs = 8, kMaxDevices = 4, kMaxInput = 1024 };

static OSObject *evaluate(IORegistryEntry *e, const char *name, OSObject **args = nullptr, IOItemCount count = 0) {
    if (!e || !e->metaCast("IOACPIPlatformDevice")) return nullptr;
    OSObject *result = nullptr;
    IOACPIPlatformDevice *d = static_cast<IOACPIPlatformDevice *>(e);
    if (d->IOACPIPlatformDevice::evaluateObject(name, &result, args, count, 0) != kIOReturnSuccess) return nullptr;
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
    volatile uint8_t *base;
    IOLock *lock;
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
    uint8_t address;
    uint8_t buffer[kMaxInput];

    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withCapacity(hid.report_desc_length, kIODirectionOut);
        if (!d) return kIOReturnNoMemory;
        if (!readRegister(controller, address, hid.report_desc_register, (uint8_t *)d->getBytesNoCopy(),
                          hid.report_desc_length)) {
            d->release();
            return kIOReturnIOError;
        }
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

    bool mapRegisters(IOService *provider) {
        if (IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider)) {
            pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
            pci->setMemoryEnable(true);
            pci->setBusMasterEnable(true);
            map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
            if (!map) return false;
            c.base = (volatile uint8_t *)map->getVirtualAddress();
            // intel lpss private registers: take the function out of reset
            if (map->getLength() >= 0x208) {
                mmioWrite(&c, 0x204, 0);
                IODelay(10);
                mmioWrite(&c, 0x204, 7);
            }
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
        return true;
    }

    void addDevice(IORegistryEntry *child) {
        uint8_t address = 0, raw[30];
        uint16_t reg = 0;
        OSObject *o = evaluate(child, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            address = crs_i2c_address((const uint8_t *)crs->getBytesNoCopy(), crs->getLength());
        OSSafeReleaseNULL(o);
        if (!address || count >= kMaxDevices || !descriptorRegister(child, &reg)) return;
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
        h->command(0, 0x08);        // set power: on
        h->command(0, 0x01);        // reset
        IOSleep(100);
        uint8_t ack[2];
        transfer(&c, address, nullptr, 0, ack, 2);
        if (!h->init() || !h->attach(this)) { h->release(); return; }
        if (!h->start(this)) { h->detach(this); h->release(); return; }
        h->registerService();
        devices[count++] = h;
        IOLog("AnathemaI2CHID: %04x:%04x at 0x%x\n", h->hid.vendor, h->hid.product, address);
    }

    /* the controller's node in the ACPI plane: the provider itself, or the one a PCI device names */
    IORegistryEntry *acpiNode(IOService *provider) {
        if (provider->metaCast("IOACPIPlatformDevice")) { provider->retain(); return provider; }
        OSString *path = OSDynamicCast(OSString, provider->getProperty("acpi-path"));
        return path ? IORegistryEntry::fromPath(path->getCStringNoCopy()) : nullptr;
    }

    void poll() {
        for (int i = 0; i < count; i++) devices[i]->poll();
        timer->setTimeoutMS(kPollMs);
    }
    static void fired(OSObject *owner, IOTimerEventSource *) { ((AnathemaI2CHID *)owner)->poll(); }

public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        IORegistryEntry *node = acpiNode(provider);
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!node || !plane) { OSSafeReleaseNULL(node); return false; }
        run(node, "_PS0");
        c.bus = {mmioRead, mmioWrite, mmioDelay, &c};
        c.lock = IOLockAlloc();
        bool ready = c.lock && mapRegisters(provider) && mmioRead(&c, DW_COMP_TYPE) == DW_MAGIC;
        OSIterator *it = ready ? node->getChildIterator(plane) : nullptr;
        while (it) {
            IORegistryEntry *child = OSDynamicCast(IORegistryEntry, it->getNextObject());
            if (!child) break;
            addDevice(child);
        }
        OSSafeReleaseNULL(it);
        node->release();
        if (!count) return false;
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
        timer->setTimeoutMS(kPollMs);
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaI2CHID, IOService)
