/* Laptop hot keys: which firmware event is which key, and the HID reports that deliver it. No kernel dependencies:
 * test_hotkeys.cpp.
 *
 * On the UM5606WA (DSDT, read with iasl) the function row reaches the OS three ways:
 *   - brightness F5/F6: EC queries 0x0E/0x0F, whose AML does Notify (LCD, 0x87/0x86). AnathemaBacklight handles the
 *     notification and presses the brightness key (below) as well as moving the panel.
 *   - mute/volume F1..F3: EC queries 0x13/0x14/0x15. For Windows 8 and later (MSOS, true for any unknown OS) the AML has
 *     the EC inject the PS/2 scancodes E0 20 / E0 2E / E0 30 into the keyboard controller, which AnathemaPS2 already turns
 *     into the consumer keys; below Windows 8 it queues ATK 0x32/0x31/0x30 instead (also mapped here).
 *   - F7: EC query 0x11 injects LeftWin+P (the Windows display switch): macOS would see Cmd+P, so the query is not run
 *     and AirPlay is pressed instead.
 *   - the rest through ASUS WMI (ATK), codes from _QA0.._Qxx IANE calls and Linux's asus-nb-wmi keymap: 0x7C microphone
 *     (query 0x78), 0x82 camera, 0x40/0x41/0x43/0x45 media keys.
 * macOS has no keys for microphone, camera or AirPlay: they are delivered as F18, F19 and F17, which Shortcuts or a helper
 * can bind. Muting the microphone or the camera itself is up to whatever binds them. */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum HotKey {
    HK_NONE = 0,
    HK_BRIGHT_UP, HK_BRIGHT_DOWN, HK_PLAY_PAUSE, HK_NEXT, HK_PREV, HK_STOP, HK_MUTE, HK_VOL_DOWN, HK_VOL_UP, /* consumer page */
    HK_AIRPLAY, HK_MIC, HK_CAMERA,                                                                            /* F17, F18, F19 */
    HK_COUNT
};

/* Report 1: the consumer usages below, bit n for entry n, in two bytes. Report 2: keyboard F17..F19, one bit each. */
static const uint16_t hk_consumer_usages[9] = {0x6F, 0x70, 0xCD, 0xB5, 0xB6, 0xB7, 0xE2, 0xEA, 0xE9};
enum { HK_KEYBOARD_FIRST = 0x6C /* F17 */ };

static const uint8_t hk_descriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,                                   /* a keyboard, so that it is one to macOS */
    0x85, 0x01, 0x05, 0x0c, 0x15, 0x00, 0x25, 0x01,                       /* report 1, consumer page */
    0x09, 0x6f, 0x09, 0x70, 0x09, 0xcd, 0x09, 0xb5, 0x09, 0xb6, 0x09, 0xb7, 0x09, 0xe2, 0x09, 0xea, 0x09, 0xe9,
    0x75, 0x01, 0x95, 0x09, 0x81, 0x02, 0x75, 0x07, 0x95, 0x01, 0x81, 0x01,
    0x85, 0x02, 0x05, 0x07, 0x19, 0x6c, 0x29, 0x6e, 0x15, 0x00, 0x25, 0x01, /* report 2, keyboard page F17..F19 */
    0x75, 0x01, 0x95, 0x03, 0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x01,
    0xc0,
};

static inline int hk_consumer_bit(HotKey k) { return k >= HK_BRIGHT_UP && k <= HK_VOL_UP ? (int)k - HK_BRIGHT_UP : -1; }
static inline int hk_keyboard_bit(HotKey k) { return k >= HK_AIRPLAY && k <= HK_CAMERA ? (int)k - HK_AIRPLAY : -1; }

/* the bytes of the input report that has `k` down (or up: all zero), given which keys are already down */
struct HotKeyState { uint16_t consumer; uint8_t keyboard; };
static inline size_t hk_report(HotKeyState *s, HotKey k, int down, uint8_t out[3]) {
    int c = hk_consumer_bit(k), f = hk_keyboard_bit(k);
    if (c >= 0) {
        if (down) s->consumer = (uint16_t)(s->consumer | (1u << c)); else s->consumer = (uint16_t)(s->consumer & ~(1u << c));
        out[0] = 1; out[1] = (uint8_t)s->consumer; out[2] = (uint8_t)(s->consumer >> 8);
        return 3;
    }
    if (f >= 0) {
        if (down) s->keyboard = (uint8_t)(s->keyboard | (1u << f)); else s->keyboard = (uint8_t)(s->keyboard & ~(1u << f));
        out[0] = 2; out[1] = s->keyboard;
        return 2;
    }
    return 0;
}

/* EC queries (the _Qxx numbers). 0x0E/0x0F are pressed by AnathemaBacklight, with the panel; the volume ones by the PS/2
 * scancodes their AML injects; so here only the query that must not run, and the one that has no AML of its own. */
static inline int hk_ec_skips_aml(uint8_t query) { return query == 0x11; }
static inline HotKey hk_from_ec_query(uint8_t query) { return query == 0x11 ? HK_AIRPLAY : HK_NONE; }

/* ASUS WMI key codes */
static inline HotKey hk_from_atk(uint32_t code) {
    switch (code & 0xFF) {
    case 0x30: return HK_VOL_UP;
    case 0x31: return HK_VOL_DOWN;
    case 0x32: return HK_MUTE;
    case 0x40: return HK_PREV;
    case 0x41: return HK_NEXT;
    case 0x43: return HK_STOP;
    case 0x45: return HK_PLAY_PAUSE;
    case 0x7C: return HK_MIC;
    case 0x82: return HK_CAMERA;
    default: return HK_NONE;
    }
}