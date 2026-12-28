// What macOS is told about the machine's identity. Plain C++, tested on the host (tests/identity_test.cpp).
// Copyright Anathema. The serial number, MLB and ROM from the loader's optional identity began as Aiyan Chowdhury's, pull request 499 of
// summythq/anathema.
#pragma once
#include <stdint.h>
#include <stddef.h>

// Whether a PCI function is one of the PC's own network ports, which macOS marks IOBuiltin as an Intel Mac's
// platform does (IONetworkInterface takes it from "built-in" on the controller's provider, and only a built-in port
// becomes the primary interface, en0). Every network controller (base class 0x02: Ethernet, 802.11 and the others)
// counts, except one reached through a Thunderbolt tunnel, which is a plugged-in adapter as on a Mac.
// `classCode` is the PCI "class-code" property: base class << 16 | subclass << 8 | programming interface.
static inline bool anBuiltinNetwork(uint32_t classCode, bool tunnelled) {
    return !tunnelled && (classCode >> 16) == 0x02;
}

// A short text property of the device tree root ("serial-number", which the loader puts there only for a generated
// identity, or "model"): the text up to the first NUL, if it is 1..32 printable ASCII characters. Copies it to `out`
// (at least 33 bytes) and returns true; anything else gives false and no serial.
static inline bool anTextFromData(const uint8_t *d, size_t len, char *out) {
    size_t n = 0;
    while (n < len && d[n]) n++;
    if (n == 0 || n > 32) return false;
    for (size_t i = 0; i < n; i++)
        if (d[i] < 0x21 || d[i] > 0x7e) return false;
    for (size_t i = 0; i < n; i++) out[i] = (char)d[i];
    out[n] = 0;
    return true;
}
