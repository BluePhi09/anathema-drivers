// SPDX-License-Identifier: MIT
// Exercise the compiled service logic with an in-memory transport. These
// stand-ins only describe our tests, with no SDK or kernel implementation.
#include "fixture.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

using UInt8 = uint8_t;
using SInt32 = int32_t;
using IOReturn = int;
using IOOptionBits = unsigned;
constexpr IOReturn kIOReturnSuccess = 0;
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
#define OSDynamicCast(name, object) dynamic_cast<name *>(object)
static std::string logs;
static void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void IOLog(const char *format, ...) {
    char line[256];
    __builtin_va_list args;
    __builtin_va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    __builtin_va_end(args);
    logs += line;
}
struct OSObject {
    bool released = false;
    virtual ~OSObject() = default;
    void release() { assert(!released); released = true; }
};
struct OSNumber : OSObject {
    uint32_t unsigned32BitValue() { return 0x12340000; }
};
struct IOService : OSObject {
    IOService *owner = nullptr;
    bool available = true;
    unsigned opens = 0, closes = 0;
    virtual IOService *probe(IOService *p, SInt32 *) { return p ? this : nullptr; }
    virtual bool start(IOService *) { return available; }
    virtual bool willTerminate(IOService *, IOOptionBits) { return true; }
    virtual void stop(IOService *) {}
    bool open(IOService *s) {
        if (owner || !available) return false;
        owner = s;
        ++opens;
        return true;
    }
    bool isOpen(IOService *s) const { return owner == s; }
    void close(IOService *s) { assert(owner == s); ++closes; owner = nullptr; }
};
struct IOPCIDevice : IOService {
    unsigned reads = 0;
    uint32_t id = 0x24261b21;
    uint32_t configRead32(uint8_t off) {
        ++reads;
        assert(off == 0 || off == 4);
        return off == 0 ? id : 0x0406;
    }
    int getBusNumber() { return 0x73; }
    int getDeviceNumber() { return 0; }
    int getFunctionNumber() { return 0; }
};
struct IOUSBHostDevice : IOService {
    Descriptors d;
    OSNumber where;
    unsigned configs = 0;
    bool invalid = false, configured = false, removeDuringSet = false;
    int rc = 0;
    bool isInactive() { return invalid; }
    OSObject *copyProperty(const char *s) { assert(!std::strcmp(s, "locationID")); return &where; }
    const uint8_t *getDescriptor(uint8_t type, uint16_t &n, uint8_t which = 0) {
        if (type == 1) { assert(n == 18); return d.dev; }
        assert(type == 2 && which <= 1 && n == (which ? 80 : 39));
        return which ? d.data : d.first;
    }
    const uint8_t *getConfigurationDescriptor() { return configured ? d.first : nullptr; }
    int setConfiguration(uint8_t value, bool publish) {
        assert(owner && !invalid && !configured && value == 2 && publish);
        ++configs;
        if (removeDuringSet) invalid = true;
        configured = rc == 0;
        return rc;
    }
};
#include "../src/Dock.cpp"

int main() {
    SInt32 score = 0;
    X870EthernetMode mode;
    assert(!mode.probe(nullptr, &score));
    for (unsigned n=0; n<10; ++n) {
        IOUSBHostDevice dev;
        assert(mode.probe(&dev, &score) == &mode);
        switch (n) {
            case 0: break;
            case 1: dev.available = false; break;
            case 2: dev.configured = true; break;
            case 3: dev.d.first[12] ^= 1; break;
            case 4: dev.d.data[13] ^= 1; break;
            case 5: dev.invalid = true; break;
            case 6: dev.rc = -1; break;
            case 7: dev.removeDuringSet = true; break;
            case 8: dev.d.dev[12] ^= 1; break;
            case 9: dev.d.first[7] = dev.d.data[7] = 0x80; break;
        }
        assert(mode.start(&dev) == (n == 0 || n == 9));
        assert(dev.configs == (n == 0 || n == 6 || n == 7 || n == 9 ? 1u : 0u));
        assert(dev.isOpen(&mode) == (n == 0 || n == 9));
        assert(mode.willTerminate(&dev, 0));
        mode.stop(&dev);
        assert(!dev.owner && dev.opens == dev.closes);
    }
    X870HubReadback hub;
    IOUSBHostDevice dev;
    dev.d.dev[13] = 0;
    assert(mode.probe(&dev, &score) == nullptr && !dev.opens);
    assert(!hub.probe(&dev, &score) && dev.where.released && !dev.opens && !dev.configs);
    X870PCIReadback pci;
    IOPCIDevice host;
    assert(!pci.probe(&host, &score) && host.reads == 2 && !host.opens);
    host.id = 0xffffffff;
    assert(!pci.probe(&host, &score) && host.reads == 3 && !host.opens);
    assert(logs.find("status-command=0x00000406") != std::string::npos);
    assert(logs.find("location=0x12340000") != std::string::npos);
    assert(logs.find("ecm-selected") != std::string::npos);
    assert(logs.find("config-failed status=0xffffffff") != std::string::npos);
    std::puts("Service lifecycle passed");
}
