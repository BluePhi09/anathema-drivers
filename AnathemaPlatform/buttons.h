// The power and Sleep buttons most PCs have as "fixed hardware": two bits of the PM1 status register that latch a press
// until somebody clears them (ACPI specification 4.8.2.2). Nobody else looks at them while macOS runs, so a press did
// nothing. No IOKit in here: test_buttons.cpp runs it on the host.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { kButtonPower = 1 << 8, kButtonSleep = 1 << 9 };     // in the status and in the enable register

struct FixedButtons {
    uint16_t status[2] = {}, enable[2] = {};    // ports of the blocks a and b, 0: none
    uint16_t has = 0;                           // the buttons this PC has this way
    uint16_t stuck = 0;                         // could not be cleared: not a press until it was seen clear

    static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

    // the FADT. false: no button of this kind, or registers that are not ports
    bool take(const uint8_t *t, size_t length) {
        if (!t || length < 116) return false;
        const uint32_t flags = le32(t + 112);
        if (flags & 1u << 20) return false;                             // reduced hardware: no such registers
        has = (flags & 1u << 4 ? 0 : kButtonPower) | (flags & 1u << 5 ? 0 : kButtonSleep);      // set: a device of its own, or none
        const uint8_t size = t[88];                                     // both registers of a block together
        if (!has || size < 4) return false;
        for (int i = 0; i < 2; i++) {
            uint64_t port = le32(t + 56 + 4 * i);
            const uint8_t *x = t + 148 + 12 * i;                        // the same as a generic address
            if (length >= 172 && x[0] == 1 && (le32(x + 4) || le32(x + 8))) port = le32(x + 4) | (uint64_t)le32(x + 8) << 32;
            if (!port || port + size > 0x10000) continue;
            status[i] = (uint16_t)port;
            enable[i] = (uint16_t)(port + size / 2);
        }
        return status[0] != 0;
    }
    // H: uint16_t in(uint16_t port); void out(uint16_t port, uint16_t value)
    template <class H> uint16_t read(H &h) {
        uint16_t bits = 0;
        for (uint16_t port : status) {
            const uint16_t v = port ? h.in(port) : 0;
            if (v != 0xffff) bits |= v;                                 // all ones: nothing answers there
        }
        return bits & has;
    }
    template <class H> void clear(H &h, uint16_t bits) {                // writing 1 clears a bit, 0 leaves the others
        for (uint16_t port : status) if (port && bits) h.out(port, bits);
    }
    // the buttons pressed since the last call, each once however long it was held
    template <class H> uint16_t poll(H &h) {
        const uint16_t now = read(h), pressed = now & ~stuck;
        stuck &= now;
        if (!pressed) return 0;
        clear(h, pressed);
        stuck |= read(h) & pressed;
        return pressed;
    }
    // After a sleep: the press that woke the PC is not another one. And ACPICA switches the power button's event on when it
    // wakes; with ACPI events running it would swallow the next press, for nobody has asked it for that event.
    template <class H> void woke(H &h) {
        for (uint16_t port : enable) {
            const uint16_t v = port ? h.in(port) : 0;
            if (v != 0xffff && v & has) h.out(port, v & ~has);
        }
        clear(h, has);
    }
};
