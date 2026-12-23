// Trigger and polarity of the ISA interrupts 0 to 15, from the MADT and a device's _CRS. No kernel dependencies:
// tests/irq_test.cpp.
#pragma once
#include <stdint.h>

enum { kAnIRQLevel = 1, kAnIRQActiveLow = 2 };

struct AnInterrupt { uint32_t gsi; uint8_t flags; };

/* the flags word of an interrupt source override; "conforms to the bus" is edge and active high for ISA */
static inline uint8_t anOverrideFlags(uint16_t inti) {
    return (uint8_t)((((inti >> 2) & 3) == 3 ? kAnIRQLevel : 0) | ((inti & 3) == 3 ? kAnIRQActiveLow : 0));
}

/* An IRQ descriptor of a _CRS. Where the MADT has an entry for that interrupt, it decides, also when it says edge and
 * active high: some laptop makers put the right thing for the keyboard's IRQ 1 there and leave the _CRS wrong (level,
 * active low). Without an entry the _CRS does: Zen 3+ and 12th gen Intel laptops have IRQ 1 active low and say so only
 * there. */
static inline AnInterrupt anISAInterrupt(uint32_t irq, uint8_t crs, uint16_t overridden, const uint32_t *gsi, const uint8_t *flags) {
    if (irq >= 16 || !(overridden >> irq & 1)) return { irq, crs };
    return { gsi[irq], flags[irq] };
}
