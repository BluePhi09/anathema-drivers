// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
#include "Arc.h"

class AnathemaArcProbe : public IOService {
    OSDeclareDefaultStructors(AnathemaArcProbe)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
};
OSDefineMetaClassAndStructors(AnathemaArcProbe, IOService)

IOService *AnathemaArcProbe::probe(IOService *provider, SInt32 *) {
    // Off unless asked for: every installation carries this kext, and a diagnostic has no business on other people's PCs.
    uint32_t wanted = 0;
    PE_parse_boot_argn(arc::bootSwitch, &wanted, sizeof(wanted));
    if (!arc::allowed(wanted)) return nullptr;
    auto *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return nullptr;
    const auto id = pci->configRead16(kIOPCIConfigDeviceID);
    const auto family = arc::identify(pci->configRead16(kIOPCIConfigVendorID),
                                      id, pci->configRead8(0x0b));
    if (family == arc::Family::unknown) return nullptr;

    // BAR2 is a candidate address window. Its size does not measure VRAM.
    const auto revision = pci->configRead8(0x08);
    auto *bar0 = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    const uint64_t bar0Bytes = bar0 ? bar0->getLength() : 0;
    arc::Range window{};
    if (auto *mem = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2))
        window = {mem->getPhysicalAddress(), mem->getLength()};
    arc::Console console{};
    PE_Video v{};
    auto *platform = getPlatform();
    if (platform && platform->getConsoleInfo(&v) == kIOReturnSuccess)
        console = {(uint64_t)v.v_baseAddr, v.v_width, v.v_height, v.v_rowBytes, v.v_depth};
    const auto layout = arc::inspect(window, console);
    IOLog("AnathemaArcProbe 8086:%04x rev=%02x %s BAR0=%lluMiB BAR2=%lluMiB console=%llux%llu pitch=%llu depth=%llu %s\n",
          (unsigned)id, (unsigned)revision, family == arc::Family::dg2 ? "DG2" : "MTL",
          (unsigned long long)(bar0Bytes >> 20), (unsigned long long)(window.bytes >> 20), (unsigned long long)console.width,
          (unsigned long long)console.height, (unsigned long long)console.pitch,
          (unsigned long long)console.depth, arc::describe(layout.status));
    // Decline every match so the firmware framebuffer can continue normally.
    return nullptr;
}
