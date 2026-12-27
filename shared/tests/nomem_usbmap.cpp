// AnathemaUSBMap: the port map is on the controller whole or not at all, and the log says which
#include "../test_nomem.h"
typedef int32_t SInt32;
static IORegistryPlane *const gIODTPlane = nullptr;
#include "driver.inc"
int main() {
    everyPlace("usbmap", [](bool) {
        const int want = failAt; failAt = 0;
        auto *pci = new IOPCIDevice; auto *root = new IORegistryEntry, *ctl = new IORegistryEntry, *port = new IORegistryEntry;
        const uint32_t where = 0; auto *d = OSData::withBytes(&where, 4); ctl->setProperty("pci-location", d); d->release();
        root->children = {ctl}; ctl->children = {port, port, port}; IORegistryEntry::paths["/anathema-usb"] = root;
        auto *m = new AnathemaUSBMap; SInt32 score = 0;
        asked = 0; failAt = want;
        CHECK(!m->probe(pci, &score), "it wants to stay");
        failAt = want; const bool all = !want || asked < want;
        const bool map = pci->getProperty("IOPCIDeviceDeviceTreeEntry") == ctl;
        CHECK(map || !all, "no map with memory");
        CHECK(map == !!strstr(lastLog, "3 root ports"), "map %d, but the log does not say so", map);
        CHECK(map || logLines == 1 || want == 1, "no map: %u lines", (unsigned)logLines);     // the first: as if the loader left none
        const int n = asked; m->release(); pci->release(); IORegistryEntry::paths.clear(); root->release(); ctl->release(); port->release(); asked = n;
    });
    return bad != 0;
}
