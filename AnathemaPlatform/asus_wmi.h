/* ASUS WMI (ACPI PNP0C14, _UID "ATK"): the Fn keys and the keyboard backlight. No kernel dependencies: test_asus_wmi.cpp.
 *
 * The firmware queues a key code in the device and does Notify (ATKD, 0xFF); _WED (0xFF) hands the codes out one by
 * one, 0xFFFFFFFF when there are none. Calls go through WMNB (instance, method, buffer) with ASCII method names as
 * 32-bit integers ("INIT", "DSTS", "DEVS"). Same interface as Linux's asus-wmi; the codes below are from its keymap and
 * from this machine's DSDT (the ones its _Qxx methods queue: 0x57/0x58 AC, 0x7B, 0xCF, 0xC4/0xC5 backlight). */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum : uint32_t {
    ASUS_METHOD_INIT = 0x54494E49,      /* "INIT": ATKP = 1, from then on the firmware queues events */
    ASUS_METHOD_DSTS = 0x53545344,      /* "DSTS": device status, argument: device id */
    ASUS_METHOD_DEVS = 0x53564544,      /* "DEVS": set a device, arguments: device id, value */
    ASUS_DEVID_KBD_BACKLIGHT = 0x00050021,
    ASUS_DSTS_PRESENCE = 0x00010000,
    ASUS_NO_EVENT = 0xFFFFFFFF,
};

/* The firmware's maker as its DSDT names it: an ACPI table's OEM ID, 6 bytes at offset 10. ASUS laptops say "_ASUS_"; the Fn
 * keys, the skipped _Q11 and the default event polling are for them. */
static inline int asus_firmware(const uint8_t *dsdt, size_t length) {
    static const char id[] = "_ASUS_";
    if (!dsdt || length < 36) return 0;
    for (int i = 0; i < 6; i++) if (dsdt[10 + i] != (uint8_t)id[i]) return 0;
    return 1;
}

/* WMNB's third argument: five little endian dwords (the AML makes fields at 0, 4, 8, 12 and 0x10 and fails on a shorter
 * buffer). Device or first argument first, then the value. */
enum { ASUS_ARGS_LEN = 20 };
static inline size_t asus_args(uint8_t out[ASUS_ARGS_LEN], uint32_t device, uint32_t value) {
    for (int i = 0; i < ASUS_ARGS_LEN; i++) out[i] = 0;
    for (int i = 0; i < 4; i++) { out[i] = (uint8_t)(device >> (8 * i)); out[4 + i] = (uint8_t)(value >> (8 * i)); }
    return ASUS_ARGS_LEN;
}

enum AsusKey {
    ASUS_KEY_NONE = 0,
    ASUS_KEY_KBD_UP,
    ASUS_KEY_KBD_DOWN,
    ASUS_KEY_KBD_TOGGLE,
    ASUS_KEY_TOUCHPAD_TOGGLE,
    ASUS_KEY_MIC_MUTE,
    ASUS_KEY_DISPLAY_OFF,
    ASUS_KEY_AIRPLANE,
    ASUS_KEY_AC_OUT,                /* 0x57: the adapter came out; the EC query already told powerd */
    ASUS_KEY_AC_IN,                 /* 0x58 */
    ASUS_KEY_OTHER,                 /* a code with a name in the table below, nothing to do for it */
};

static inline AsusKey asus_key(uint32_t code) {
    switch (code & 0xFF) {
    case 0xC4: return ASUS_KEY_KBD_UP;
    case 0xC5: return ASUS_KEY_KBD_DOWN;
    case 0xC7: return ASUS_KEY_KBD_TOGGLE;
    case 0x6B: return ASUS_KEY_TOUCHPAD_TOGGLE;
    case 0x7C: return ASUS_KEY_MIC_MUTE;
    case 0x35: return ASUS_KEY_DISPLAY_OFF;
    case 0x88: return ASUS_KEY_AIRPLANE;
    case 0x57: return ASUS_KEY_AC_OUT;
    case 0x58: return ASUS_KEY_AC_IN;
    case 0x7B: case 0xCF: case 0x30: case 0x31: case 0x32: case 0x61: case 0x86: case 0x7E: case 0x82: return ASUS_KEY_OTHER;
    default: return ASUS_KEY_NONE;
    }
}

/* Keyboard backlight: DSTS gives presence in bit 16 and the level (0..3) in the low seven bits; DEVS takes 0x80 | level. */
enum : uint32_t { ASUS_KBD_MAX = 3 };
static inline int asus_kbd_present(uint32_t dsts) { return dsts != ASUS_NO_EVENT && (dsts & ASUS_DSTS_PRESENCE) != 0; }
static inline uint32_t asus_kbd_level(uint32_t dsts) { uint32_t l = dsts & 0x7F; return l > ASUS_KBD_MAX ? ASUS_KBD_MAX : l; }
static inline uint32_t asus_kbd_value(uint32_t level) { return 0x80 | (level > ASUS_KBD_MAX ? ASUS_KBD_MAX : level); }
/* the level after a key; `last` is the lit level toggle goes back to (at least 1) */
static inline uint32_t asus_kbd_next(uint32_t level, AsusKey key, uint32_t last) {
    switch (key) {
    case ASUS_KEY_KBD_UP: return level < ASUS_KBD_MAX ? level + 1 : level;
    case ASUS_KEY_KBD_DOWN: return level ? level - 1 : 0;
    case ASUS_KEY_KBD_TOGGLE: return level ? 0 : (last ? (last > ASUS_KBD_MAX ? ASUS_KBD_MAX : last) : 1);
    default: return level;
    }
}
