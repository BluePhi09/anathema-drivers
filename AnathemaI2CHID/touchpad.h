/* A precision touchpad (what Windows calls one: HID usage 0x0d/0x05): where its report descriptor puts the fingers, and its
 * reports as frames of them. No kernel dependencies: test_touchpad.cpp. */
#pragma once
#include <stdint.h>
#include <stddef.h>

struct TouchField { uint16_t bit; uint8_t size; };          /* from the start of the report, its ID included; size 0: none */

static inline uint32_t touch_get(const uint8_t *p, size_t n, TouchField f) {
    uint32_t v = 0;
    for (unsigned i = 0; i < f.size && i < 32; i++) {
        const unsigned bit = f.bit + i;
        if (bit / 8 < n && (p[bit / 8] >> (bit % 8) & 1)) v |= 1u << i;
    }
    return v;
}
/* as the limits in the descriptor say: with a minimum below 0 the field has a sign */
static inline int32_t touch_place(const uint8_t *p, size_t n, TouchField f, int32_t min) {
    uint32_t v = touch_get(p, n, f);
    if (min < 0 && f.size < 32 && v >> (f.size - 1) & 1) v |= ~0u << f.size;
    return (int32_t)v;
}
static inline void touch_put(uint8_t *p, size_t n, TouchField f, uint32_t v) {
    for (unsigned i = 0; i < f.size && i < 32; i++) {
        const unsigned bit = f.bit + i;
        if (bit / 8 < n && (v >> i & 1)) p[bit / 8] |= (uint8_t)(1u << (bit % 8));
    }
}

struct Touchpad {
    enum { kSlots = 10, kSettings = 3 };
    struct Slot { TouchField tip, confidence, id, x, y; };
    uint8_t report;                 /* the input report with the fingers */
    uint16_t bytes;                 /* its length with the ID */
    unsigned slots;                 /* fingers a report holds; more come in the reports after it */
    Slot slot[kSlots];
    TouchField scan, count, button;
    int32_t minX, maxX, minY, maxY;
    uint32_t width, height;         /* 0.01 mm */
    /* what to set to have fingers instead of a mouse: the input mode, then the surface and button switches */
    struct Setting { uint8_t report; uint16_t bytes; TouchField field; } setting[kSettings];
};

