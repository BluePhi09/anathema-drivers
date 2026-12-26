// host test for amdgpio.h against fake registers: clang++ -std=gnu++17 -o /tmp/t test.cpp && /tmp/t
#include "amdgpio.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

struct Fake {
    uint32_t reg[0x400 / 4] = {};
    std::vector<int> seen;
};
static uint32_t rd(void *c, uint32_t r) { return ((Fake *)c)->reg[r / 4]; }
static void wr(void *c, uint32_t r, uint32_t v) { ((Fake *)c)->reg[r / 4] = v; }
static int took(void *c, int pin) { ((Fake *)c)->seen.push_back(pin); return pin == 8; }

int main() {
    // GpioInt (Level, ActiveLow): level, active low, interrupt still off; other bits kept
    uint32_t r = amdgpio_intr_conf(AMDGPIO_CONF_TXSTATE_EN | AMDGPIO_CONF_INT_EN | AMDGPIO_CONF_ACTBOTH | 0x20,
                                   LR_GPIO_LEVEL | LR_GPIO_ACTLO);
    assert(r == (AMDGPIO_CONF_LEVEL | AMDGPIO_CONF_ACTLO | 0x20));
    assert(amdgpio_intr_conf(0, LR_GPIO_EDGE | LR_GPIO_ACTHI) == 0);
    assert(amdgpio_intr_conf(0, LR_GPIO_EDGE | LR_GPIO_ACTBOTH) == AMDGPIO_CONF_ACTBOTH);

    Fake f;
    amdgpio_regs regs = {rd, wr, &f};
    // group 2 (pins 8..11) and group 15 (pins 60..63: 63 is the master register) and group 45 (180..183)
    f.reg[AMDGPIO_IRQ_STS / 4] = 1u << 2 | 1u << 15;
    f.reg[AMDGPIO_IRQ_STS / 4 + 1] = 1u << (45 - 32);
    f.reg[AMDGPIO_IRQ_MASTER / 4] = 0x8000;
    assert(amdgpio_intr(&regs, 0x8000 | AMDGPIO_IRQ_MASTER_EOI, 184, took, &f) == 1);
    std::vector<int> want = {8, 9, 10, 11, 60, 61, 62, 180, 181, 182, 183};
    assert(f.seen == want);
    assert(f.reg[AMDGPIO_IRQ_MASTER / 4] == (0x8000 | AMDGPIO_IRQ_MASTER_EOI));   // the end of interrupt, always
    f.seen.clear();
    f.reg[AMDGPIO_IRQ_STS / 4] = 0; f.reg[AMDGPIO_IRQ_STS / 4 + 1] = 0; f.reg[AMDGPIO_IRQ_MASTER / 4] = 0;
    assert(amdgpio_intr(&regs, 0x8000 | AMDGPIO_IRQ_MASTER_EOI, 184, took, &f) == 0 && f.seen.empty());
    assert(f.reg[AMDGPIO_IRQ_MASTER / 4] == (0x8000 | AMDGPIO_IRQ_MASTER_EOI));   // what the driver keeps, not what was read
    puts("amdgpio: ok");
}
