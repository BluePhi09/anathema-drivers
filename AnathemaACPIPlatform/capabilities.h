// The order of a virtio device's PCI capabilities, as macOS is shown it. No IOKit in here: tests/capabilities_test.cpp.
#pragma once
#include <stdint.h>

// QEMU links each new capability at the head of the list, so on its virtio devices the list runs from the highest offset
// to the lowest. IOPCIDevice's search for "the next capability with this ID" remembers what it has seen by offset and
// then answers with the next one above, but follows the links where it has nothing remembered. A virtio device has four
// or five capabilities with the same ID (9, vendor specific), and AppleVirtIOPCITransport asks for one after the other:
// with descending links it goes round between two of them and never returns from start(), so there was no network and no
// disk on a virtio device. The specification gives the order no meaning except between two capabilities for the same
// virtio structure, where the first is the device's favourite; QEMU has only one of each.
//
// So the links are answered in ascending order: the pointer at 0x34 names the lowest capability, and each capability's
// second byte the next one above it. Nothing is written to the device, and nothing else is changed.

static const unsigned kAnVirtioVendor = 0x1af4;

// Bit n = a capability at offset 4n. 0 if there is no list, or not one to be trusted (a loop, a device that is gone).
template <class Read8> static inline uint64_t anCapabilities(Read8 read8) {
    if (!(read8(0x06) & 0x10)) return 0;                // status: no capability list
    uint64_t found = 0;
    for (unsigned at = read8(0x34) & 0xfc; at; at = read8(at + 1) & 0xfc) {
        uint64_t bit = 1ull << (at / 4);
        if (at < 0x40 || (found & bit)) return 0;
        found |= bit;
    }
    return found;
}

// What a read of `width` bits at `reg` gives, where the device itself answered `value`
template <class Read8> static inline uint32_t anOrderedCapabilities(unsigned reg, unsigned width, uint32_t value, Read8 read8) {
    unsigned bytes = width / 8;
    if (reg + bytes <= 0x34 || reg > 0xff) return value;
    if (reg > 0x34 && reg + bytes <= 0x40) return value;
    uint64_t caps = anCapabilities(read8);
    for (unsigned i = 0; caps && i < bytes; i++) {
        unsigned at = reg + i, cap;
        if (at == 0x34) cap = 0;                                                    // all of them are above
        else if (at >= 0x40 && at <= 0xff && (at & 3) == 1 && (caps >> (at / 4) & 1)) cap = at / 4;
        else continue;
        uint64_t above = cap == 63 ? 0 : caps >> (cap + 1) << (cap + 1);
        uint32_t next = above ? (uint32_t)__builtin_ctzll(above) * 4 : 0;
        value = (value & ~(0xffu << (8 * i))) | next << (8 * i);
    }
    return value;
}