/* Reads a report descriptor. 1 if it has a precision touchpad with everything used here. */
static inline int touchpad_parse(const uint8_t *d, size_t n, Touchpad *t) {
    struct Global { uint32_t page; int32_t lmin, lmax, pmin, pmax; uint32_t unit; int exponent; uint32_t size, count, id; };
    Global g = {}, stack[4];
    unsigned stacked = 0, depth = 0, usages = 0, finger = 0;
    uint32_t usage[16], umin = 0, umax = 0, application = 0;
    uint16_t bits[2][256] = {};                             /* input, feature: how far each report has come */
    bool range = false;
    uint8_t in[Touchpad::kSlots][5] = {}, scanIn = 0, buttonIn = 0;    /* the reports these fields are in */
    *t = Touchpad{};
    /* 0.01 mm */
    auto length = [&]() -> uint32_t {
        int64_t v = ((int64_t)g.pmax - g.pmin) * ((g.unit & 0xff) == 0x11 ? 1000 : (g.unit & 0xff) == 0x13 ? 2540 : 0);
        for (int e = g.exponent; e < 0; e++) v /= 10;
        for (int e = g.exponent; e > 0 && v < 100000; e--) v *= 10;
        return v > 0 && v < 100000 ? (uint32_t)v : 0;
    };
    for (size_t i = 0; i < n;) {
        const uint8_t b = d[i];
        const size_t size = b == 0xfe ? (i + 1 < n ? (size_t)d[i + 1] + 2 : 0) : ((b & 3) == 3 ? 4 : (b & 3));
        if (i + 1 + size > n) return 0;
        uint32_t v = 0;
        for (size_t k = 0; k < size && k < 4; k++) v |= (uint32_t)d[i + 1 + k] << (8 * k);
        const int32_t s = size == 1 ? (int8_t)v : size == 2 ? (int16_t)v : (int32_t)v;
        i += 1 + size;
        if (b == 0xfe) continue;
        const uint32_t wide = size == 4 ? v : g.page << 16 | v;
        switch (b & 0xfc) {
        case 0x04: g.page = v; break;
        case 0x14: g.lmin = s; break;
        case 0x24: g.lmax = g.lmin >= 0 ? (int32_t)v : s; break;
        case 0x34: g.pmin = s; break;
        case 0x44: g.pmax = g.pmin >= 0 ? (int32_t)v : s; break;
        case 0x54: g.exponent = (int)(v & 15) > 7 ? (int)(v & 15) - 16 : (int)(v & 15); break;
        case 0x64: g.unit = v; break;
        case 0x74: g.size = v; break;
        case 0x84: g.id = v & 0xff; break;
        case 0x94: g.count = v; break;
        case 0xa4: if (stacked == 4) return 0; stack[stacked++] = g; break;
        case 0xb4: if (!stacked) return 0; g = stack[--stacked]; break;
        case 0x08: if (usages < 16) usage[usages++] = wide; break;
        case 0x18: umin = wide; range = true; break;
        case 0x28: umax = wide; range = true; break;
        case 0xa0:
            if (!depth++) application = usages ? usage[0] : 0;
            else if (application == 0x0d0005 && usages && usage[0] == 0x0d0022) {
                finger = t->slots < Touchpad::kSlots ? ++t->slots : 0;
                if (!finger) return 0;
            }
            usages = 0; range = false;
            break;
        case 0xc0:
            if (!depth) return 0;
            depth--; finger = 0; usages = 0; range = false;
            break;
        case 0x90: usages = 0; range = false; break;
        case 0x80: case 0xb0: {
            const bool feature = (b & 0xfc) == 0xb0;
            uint16_t *at = &bits[feature][g.id];
            if (!*at && g.id) *at = 8;
            if (g.size > 32 || g.count > 65535 || *at + g.size * g.count > 65535) return 0;
            for (uint32_t k = 0; k < g.count && g.size && !(v & 1); k++) {      /* bit 0: padding */
                const uint32_t u = range ? umin + k <= umax ? umin + k : umax : usages ? usage[k < usages ? k : usages - 1] : 0;
                const TouchField f = {(uint16_t)(*at + k * g.size), (uint8_t)g.size};
                if (feature && application == 0x0d000e) {
                    const int which = u == 0x0d0052 ? 0 : u == 0x0d0057 ? 1 : u == 0x0d0058 ? 2 : -1;
                    if (which >= 0 && g.id) t->setting[which] = {(uint8_t)g.id, 0, f};
                } else if (!feature && application == 0x0d0005) {
                    if (finger) {
                        Touchpad::Slot *o = &t->slot[finger - 1];
                        uint8_t *at = in[finger - 1];
                        if (u == 0x0d0042) { o->tip = f; at[0] = (uint8_t)g.id; }
                        else if (u == 0x0d0047) { o->confidence = f; at[1] = (uint8_t)g.id; }
                        else if (u == 0x0d0051) { o->id = f; at[2] = (uint8_t)g.id; }
                        else if (u == 0x010030) { at[3] = (uint8_t)g.id; o->x = f; t->minX = g.lmin; t->maxX = g.lmax; t->width = length(); }
                        else if (u == 0x010031) { at[4] = (uint8_t)g.id; o->y = f; t->minY = g.lmin; t->maxY = g.lmax; t->height = length(); }
                    } else if (u == 0x0d0056) { t->scan = f; scanIn = (uint8_t)g.id; }
                    else if (u == 0x0d0054) { t->count = f; t->report = (uint8_t)g.id; }
                    else if (u == 0x090001) { t->button = f; buttonIn = (uint8_t)g.id; }
                }
            }
            *at = (uint16_t)(*at + g.size * g.count);
            usages = 0; range = false;
            break;
        }
        }
    }
    for (Touchpad::Setting &o : t->setting) o.bytes = (uint16_t)((bits[1][o.report] + 7) / 8);
    t->bytes = (uint16_t)((bits[0][t->report] + 7) / 8);
    if (!t->report || !t->slots || !t->setting[0].field.size || t->maxX <= t->minX || t->maxY <= t->minY) return 0;
    /* a range past 31 bits overflows whoever takes a difference of two places: such a pad stays a mouse */
    if ((int64_t)t->maxX - t->minX > INT32_MAX || (int64_t)t->maxY - t->minY > INT32_MAX) return 0;
    /* the assembler reads one report: what is in another is not there */
    if (scanIn != t->report) t->scan = {};
    if (buttonIn != t->report) t->button = {};
    for (unsigned k = 0; k < t->slots; k++) {
        if (in[k][1] != t->report) t->slot[k].confidence = {};
        for (unsigned part = 0; part < 5; part++) if (part != 1 && in[k][part] != t->report) return 0;
    }
    for (unsigned k = 0; k < t->slots; k++)
        if (!t->slot[k].tip.size || !t->slot[k].id.size || !t->slot[k].x.size || !t->slot[k].y.size) return 0;
    if (!t->width || !t->height) {                          /* it does not say: a usual size */
        t->width = 10500;
        const uint64_t high = (uint64_t)t->width * ((uint32_t)t->maxY - (uint32_t)t->minY) / ((uint32_t)t->maxX - (uint32_t)t->minX);
        t->height = high < 1 ? 1 : high < 100000 ? (uint32_t)high : 100000;
    }
    return 1;
}

