// c++ -std=c++17 -Wall -o /tmp/t tests/irq_test.cpp && /tmp/t
#include "../irq.h"
#include <cassert>
#include <cstdio>

int main() {
    const uint8_t edgeHigh = 0, levelLow = kAnIRQLevel | kAnIRQActiveLow;
    assert(anOverrideFlags(0x0000) == edgeHigh);        // conforms to ISA
    assert(anOverrideFlags(0x0005) == edgeHigh);        // says so
    assert(anOverrideFlags(0x000f) == levelLow);        // IRQ 9 on every PC
    assert(anOverrideFlags(0x0007) == kAnIRQActiveLow);

    uint32_t gsi[16];
    uint8_t flags[16] = {};
    for (int i = 0; i < 16; i++) gsi[i] = i;
    gsi[0] = 2;
    flags[9] = levelLow;
    uint16_t overridden = 1 << 0 | 1 << 9;              // the usual MADT, an ASUS M712UA's too
    auto is = [&](uint32_t irq, uint8_t crs, uint32_t g, uint8_t f) {
        AnInterrupt r = anISAInterrupt(irq, crs, overridden, gsi, flags);
        return r.gsi == g && r.flags == f;
    };
    assert(is(0, edgeHigh, 2, edgeHigh));
    assert(is(9, edgeHigh, 9, levelLow));
    assert(is(1, edgeHigh, 1, edgeHigh));               // ASUS M712UA: IRQNoFlags, no override
    assert(is(1, levelLow, 1, levelLow));               // ASUS K3502ZA: level, active low, no override
    overridden |= 1 << 1;                               // an override that says edge, active high for IRQ 1
    assert(is(1, levelLow, 1, edgeHigh));               // was taken for no override: the _CRS won
    flags[1] = levelLow;
    assert(is(1, edgeHigh, 1, levelLow));
    assert(is(40, levelLow, 40, levelLow));
    puts("irq: ok");
}
