// c++ -std=c++17 -Wall -o identity_test tests/identity_test.cpp && ./identity_test
#include "../identity.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

int main() {
    // QEMU's e1000e (0x020000), an Intel Wi-Fi card (0x028000), an "other" network controller
    assert(anBuiltinNetwork(0x020000, false));
    assert(anBuiltinNetwork(0x028000, false));
    assert(anBuiltinNetwork(0x028000 | 0x01, false));
    // the same Ethernet chip in a Thunderbolt dock is not built-in
    assert(!anBuiltinNetwork(0x020000, true));
    // storage, display, USB, bridges, audio are never marked
    for (uint32_t c : {0x010802u, 0x030000u, 0x0c0330u, 0x060400u, 0x040300u, 0x000000u, 0xff0000u, 0x0200u})
        assert(!anBuiltinNetwork(c, false));

    char s[33];
    const uint8_t ok[] = "C02XY1234PN5T";
    assert(anTextFromData(ok, sizeof(ok), s) && !strcmp(s, "C02XY1234PN5T"));
    const uint8_t padded[16] = {'A', 'B', 'C', 0, 'x'};
    assert(anTextFromData(padded, sizeof(padded), s) && !strcmp(s, "ABC"));
    const uint8_t unterminated[3] = {'A', 'B', 'C'};
    assert(anTextFromData(unterminated, 3, s) && !strcmp(s, "ABC"));
    const uint8_t empty[4] = {0};
    assert(!anTextFromData(empty, 4, s));
    const uint8_t space[] = "C02 1";
    assert(!anTextFromData(space, sizeof(space), s));
    uint8_t longer[40];
    memset(longer, 'A', sizeof(longer));
    assert(!anTextFromData(longer, sizeof(longer), s));
    puts("identity_test: ok");
}
