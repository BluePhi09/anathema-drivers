// host test for acpi_power.h: clang++ -std=gnu++17 -o /tmp/t test.cpp && /tmp/t
#include "acpi_power.h"
#include <assert.h>
#include <stdio.h>

int main() {
    BatteryInfo i;
    BatteryState s;
    const uint64_t bif[] = {1, 5000, 4000, 1, 11400, 400, 200, 100, 100};          // mAh units
    assert(battery_info(bif, 9, 0, &i) && i.full_mah == 4000 && i.design_mah == 5000 && !i.cycles);
    const uint64_t bix[] = {0, 0, 57000, 45600, 1, 11400, 0, 0, 321};              // mWh units, revision first
    assert(battery_info(bix, 9, 1, &i) && i.full_mah == 4000 && i.design_mah == 5000 && i.cycles == 321);
    const uint64_t dis[] = {1, 11400, 22800, 11100};                                // 1 A, 2000 mAh left
    assert(battery_state(dis, 4, &i, 0, &s));
    assert(s.percent == 50 && s.discharging && s.amperage_ma == -1000 && s.minutes == 120 && !s.full);
    const uint64_t chg[] = {2, 22800, 34200, 12000};
    assert(battery_state(chg, 4, &i, 1, &s) && s.charging && s.minutes == 30 && s.percent == 75);
    // An online pack at 99% is not full while firmware still reports charging.
    const uint64_t topoff[] = {2, 1140, 45144, 12500};
    assert(battery_state(topoff, 4, &i, 1, &s) && s.percent == 99 && s.charging && !s.full);
    // A complete/idle pack can report 99% because of fuel-gauge rounding.
    const uint64_t idle[] = {0, 0, 45144, 12500};
    assert(battery_state(idle, 4, &i, 1, &s) && s.percent == 99 && !s.charging && s.full);
    const uint64_t done[] = {0, 0, 45600, 12600};
    assert(battery_state(done, 4, &i, 1, &s) && s.full && s.percent == 100 && s.minutes == -1);
    const uint64_t unknown[] = {1, ACPI_UNKNOWN, ACPI_UNKNOWN, ACPI_UNKNOWN};
    assert(!battery_state(unknown, 4, &i, 0, &s));
    // UM5606WA BAT0 uses AML Ones on failed reads, including 64-bit Ones.
    const uint64_t invalid[] = {1, ~0ull, ~0ull, ~0ull};
    assert(!battery_state(invalid, 4, &i, 0, &s));
    const uint64_t partial[] = {1, ~0ull, 22800, ~0ull};
    assert(battery_state(partial, 4, &i, 0, &s) && !s.amperage_ma && s.minutes == -1 && s.voltage_mv == 11400);
    // numbers no battery has, in every place, each next to sane ones: shown is only what can be
    const uint64_t weird[] = {0, 1, 2, 5000, 11400, 0xffff, 0x7fffffff, 0x80000000, 0xfffffffe, ~0ull};
    for (uint32_t k = 0; k < 1000000; k++) {
        uint64_t o[9], m[4];
        for (int j = 0, q = k; j < 6; j++, q /= 10) (j < 3 ? o[(const int[]){0, 2, 4}[j]] : m[j - 3]) = weird[q % 10];
        o[1] = k % 7 ? 5000 : o[2]; o[3] = 1; m[3] = 11400;
        BatteryInfo w = {}; BatteryState t = {};
        if (!battery_info(o, 5, 0, &w) || !battery_state(m, 4, &w, k & 1, &t)) continue;
        assert(t.percent <= 100 && t.current_mah <= w.full_mah && t.minutes >= -1 && t.minutes < 0xffff);
        assert(t.discharging ? t.amperage_ma <= 0 : t.amperage_ma >= 0);
    }
    uint64_t lcd[52] = {90, 60};
    for (unsigned j = 2; j < 52; ++j) lcd[j] = (j - 1) * 2;
    assert(initial_brightness(lcd, 52, true, 98) == 88);
    assert(initial_brightness(lcd, 52, false, 98) == 58);
    lcd[1] = 61;
    assert(initial_brightness(lcd, 52, false, 98) == 98);
    assert(initial_brightness(lcd, 2, true, 98) == 98);
    uint16_t d, c;
    const uint8_t crs[] = {0x47, 1, 0x62, 0, 0x62, 0, 0, 1, 0x47, 1, 0x66, 0, 0x66, 0, 0, 1, 0x79, 0};
    ec_ports(crs, sizeof(crs), &d, &c);
    assert(d == 0x62 && c == 0x66);
    const uint8_t odd[] = {0x4b, 0x80, 0x02, 1, 0x4b, 0x84, 0x02, 1, 0x79, 0};
    ec_ports(odd, sizeof(odd), &d, &c);
    assert(d == 0x280 && c == 0x284);
    ec_ports(crs, 3, &d, &c);                                                       // truncated
    assert(d == 0x62 && c == 0x66);
    puts("acpi_power: ok");
}