/* The HID-over-I2C command that sets one of the settings, for fingers or for a mouse. Its length, 0 if the pad has none. */
static inline size_t touchpad_command(const Touchpad *t, unsigned which, int fingers, uint16_t command, uint16_t data,
                                      uint8_t *out, size_t max) {
    const Touchpad::Setting &o = t->setting[which];
    const size_t head = o.report < 15 ? 8 : 9;
    if (!o.field.size || o.bytes < 2 || head + o.bytes > max) return 0;
    size_t n = 0;
    out[n++] = (uint8_t)command; out[n++] = (uint8_t)(command >> 8);
    out[n++] = (uint8_t)(0x30 | (o.report < 15 ? o.report : 15));       /* a feature report */
    out[n++] = 0x03;                                                    /* set report */
    if (o.report >= 15) out[n++] = o.report;
    out[n++] = (uint8_t)data; out[n++] = (uint8_t)(data >> 8);
    out[n++] = (uint8_t)(o.bytes + 2); out[n++] = (uint8_t)((o.bytes + 2) >> 8);
    for (size_t i = 0; i < o.bytes; i++) out[n + i] = 0;
    out[n] = o.report;
    /* settings that share a report go out together */
    for (unsigned k = 0; k < Touchpad::kSettings; k++)
        if (t->setting[k].field.size && t->setting[k].report == o.report)
            touch_put(out + n, o.bytes, t->setting[k].field, k ? 1 : fingers ? 3 : 0);
    return n + o.bytes;
}

struct TouchFrame {
    unsigned count;
    bool button;
    uint16_t scan;                  /* 100 us, by the pad */
    uint32_t clock;                 /* 100 us, by us */
    struct { uint32_t id; bool tip, palm; int32_t x, y; } finger[Touchpad::kSlots];
};

/* A pad whose report holds fewer fingers than there are sends the rest in more reports, with a count of 0. */
struct TouchAssembler {
    TouchFrame frame = {};
    unsigned missing = 0;
    /* A report with a count of 0 while fingers are missing: the rest of the frame, or a new one without a finger, after the rest
       got lost? Taken for the rest, a button let go of would stay down until the next touch. The reports of a frame have one
       scan time; where it stands still, an empty report with another button is news. */
    bool noRest(const Touchpad &t, const uint8_t *p, size_t n) const {
        bool empty = true;
        for (unsigned i = 0; i < t.slots; i++) {
            const Touchpad::Slot &o = t.slot[i];
            if (touch_get(p, n, o.tip)) return false;
            empty = empty && !touch_get(p, n, o.x) && !touch_get(p, n, o.y);
        }
        if (t.scan.size && (uint16_t)touch_get(p, n, t.scan) != frame.scan) return true;
        return empty && (bool)touch_get(p, n, t.button) != frame.button;
    }
    /* true once the frame is whole; clock: 100 us, for a pad that does not send its own */
    bool take(const Touchpad &t, const uint8_t *p, size_t n, uint32_t clock) {
        if (n < t.bytes || p[0] != t.report) return false;
        const unsigned count = touch_get(p, n, t.count);
        if (count || !missing || noRest(t, p, n)) {                            /* a new frame, also when the last one was never finished */
            frame = TouchFrame{};
            missing = count < Touchpad::kSlots ? count : (unsigned)Touchpad::kSlots;
            frame.button = touch_get(p, n, t.button);
            frame.scan = t.scan.size ? (uint16_t)touch_get(p, n, t.scan) : (uint16_t)clock;
            frame.clock = clock;
        }
        for (unsigned i = 0; i < t.slots && missing; i++, missing--) {
            const Touchpad::Slot &o = t.slot[i];
            auto &f = frame.finger[frame.count++];
            f.id = touch_get(p, n, o.id);
            f.tip = touch_get(p, n, o.tip);
            f.palm = o.confidence.size && !touch_get(p, n, o.confidence);
            f.x = touch_place(p, n, o.x, t.minX);
            f.y = touch_place(p, n, o.y, t.minY);
        }
        return !missing;
    }
};
