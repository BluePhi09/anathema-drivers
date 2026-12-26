// What a register read of a PCI function gives macOS. No IOKit in here: tests/rootread_test.cpp.
#pragma once
#include <stdint.h>
#include "capabilities.h"
#include "ports.h"

// Which functions are virtio devices and which are QEMU's ports, one bit each, learnt from the reads of the vendor ID that
// IOPCIFamily makes before anything else: a PC without such a device has no register read more often than before, and
// every one of its reads gives what the device itself answered.
struct AnRootKnown {
    volatile uint32_t virtio[0x10000 / 32], qemuPorts[0x10000 / 32];
};

static inline void anLearn(volatile uint32_t *known, unsigned id, bool is) {
    volatile uint32_t *word = &known[id / 32];
    uint32_t bit = 1u << (id & 31);
    if (is) __sync_fetch_and_or(word, bit);
    else if (*word & bit) __sync_fetch_and_and(word, ~bit);
}
static inline bool anKnownAs(const volatile uint32_t *known, unsigned id) { return known[id / 32] >> (id & 31) & 1; }

// Whether a card answers behind one of QEMU's ports, now. found(bus behind the port) is called when one does.
template <class Read, class Found>
static inline bool anCardBehind(unsigned bus, unsigned dev, unsigned fn, Read read, Found found) {
    unsigned behind = anBusBehind(bus, [=](unsigned r) { return read(bus, dev, fn, r, 8u); });
    if (!behind || (read(behind, 0u, 0u, 0u, 16u) & 0xffff) == 0xffff) return false;
    found(behind);
    return true;
}

// read(bus, dev, fn, reg, width) asks the hardware
template <class Read, class Found>
static inline uint32_t anRootRead(AnRootKnown &known, unsigned bus, unsigned dev, unsigned fn, unsigned reg, unsigned width,
                                  Read read, Found found) {
    uint32_t v = read(bus, dev, fn, reg, width);
    unsigned id = bus << 8 | dev << 3 | fn;
    // all ones is a device that doesn't answer now, not another one in its place
    if (reg == 0 && width >= 16 && (v & 0xffff) != 0xffff) {
        unsigned vendor = v & 0xffff;
        anLearn(known.virtio, id, vendor == kAnVirtioVendor);
        anLearn(known.qemuPorts, id, vendor == (kAnQemuPort & 0xffff) && read(bus, dev, fn, 0u, 32u) == kAnQemuPort);
    }
    auto read8 = [=](unsigned r) { return read(bus, dev, fn, r, 8u); };
    if (anKnownAs(known.virtio, id)) return anOrderedCapabilities(reg, width, v, read8);
    if (anKnownAs(known.qemuPorts, id))
        return anPortStatus(reg, width, v, read8, [=] { return anCardBehind(bus, dev, fn, read, found); });
    return v;
}
