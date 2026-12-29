// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include "Profile.h"

// The diagnostics match in their own categories, never open the provider
// and never claim the controller or hub. Avoid serials, addresses and strings.
class X870PCIReadback : public IOService {
    OSDeclareDefaultStructors(X870PCIReadback)
public:
    IOService *probe(IOService *provider, SInt32 *) override {
        auto *p = OSDynamicCast(IOPCIDevice, provider);
        if (!p) return nullptr;
        uint32_t id = p->configRead32(0);
        if (x870::compare(0x24261b21, id) != x870::Link::match) {
            IOLog("X870Dock pci unexpected id=0x%08x\n", unsigned(id));
            return nullptr;
        }
        auto power = x870::power([p](unsigned off) {
            return p->configRead32(static_cast<UInt8>(off));
        });
        IOLog("X870Dock pci %02x:%02x.%u id=0x%08x status-command=0x%08x valid=%u pm=%u msi=%u msix=%u\n",
              unsigned(p->getBusNumber()), unsigned(p->getDeviceNumber()), unsigned(p->getFunctionNumber()),
              unsigned(id), unsigned(power.header), unsigned(power.valid), power.state,
              unsigned(power.msi), unsigned(power.msix));
        return nullptr;
    }
};
OSDefineMetaClassAndStructors(X870PCIReadback, IOService)

// A hub or adapter can appear even when the host controller does not
// publish for matching. Walk its retained ancestors up to the first PCI
// device. The depth limit also bounds work during a disconnect.
static void readHost(IOService *device, unsigned product) {
    bool asmedia = false, xhcipci = false;
    auto *p = device->copyParentEntry(gIOServicePlane);
    for (unsigned depth = 1; p && depth <= 24; ++depth) {
        if (auto *pci = OSDynamicCast(IOPCIDevice, p)) {
            if (!pci->isInactive() && (asmedia || xhcipci) && pci->configRead32(0) == 0x24261b21) {
                auto power = x870::power([pci](unsigned off) {
                    return pci->configRead32(static_cast<UInt8>(off));
                });
                IOLog("X870Dock host %02x:%02x.%u device=%04x asmedia=%u xhcipci=%u status-command=0x%08x valid=%u pm=%u msi=%u msix=%u\n",
                      unsigned(pci->getBusNumber()), unsigned(pci->getDeviceNumber()), unsigned(pci->getFunctionNumber()),
                      product, unsigned(asmedia), unsigned(xhcipci), unsigned(power.header),
                      unsigned(power.valid), power.state, unsigned(power.msi), unsigned(power.msix));
            }
            break;
        }
        asmedia |= p->metaCast("AppleASMediaUSBXHCI") != nullptr;
        xhcipci |= p->metaCast("AppleUSBXHCIPCI") != nullptr;
        if (depth == 24) break;
        auto *next = p->copyParentEntry(gIOServicePlane);
        p->release();
        p = next;
    }
    if (p) p->release();
}

class X870HostReadback : public IOService {
    OSDeclareDefaultStructors(X870HostReadback)
public:
    IOService *probe(IOService *device, SInt32 *) override {
        if (device && !device->isInactive()) readHost(device, 0x8153);
        return nullptr;
    }
};
OSDefineMetaClassAndStructors(X870HostReadback, IOService)

class X870HubReadback : public IOService {
    OSDeclareDefaultStructors(X870HubReadback)
public:
    IOService *probe(IOService *provider, SInt32 *) override {
        auto *dev = OSDynamicCast(IOUSBHostDevice, provider);
        if (!dev || dev->isInactive()) return nullptr;
        OSObject *property = dev->copyProperty("locationID");
        auto *where = OSDynamicCast(OSNumber, property);
        IOLog("X870Dock hub 2109:2822 rev=0x08d4 location=0x%08x\n",
              where ? unsigned(where->unsigned32BitValue()) : 0u);
        if (property) property->release();
        readHost(dev, 0x2822);
        return nullptr;
    }
};
OSDefineMetaClassAndStructors(X870HubReadback, IOService)

class X870EthernetMode : public IOService {
    OSDeclareDefaultStructors(X870EthernetMode)

    static bool supports(IOUSBHostDevice *dev) {
        if (!dev || dev->isInactive()) return false;
        uint16_t n = 18;
        const auto *desc = dev->getDescriptor(1, n);
        if (!x870::device(reinterpret_cast<const uint8_t *>(desc), n)) return false;
        n = x870::vendorBytes;
        const auto *first = dev->getDescriptor(2, n, 0);
        if (!x870::vendor(reinterpret_cast<const uint8_t *>(first), n)) return false;
        n = x870::configBytes;
        const auto *cfg = dev->getDescriptor(2, n, 1);
        return x870::ecm(reinterpret_cast<const uint8_t *>(cfg), n);
    }

    void releaseDevice(IOService *provider) {
        if (provider->isOpen(this)) provider->close(this);
    }
public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        if (!IOService::probe(provider, score)) return nullptr;
        if (!supports(OSDynamicCast(IOUSBHostDevice, provider))) {
            IOLog("X870Dock usb declined\n");
            return nullptr;
        }
        return this;
    }
    bool start(IOService *provider) override {
        auto *dev = OSDynamicCast(IOUSBHostDevice, provider);
        if (!dev || !IOService::start(provider) || !dev->open(this)) return false;
        // Probe can race removal or a different driver configuring the device.
        if (!supports(dev) || dev->getConfigurationDescriptor() || dev->isInactive() || !dev->isOpen(this)) {
            IOLog("X870Dock usb busy-or-changed\n");
            releaseDevice(dev);
            return false;
        }
        // Publish both interfaces. The OS ECM driver owns the data pipes.
        IOReturn rc = dev->setConfiguration(x870::configuration, true);
        if (rc != kIOReturnSuccess || dev->isInactive() || !dev->isOpen(this)) {
            IOLog("X870Dock usb config-failed status=0x%08x\n", unsigned(rc));
            releaseDevice(dev);
            return false;
        }
        IOLog("X870Dock usb ecm-selected id=0bda:8153 rev=0x3100 config=2 length=80 status=0x%08x\n", unsigned(rc));
        return true;
    }
    bool willTerminate(IOService *provider, IOOptionBits options) override {
        // Release before the USB stack waits for its clients to detach.
        releaseDevice(provider);
        return IOService::willTerminate(provider, options);
    }
    void stop(IOService *provider) override {
        releaseDevice(provider);
        IOService::stop(provider);
    }
};
OSDefineMetaClassAndStructors(X870EthernetMode, IOService)
