/* PS/2 scancodes and mouse packets to HID reports. No kernel dependencies, so test.cpp checks it on the host. */
#pragma once
#include <stdint.h>

/* the ACPI ids of PS/2 keyboards and mice (the PNP ids of the "keyboards" and "mouse devices" classes, and what laptop
 * makers use besides). Laptops often have an id of their own and one of these as the compatible id (ATK3001, PNP030B). */
static const char *const ps2_keyboard_ids[] = {
    "PNP0303", "PNP030B", "PNP0300", "PNP0301", "PNP0302", "PNP0304", "PNP0305", "PNP0306", "PNP0307", "PNP0308",
    "PNP0309", "PNP030A", "PNP0320", "PNP0343", "PNP0344", "PNP0345", "MSFT0001", "ATK3001",
};
static const char *const ps2_mouse_ids[] = {
    "PNP0F13", "PNP0F03", "PNP0F0B", "PNP0F0E", "PNP0F12", "PNP0F19", "PNP0F1C", "MSFT0003",
};
enum { PS2_KEYBOARD_IDS = sizeof(ps2_keyboard_ids) / sizeof(ps2_keyboard_ids[0]),
       PS2_MOUSE_IDS = sizeof(ps2_mouse_ids) / sizeof(ps2_mouse_ids[0]) };

/* bytes that came at the wrong moment, with the controller's status for each */
struct PS2Kept { uint8_t byte[16], status[16]; int n; };
static inline void ps2_keep(PS2Kept *k, uint8_t b, uint8_t status) {
    if (k->n < 16) { k->byte[k->n] = b; k->status[k->n++] = status; }
}

/* sends a byte to a device and waits for its acknowledge. Bytes that were on their way (a key going up) come first and
 * are kept; a device that asks for it (0xfe) gets the byte again. next: the device's next byte, or -1 after a while */
template <typename Send, typename Next, typename Keep> static inline bool ps2_acknowledged(Send send, Next next, Keep keep) {
    for (int tries = 0; tries < 3; tries++) {
        if (!send()) return false;
        int b = -1;
        for (int i = 0; i < 16 && (b = next()) >= 0 && b != 0xfa && b != 0xfe; i++) keep((uint8_t)b);
        if (b != 0xfe) return b == 0xfa;
    }
    return false;
}

struct PS2Keyboard {
    uint8_t modifiers;
    uint8_t keys[6];
    uint16_t consumer;  /* what ps2_consumer[] lists, a bit each */
    uint8_t prefix;     /* 0xe0 seen */
    uint8_t skip;       /* bytes left of the pause key sequence */
};

enum { PS2_NOTHING = 0, PS2_KEYS = 1, PS2_CONSUMER = 2, PS2_PLUGGED = 4 /* a keyboard that has just got power */ };

/* scancode set 1 (the controller's translation of set 2) to keyboard page usages */
static const uint8_t ps2_usage[0x80] = {
    0,    0x29, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2d, 0x2e, 0x2a, 0x2b, /* 00 */
    0x14, 0x1a, 0x08, 0x15, 0x17, 0x1c, 0x18, 0x0c, 0x12, 0x13, 0x2f, 0x30, 0x28, 0xe0, 0x04, 0x16, /* 10 */
    0x07, 0x09, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x33, 0x34, 0x35, 0xe1, 0x31, 0x1d, 0x1b, 0x06, 0x19, /* 20 */
    0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xe5, 0x55, 0xe2, 0x2c, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, /* 30 */
    0x3f, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5f, 0x60, 0x61, 0x56, 0x5c, 0x5d, 0x5e, 0x57, 0x59, /* 40 */
    0x5a, 0x5b, 0x62, 0x63, 0,    0,    0x64, 0x44, 0x45, 0x67, 0,    0,    0,    0,    0,    0,    /* 50: 59 keypad = */
    0,    0,    0,    0,    0x68, 0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x6e, 0x6f, 0x70, 0x71, 0x72, 0,    /* 60: F13 to F23 */
    0x88, 0,    0,    0x87, 0,    0,    0x73, 0,    0,    0x8a, 0,    0x8b, 0,    0x89, 0x85, 0,    /* 70: F24, and the keys only Japanese and Brazilian keyboards have */
};

