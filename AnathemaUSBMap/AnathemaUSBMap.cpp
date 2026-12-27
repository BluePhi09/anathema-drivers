// AnathemaUSBMap: points each xHCI's IOPCIDevice at the USB port map the Anathema loader put in the device tree.
//
// AppleUSBXHCIPCI::createPort looks for an IORegistryEntry in its provider's IOPCIDeviceDeviceTreeEntry property.
// When there is one with children, it creates a root port only if a child carries that port's number in
// usb-port-number, and copies the child's properties (UsbConnector) onto the port. Ports without a child are not
// created and do not count toward AppleUSBXHCI's 15-port limit. Nothing sets the property on x86, so this probe-only
// driver does: the loader writes IODeviceTree:/anathema-usb/xhci@B,D,F (pci-location = bus<<16 | dev<<8 | func)
// with one port@N child per port it keeps (see crates/anathema-xboot/src/usbmap.rs).
//
// It matches every xHCI with a probe score above Apple's xHCI drivers, so its probe runs before theirs start, and
// it never attaches (probe returns nullptr). A controller with no node is left alone.

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pci/IOPCIDevice.h>

class AnathemaUSBMap : public IOService {
    OSDeclareDefaultStructors(AnathemaUSBMap)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
};

OSDefineMetaClassAndStructors(AnathemaUSBMap, IOService)

static bool readU32(IORegistryEntry *e, const char *key, UInt32 *out) {
    OSData *d = OSDynamicCast(OSData, e->getProperty(key));
    if (!d || d->getLength() != 4) {
        return false;
    }
    memcpy(out, d->getBytesNoCopy(), 4);
    return true;
}

IOService *AnathemaUSBMap::probe(IOService *provider, SInt32 *score) {
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci || pci->getProperty("IOPCIDeviceDeviceTreeEntry")) {
        return nullptr;
    }
    UInt32 want = (UInt32)pci->getBusNumber() << 16 | (UInt32)pci->getDeviceNumber() << 8 | pci->getFunctionNumber();
    IORegistryEntry *root = IORegistryEntry::fromPath("/anathema-usb", gIODTPlane);
    if (!root) {
        return nullptr;
    }
    // without the map Apple's driver makes its own choice of 15 ports: a lost one has to be in the log
    OSIterator *it = root->getChildIterator(gIODTPlane);
    if (!it) {
        IOLog("AnathemaUSBMap: no memory, the loader's port map is not used\n");
    } else {
        while (IORegistryEntry *ctl = OSDynamicCast(IORegistryEntry, it->getNextObject())) {
            UInt32 loc;
            if (!readU32(ctl, "pci-location", &loc) || loc != want) {
                continue;
            }
            unsigned ports = 0;
            OSIterator *pi = ctl->getChildIterator(gIODTPlane);
            if (pi) {
                while (pi->getNextObject()) {
                    ports++;
                }
                pi->release();
            }
            if (!pi || (ports && !pci->setProperty("IOPCIDeviceDeviceTreeEntry", ctl))) {
                IOLog("AnathemaUSBMap: %02x:%02x.%x: no memory, the loader's port map is not used\n",
                      want >> 16, want >> 8 & 0xff, want & 0xff);
            } else if (ports) {
                pci->setProperty("anathema-usb-map-ports", ports, 32);
                IOLog("AnathemaUSBMap: %02x:%02x.%x: %u root ports from the loader's map\n",
                      want >> 16, want >> 8 & 0xff, want & 0xff, ports);
            }
            break;
        }
        it->release();
    }
    root->release();
    return nullptr;
}
