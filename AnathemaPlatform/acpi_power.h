/* ACPI battery (_BIF/_BIX/_BST) and embedded controller (_CRS) decoding. No kernel dependencies: test.cpp. */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define ACPI_UNKNOWN 0xffffffffull

struct BatteryInfo {
    uint32_t design_mah, full_mah, voltage_mv, cycles;
    int power_unit_mw;      /* the firmware counts in mW and mWh instead of mA and mAh */
    int guessed;            /* full_mah is the design capacity: the firmware's own number was missing or impossible */
};

struct BatteryState {
    uint32_t current_mah, percent, voltage_mv;
    int32_t amperage_ma;    /* negative while discharging */
    int32_t minutes;        /* to empty or to full; -1 unknown */
    int charging, discharging, critical, full;
    int voltage_known;      /* voltage_mv was read, not taken from the design */
};

/* mWh (or mW) to mAh (or mA) at the design voltage */
static inline uint32_t to_ma(uint64_t v, const BatteryInfo *i) {
    if (v >= ACPI_UNKNOWN) return 0;
    if (!i->power_unit_mw) return (uint32_t)v;
    return i->voltage_mv ? (uint32_t)(v * 1000 / i->voltage_mv) : 0;
}

/* n: the numeric elements of the package (0 for the string ones). extended: _BIX, which starts with a revision */
static inline int battery_info(const uint64_t *n, size_t count, int extended, BatteryInfo *i) {
    size_t base = extended ? 1 : 0;
    if (count < base + 5) return 0;
    i->power_unit_mw = n[base] == 0;
    i->voltage_mv = n[base + 4] >= ACPI_UNKNOWN ? 11400 : (uint32_t)n[base + 4];
    i->design_mah = to_ma(n[base + 1], i);
    i->full_mah = to_ma(n[base + 2], i);
    /* 0xFFFF out of a 16-bit field would make a half full battery an empty one; a new battery may well beat its design */
    i->guessed = i->design_mah && (!i->full_mah || (uint64_t)i->full_mah * 2 > (uint64_t)i->design_mah * 3);
    if (i->guessed) i->full_mah = i->design_mah;
    i->cycles = extended && count > 8 && n[8] < ACPI_UNKNOWN ? (uint32_t)n[8] : 0;
    return i->full_mah != 0;
}

/* _BST: state, present rate, remaining capacity, present voltage. online: the AC adapter is connected */
static inline int battery_state(const uint64_t *n, size_t count, const BatteryInfo *i, int online, BatteryState *s) {
    if (count < 4 || n[2] >= ACPI_UNKNOWN || !i->full_mah) return 0;
    s->discharging = (n[0] & 1) != 0;
    s->charging = !s->discharging && (n[0] & 2) != 0;
    s->critical = (n[0] & 4) != 0;
    s->voltage_known = n[3] < ACPI_UNKNOWN;
    s->voltage_mv = n[3] >= ACPI_UNKNOWN ? i->voltage_mv : (uint32_t)n[3];
    uint32_t rate = to_ma(n[1], i);
    if (rate > 1000000) rate = 0;                                /* no battery gives 1000 A: nonsense, so unknown */
    s->amperage_ma = s->discharging ? -(int32_t)rate : (int32_t)rate;
    s->current_mah = to_ma(n[2], i);
    if (s->current_mah > i->full_mah) s->current_mah = i->full_mah;
    s->percent = (uint32_t)(((uint64_t)s->current_mah * 100 + i->full_mah / 2) / i->full_mah);
    s->full = online && !s->charging && !s->discharging && s->percent >= 99;
    uint64_t minutes = 0xffff;                                   /* macOS's own unknown; so is a longer time, from a rate next to nothing */
    if (rate && s->discharging) minutes = (uint64_t)s->current_mah * 60 / rate;
    if (rate && s->charging) minutes = (uint64_t)(i->full_mah - s->current_mah) * 60 / rate;
    s->minutes = minutes < 0xffff ? (int32_t)minutes : -1;
    return 1;
}

/* the embedded controller's ports from its _CRS resource buffer: the first i/o descriptor is data, the second
 * command/status. Leaves the standard 0x62/0x66 when the buffer says otherwise nothing usable. */
static inline void ec_ports(const uint8_t *crs, size_t len, uint16_t *data, uint16_t *command) {
    uint16_t found[2];
    int n = 0;
    *data = 0x62;
    *command = 0x66;
    for (size_t i = 0; i < len && n < 2;) {
        uint8_t tag = crs[i];
        size_t size;
        if (tag & 0x80) {
            if (i + 3 > len) break;
            size = 3 + (crs[i + 1] | (size_t)crs[i + 2] << 8);
        } else {
            size = 1 + (tag & 7);
        }
        if (i + size > len || (tag >> 3) == 0x0f) break;        /* end tag */
        if (tag == 0x47) found[n++] = (uint16_t)(crs[i + 2] | crs[i + 3] << 8);       /* io port */
        if (tag == 0x4b) found[n++] = (uint16_t)(crs[i + 1] | crs[i + 2] << 8);       /* fixed io port */
        i += size;
    }
    if (n == 2) { *data = found[0]; *command = found[1]; }
}

// With no _BQC, initialize the logical slider from the relevant _BCL
// default only if it is a real step. This does not set the panel.
static inline uint32_t initial_brightness(const uint64_t *levels, size_t count, bool on_ac, uint32_t range) {
    if (!levels || count < 4) return range;
    uint64_t low = levels[2], high = low, target = levels[on_ac ? 0 : 1];
    bool present = false;
    for (size_t i = 2; i < count; ++i) {
        if (levels[i] >= ACPI_UNKNOWN) return range;
        if (levels[i] < low) low = levels[i];
        if (levels[i] > high) high = levels[i];
        if (levels[i] == target) present = true;
    }
    if (!present || high == low) return range;
    return (uint32_t)(((target - low) * range + (high - low) / 2) / (high - low));
}
