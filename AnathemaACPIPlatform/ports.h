// QEMU's PCI Express port, as macOS is shown it. No IOKit in here: tests/ports_test.cpp.
#pragma once
#include <stdint.h>

// On a q35 machine QEMU plugs cards through ACPI unless told otherwise, and then its port (pcie-root-port) never learns
// of a card that was there from the start: it says that it reports whether its link is up, and that the link is down and
// the slot empty, while the card behind it answers. IOPCIFamily believes the port: it does not look at the bus behind it
// and turns the slot's power off. libvirt puts every device of a machine behind such a port, so there was no disk and no
// network. The two bits are answered as set while a card answers behind the port, which is what QEMU itself says with
// ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off. Nothing is written to the port, and nothing is remembered about
// the card: once it is gone, or its slot has no power, it does not answer and the port's own bits count again.
//
// Only QEMU has a port with this ID; a PC's ports are not looked at.

static const uint32_t kAnQemuPort = 0x000c1b36;         // device and vendor ID as register 0 has them

// The bus right behind a bridge, 0 if it has no number yet: 0 would be the bus the port itself is on
template <class Read8> static inline unsigned anBusBehind(unsigned bus, Read8 read8) {
    unsigned secondary = read8(0x19);
    return secondary > bus && secondary != 0xff ? secondary : 0;
}

// What a read of `width` bits at `reg` gives, where the port itself answered `value`. cardAnswers() is only asked where
// it makes a difference.
template <class Read8, class Card>
static inline uint32_t anPortStatus(unsigned reg, unsigned width, uint32_t value, Read8 read8, Card cardAnswers) {
    unsigned bytes = width / 8;
    if (reg < 0x40 || reg > 0xff || !(read8(0x06) & 0x10)) return value;
    unsigned express = read8(0x34) & 0xfc;
    for (unsigned n = 0; express >= 0x40 && read8(express) != 0x10; express = read8(express + 1) & 0xfc)
        if (++n == 48) return value;                    // a loop
    if (express < 0x40 || express > 0xe0) return value;
    uint32_t bits = 0;
    unsigned link = express + 0x13, slot = express + 0x1a;
    if (link >= reg && link < reg + bytes) bits |= 0x20u << (8 * (link - reg));     // link status, bit 13: link active
    if (slot >= reg && slot < reg + bytes) bits |= 0x40u << (8 * (slot - reg));     // slot status, bit 6: card present
    return (value & bits) != bits && cardAnswers() ? value | bits : value;
}