/* the keys of the consumer page: e0 and this code, usage. Their place here is their bit in the report */
static const struct { uint8_t code, usage; } ps2_consumer[] = {
    {0x20, 0xe2}, {0x2e, 0xea}, {0x30, 0xe9},                   /* mute, volume down, up */
    {0x22, 0xcd}, {0x24, 0xb7}, {0x19, 0xb5}, {0x10, 0xb6},     /* play or pause, stop, next, previous */
    {0x5e, 0x30}, {0x5f, 0x32},                                 /* power, sleep */
};
/* Power and Sleep, as bits. macOS 27.3 (loginwindow) takes less than 350 ms for a mistake and more than 1500 ms for the
   wish to be asked; a tap on a key made for it is neither, so it looks at least this long */
enum { PS2_HELD_KEYS = 3 << 7, PS2_HELD_MS = 750 };
enum { PS2_CONSUMER_KEYS = sizeof(ps2_consumer) / sizeof(ps2_consumer[0]) };

static inline uint8_t ps2_usage_e0(uint8_t c) {
    switch (c) {
    case 0x1c: return 0x58; case 0x1d: return 0xe4; case 0x35: return 0x54; case 0x37: return 0x46;
    case 0x38: return 0xe6; case 0x47: return 0x4a; case 0x48: return 0x52; case 0x49: return 0x4b;
    case 0x4b: return 0x50; case 0x4d: return 0x4f; case 0x4f: return 0x4d; case 0x50: return 0x51;
    case 0x51: return 0x4e; case 0x52: return 0x49; case 0x53: return 0x4c; case 0x5b: return 0xe3;
    case 0x5c: return 0xe7; case 0x5d: return 0x65;
    default: return 0;
    }
}

/* feeds one byte from the keyboard; the return value says which report changed */
static inline int ps2_key_byte(PS2Keyboard *k, uint8_t b) {
    if (k->skip) { k->skip--; return PS2_NOTHING; }
    if (b == 0xe1) { k->skip = 5; return PS2_NOTHING; }          /* pause: e1 1d 45 e1 9d c5 */
    if (b == 0xe0) { k->prefix = 1; return PS2_NOTHING; }
    int e0 = k->prefix;
    k->prefix = 0;
    /* A keyboard that has just got power says 0xaa. It is also the left shift going up, but one that was down: what the old
     * keyboard held goes up */
    if (b == 0xaa && !e0 && !(k->modifiers & 2)) {
        uint8_t held = k->modifiers;
        for (uint8_t &key : k->keys) { held |= key; key = 0; }
        const int consumer = k->consumer ? PS2_CONSUMER : 0;
        k->modifiers = 0;
        k->consumer = 0;
        return PS2_PLUGGED | (held ? PS2_KEYS : 0) | consumer;
    }
    uint8_t code = b & 0x7f;
    int down = !(b & 0x80);
    if (e0) {
        for (int i = 0; i < PS2_CONSUMER_KEYS; i++) {
            if (ps2_consumer[i].code != code) continue;
            const uint16_t before = k->consumer, bit = (uint16_t)(1 << i);
            k->consumer = down ? (before | bit) : (before & ~bit);
            return before != k->consumer ? PS2_CONSUMER : PS2_NOTHING;
        }
    }
    uint8_t u = e0 ? ps2_usage_e0(code) : ps2_usage[code];
    if (!u) return PS2_NOTHING;
    if (u >= 0xe0) {
        uint8_t before = k->modifiers, bit = (uint8_t)(1 << (u - 0xe0));
        k->modifiers = down ? (before | bit) : (before & ~bit);
        return before != k->modifiers ? PS2_KEYS : PS2_NOTHING;
    }
    for (int i = 0; i < 6; i++) {
        if (k->keys[i] != u) continue;
        if (down) return PS2_NOTHING;                             /* typematic repeat */
        k->keys[i] = 0;
        return PS2_KEYS;
    }
    if (!down) return PS2_NOTHING;
    for (int i = 0; i < 6; i++)
        if (!k->keys[i]) { k->keys[i] = u; return PS2_KEYS; }
    return PS2_NOTHING;
}

