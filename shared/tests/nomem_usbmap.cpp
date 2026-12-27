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
    /* odd entries from the loader: the ones beside them still count, and no wrong controller gets a map */
    failAt = 0;
    auto entry = [](const void *p, size_t n, int ports) { auto *e = new IORegistryEntry; if (p) { auto *d = OSData::withBytes(p, n); e->setProperty("pci-location", d); d->release(); }
        for (int i = 0; i < ports; i++) e->children.push_back(new IORegistryEntry); return e; };
    const uint8_t zero[8] = {}; const uint32_t other = 1, high = 0x80000000, ones = ~0u, here = 0;
    auto *text = new IORegistryEntry; auto *str = OSString::withCString("0"); text->setProperty("pci-location", str); text->children = {new IORegistryEntry};
    const std::vector<OSObject *> odd = {entry(nullptr, 0, 3), entry(zero, 0, 3), entry(zero, 1, 3), entry(zero, 3, 3), entry(zero, 5, 3), entry(zero, 8, 3), entry(&other, 4, 3), entry(&high, 4, 3), entry(&ones, 4, 3), text};
    struct { const char *name; std::vector<OSObject *> list; int ports; } tries[] = {
        {"only odd ones", odd, 0}, {"an empty node", {}, 0}, {"no port", {entry(&here, 4, 0)}, 0}, {"no port, then one that has some", {entry(&here, 4, 0), entry(&here, 4, 2)}, 0},
        {"odd ones, then the right one", odd, 5}, {"300 ports", {entry(&here, 4, 300)}, 300}, {"twice", {entry(&here, 4, 2), entry(&here, 4, 7)}, 2}};
    tries[4].list.push_back(entry(&here, 4, 5));
    for (auto &t : tries) {
        auto *pci = new IOPCIDevice; auto *root = new IORegistryEntry; root->children = t.list; IORegistryEntry::paths["/anathema-usb"] = root;
        auto *m = new AnathemaUSBMap; SInt32 score = 0; lastLog[0] = 0;
        CHECK(!m->probe(pci, &score), "%s: it wants to stay", t.name);
        auto *got = (IORegistryEntry *)pci->getProperty("IOPCIDeviceDeviceTreeEntry");
        CHECK(!got == !t.ports && (!got || (int)got->children.size() == t.ports), "%s: map %d", t.name, got ? (int)got->children.size() : 0);
        char want[40]; snprintf(want, sizeof(want), "%d root ports", t.ports);
        CHECK(t.ports ? !!strstr(lastLog, want) : !lastLog[0], "%s: the log says '%s'", t.name, lastLog);
        m->release(); pci->release(); IORegistryEntry::paths.clear(); root->release();
    }
    return bad != 0;
}