enum PS2MouseID : uint8_t { PS2_BASIC = 0, PS2_WHEEL = 3, PS2_EXPLORER = 4 };

/* Sample rates 200/100/80 unlock the wheel. Only wheel mice need the second probe for buttons 4 and 5. */
template<class Send, class Read>
static inline PS2MouseID ps2_mouse_probe(Send send, Read read) {
    auto identify = [&](uint8_t middle) -> int {
        const uint8_t sequence[] = {0xf3, 200, 0xf3, middle, 0xf3, 80, 0xf2};
        for (uint8_t cmd : sequence)
            if (!send(cmd)) return -1;
        return read();
    };
    int id = identify(100);
    if (id == PS2_EXPLORER) return PS2_EXPLORER;
    if (id != PS2_WHEEL) return PS2_BASIC;
    id = identify(200);
    if (id == PS2_BASIC) return PS2_BASIC;
    return id == PS2_EXPLORER ? PS2_EXPLORER : PS2_WHEEL;
}

struct PS2Mouse {
    uint8_t packet[4];
    uint8_t have;
    PS2MouseID id;
    uint8_t sideButtons;
    int size() const { return id == PS2_BASIC ? 3 : 4; }
};

/* A mouse that has just got power says "test passed, id 0" and is silent until it is switched on: looked at before the byte
 * is fed. As a packet it would be a movement too far to count, straight up, with the right button */
static inline int ps2_mouse_plugged(const PS2Mouse *m, uint8_t b) { return m->have == 1 && m->packet[0] == 0xaa && b == 0; }

/* feeds one byte from the mouse; 1 when report[4] = buttons, x, y, wheel is ready */
static inline int ps2_mouse_byte(PS2Mouse *m, uint8_t b, uint8_t report[4]) {
    if (!m->have && !(b & 0x08)) return 0;                       /* the first byte always has bit 3: resync */
    m->packet[m->have++] = b;
    if (m->have < m->size()) return 0;
    m->have = 0;
    uint8_t f = m->packet[0];
    int x = m->packet[1] - ((f << 4) & 0x100);
    int y = m->packet[2] - ((f << 3) & 0x100);
    if (f & 0xc0) x = y = 0;                                     /* overflow */
    y = -y;                                                      /* PS/2 counts up, HID counts down */
    int w = 0;
    report[0] = f & 7;
    if (m->id == PS2_WHEEL) w = -(int8_t)b;
    if (m->id == PS2_EXPLORER) {
        /* Extended scroll packets carry a signed six-bit delta instead of button state.
           Ignore horizontal scroll (0x40) without releasing a held button. */
        switch (b & 0xc0) {
        case 0x40: break;
        case 0x80: w = (b & 0x20) - (b & 0x1f); break;
        default:
            m->sideButtons = (b >> 1) & 0x18;
            w = (b & 8) - (b & 7);                              /* negate signed low nibble */
        }
        report[0] |= m->sideButtons;
    }
    report[1] = (uint8_t)(int8_t)(x < -127 ? -127 : x > 127 ? 127 : x);
    report[2] = (uint8_t)(int8_t)(y < -127 ? -127 : y > 127 ? 127 : y);
    report[3] = (uint8_t)(int8_t)(w < -127 ? -127 : w > 127 ? 127 : w);
    return 1;
}
