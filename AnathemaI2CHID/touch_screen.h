/* A touch screen as macOS can use it. macOS 27.3 takes the panel's own reports as those of a pen that may touch in
 * several places: two fingers don't scroll, a palm the panel itself rejects clicks, and the empty places of a report,
 * all zero, count as a contact at 0,0, where the pointer jumps when a finger goes without a last report. So the driver
 * reads the fingers itself and hands on one finger that is always where a finger really was, and a wheel for two.
 * Pens go through untouched. A panel whose descriptor isn't understood is left out: better no touch than a pointer that
 * moves by itself. Written from the USB HID usage tables (digitizer page). No kernel dependencies: test.cpp. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum {
    kTouchPlaces = 10,          /* fingers in one report, and in one frame */
    kTouchMax = 32767,          /* our own axes */
    kTouchHoldMs = 120,         /* one finger may become two: no click before that, unless it moves or goes */
    kTouchSlopX = kTouchMax / 100, kTouchSlopY = kTouchMax * 16 / 1000,    /* about 3 mm on a laptop's 16:10 */
    kTouchWheelY = kTouchMax / 80, kTouchWheelX = kTouchMax / 128,         /* one wheel unit, 10 points without acceleration */
};

struct TouchField { uint16_t bit; uint8_t size; int32_t min, max; };        /* size 0: not there */
struct TouchPlace { TouchField tip, sure, id, x, y; };
struct TouchPanel {
    uint8_t report, own;        /* the panel's report id, and ours */
    uint16_t bits;              /* of the panel's report, without the id */
    uint8_t places;
    TouchPlace place[kTouchPlaces];
    TouchField count;
};
struct TouchFinger { int32_t id; uint16_t x, y; };
enum TouchDoing { kTouchIdle, kTouchHeld, kTouchDown, kTouchScroll, kTouchWait };
struct TouchState {
    TouchFinger got[kTouchPlaces];      /* the frame being collected */
    uint8_t have, due;                  /* contacts still to come in further reports */
    TouchDoing doing;
    uint32_t since;
    TouchFinger first;                  /* the finger that clicks, where it was last */
    uint16_t x0, y0;                    /* where it came down */
    int32_t pair[2];
    int32_t sx, sy;                     /* the middle of the two, up to where the wheel has turned */
};

static inline uint32_t touch_bits(const uint8_t *d, unsigned bit, unsigned size) {
    uint32_t v = 0;
    for (unsigned i = 0; i < size && i < 32; i++) v |= (uint32_t)(d[(bit + i) / 8] >> ((bit + i) % 8) & 1) << i;
    return v;
}
static inline int32_t touch_value(const TouchField *f, const uint8_t *d) {
    uint32_t v = touch_bits(d, f->bit, f->size);
    if (f->min < 0 && f->size < 32 && (v >> (f->size - 1) & 1)) v |= ~0u << f->size;
    return (int32_t)v;
}

/* one item of a report descriptor: false at the end or if it is cut off */
struct TouchItem { uint8_t tag; uint32_t u; int32_t s; size_t from, to; };
static inline bool touch_item(const uint8_t *d, size_t n, size_t *at, TouchItem *t) {
    if (*at >= n) return false;
    const uint8_t b = d[*at];
    const size_t size = b == 0xfe ? (*at + 1 < n ? (size_t)d[*at + 1] + 2 : n) : (b & 3) == 3 ? 4 : (size_t)(b & 3);
    if (*at + 1 + size > n) return false;
    t->tag = b == 0xfe ? (uint8_t)0xfe : (uint8_t)(b & 0xfc);
    t->u = 0;
    if (b != 0xfe) for (size_t k = 0; k < size; k++) t->u |= (uint32_t)d[*at + 1 + k] << (8 * k);
    t->s = size == 1 ? (int8_t)t->u : size == 2 ? (int16_t)t->u : (int32_t)t->u;
    t->from = *at;
    *at = t->to = *at + 1 + size;
    return true;
}

/* our own collections: one finger, and a wheel. The report: id, tip and in range, x, y, wheel, pan, one zero byte */
static const uint8_t kTouchOwn[] = {
    0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0 /* id */, 0x09, 0x22, 0xa1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x35, 0x00, 0x45, 0x00, 0x65, 0x00, 0x55, 0x00,
    0x75, 0x01, 0x95, 0x02, 0x09, 0x42, 0x09, 0x32, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03,
    0x05, 0x01, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x01, 0x09, 0x30, 0x81, 0x02, 0x09, 0x31, 0x81, 0x02, 0xc0, 0xc0,
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0 /* id + 1 */, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x02, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03,
    0x05, 0x01, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x03, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x81, 0x06,
    0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0,
};
enum { kTouchOwnId = 7, kTouchWheelId = 64 };

enum TouchKind { kTouchNone, kTouchUsed, kTouchLeftOut };
/* Reads the panel's fingers out of its report descriptor and puts our own collections in the place of its touch screen,
 * in place. room: of d. Without a touch screen nothing changes; one that isn't understood is only left out. */
static inline TouchKind touch_screen(uint8_t *d, size_t *length, size_t room, TouchPanel *p) {
    const size_t n = *length;
    struct Globals { uint32_t page, size, count, report; int32_t min, max; } g = {}, stack[4];
    struct Bits { uint8_t report; uint32_t bits; } seen[24] = {};
    uint32_t usage[32], low = 0;
    unsigned usages = 0, depth = 0, pushed = 0, reports = 0, fingerDepth = 0;
    bool taken[256] = {}, inTouch = false, any = false, good = true;
    size_t at = 0, top = 0, out = 0;
    TouchItem t;
    memset(p, 0, sizeof(*p));
    TouchPlace *place = nullptr;
    /* first look: the fields */
    while (touch_item(d, n, &at, &t)) switch (t.tag) {
        case 0x04: g.page = t.u; break;
        case 0x14: g.min = t.s; break;
        case 0x24: g.max = g.min >= 0 ? (int32_t)t.u : t.s; break;
        case 0x74: g.size = t.u; break;
        case 0x94: g.count = t.u; break;
        case 0x84: g.report = t.u & 0xff; taken[g.report] = true; break;
        case 0xa4: if (pushed == 4) return kTouchNone; stack[pushed++] = g; break;
        case 0xb4: if (!pushed) return kTouchNone; g = stack[--pushed]; break;
        case 0x08: if (usages < 32) usage[usages++] = t.to - t.from == 5 ? t.u : g.page << 16 | t.u; break;
        case 0x18: low = t.to - t.from == 5 ? t.u : g.page << 16 | t.u; break;
        case 0x28: {
            uint32_t high = t.to - t.from == 5 ? t.u : g.page << 16 | t.u;
            for (uint32_t u = low; u <= high && usages < 32; u++) usage[usages++] = u;
            break;
        }
        case 0xa0: {
            const uint32_t u = usages ? usage[0] : 0;
            if (!depth++) { inTouch = u == 0x000d0004; any |= inTouch; }
            else if (inTouch && !place && u == 0x000d0022) {
                fingerDepth = depth;
                if (p->places < kTouchPlaces) place = &p->place[p->places++];
            }
            usages = 0;
            break;
        }
        case 0xc0:
            if (!depth) return any ? kTouchLeftOut : kTouchNone;
            if (place && depth == fingerDepth) place = nullptr;
            if (!--depth) inTouch = false;
            usages = 0;
            break;
        case 0x80: {
            unsigned r = 0;
            while (r < reports && seen[r].report != g.report) r++;
            if (r == reports) { if (reports == 24) { good = false; break; } seen[reports++].report = (uint8_t)g.report; }
            if (g.size > 32 || g.count > 8192 || seen[r].bits + g.size * g.count > 8192) { good = false; usages = 0; break; }
            for (uint32_t i = 0; inTouch && !(t.u & 1) && usages && g.size && i < g.count && i < 32; i++) {
                const uint32_t u = usage[i < usages ? i : usages - 1];
                TouchField *f = place ? (u == 0x000d0042 ? &place->tip : u == 0x000d0047 ? &place->sure : u == 0x000d0051 ? &place->id
                                         : u == 0x00010030 ? &place->x : u == 0x00010031 ? &place->y : nullptr)
                                      : u == 0x000d0054 ? &p->count : nullptr;
                if (!f || f->size) continue;
                if (!p->report) p->report = (uint8_t)g.report;
                if (p->report != g.report) { good = false; continue; }      /* fingers in several reports, or none has an id */
                *f = {(uint16_t)(seen[r].bits + i * g.size), (uint8_t)g.size, g.min, g.max};
            }
            seen[r].bits += g.size * g.count;
            usages = 0;
            break;
        }
        case 0x90: case 0xb0: usages = 0; break;
        default: break;
    }
    if (!any) return kTouchNone;
    if (at != n || depth || !p->places || !p->report) good = false;
    for (unsigned r = 0; r < reports; r++) if (seen[r].report == p->report) p->bits = (uint16_t)seen[r].bits;
    for (unsigned i = 0; i < p->places; i++) {
        const TouchPlace *q = &p->place[i];
        good &= q->tip.size && q->x.size && q->y.size && q->x.max > q->x.min && q->y.max > q->y.min && (q->id.size || p->places == 1);
    }
    good &= p->places == 1 || p->count.size;        /* else nothing says which places are empty */
    for (unsigned id = 1; id < 255 && !p->own; id++) if (!taken[id] && !taken[id + 1]) p->own = (uint8_t)id;
    good &= p->own != 0;
    /* second look: leave the touch screen out, but for the global items, which hold for what follows (not its report id) */
    at = 0; depth = 0; inTouch = false; usages = 0; g = {};
    uint32_t u = 0;
    while (touch_item(d, n, &at, &t)) {
        if (t.tag == 0x04) g.page = t.u;
        else if (t.tag == 0x08) u = t.to - t.from == 5 ? t.u : g.page << 16 | t.u;
        bool keep = true;
        if (t.tag == 0xa0 && !depth++) {
            inTouch = u == 0x000d0004;
            if (inTouch) out = top;                 /* the usage before it goes too */
        }
        if (inTouch) keep = (t.tag & 0x0c) == 0x04 && t.tag != 0x84 && t.tag != 0xfe;
        if (keep) { for (size_t i = t.from; i < t.to; i++) d[out++] = d[i]; }
        /* global items since the last collection stay: `top` is behind them */
        if (!depth && (t.tag & 0x0c) == 0x04) top = out;
        if (t.tag == 0xc0 && depth && !--depth) { inTouch = false; top = out; }
    }
    if (good && out + sizeof(kTouchOwn) <= room) {
        memcpy(d + out, kTouchOwn, sizeof(kTouchOwn));
        d[out + kTouchOwnId] = p->own;
        d[out + kTouchWheelId] = (uint8_t)(p->own + 1);
        out += sizeof(kTouchOwn);
    } else good = false;
    *length = out;
    return good ? kTouchUsed : kTouchLeftOut;
}

/* what one report of the panel becomes: at most two of ours */
struct TouchOut { uint8_t report[2][6]; unsigned n; };
static inline void touch_put(const TouchPanel *p, TouchOut *o, int tip, uint16_t x, uint16_t y) {
    if (o->n == 2) return;
    const uint8_t r[6] = {p->own, (uint8_t)(tip | 2), (uint8_t)x, (uint8_t)(x >> 8), (uint8_t)y, (uint8_t)(y >> 8)};
    memcpy(o->report[o->n++], r, 6);
}
static inline int touch_turn(int32_t *from, int32_t to, int32_t step) {
    int32_t v = (to - *from) / step;
    v = v > 127 ? 127 : v < -127 ? -127 : v;
    *from += v * step;
    return v;
}
static inline bool touch_far(int32_t a, int32_t b, int32_t limit) { return a - b > limit || b - a > limit; }

/* a whole frame: every finger that is on the glass now */
static inline void touch_frame(const TouchPanel *p, TouchState *s, const TouchFinger *f, unsigned n, uint32_t ms, TouchOut *o) {
    const TouchFinger *mine = nullptr, *two[2] = {};
    for (unsigned i = 0; i < n; i++) {
        if (f[i].id == s->first.id) mine = &f[i];
        for (int k = 0; k < 2; k++) if (f[i].id == s->pair[k]) two[k] = &f[i];
    }
    if (s->doing == kTouchIdle && n) {
        s->doing = kTouchHeld;
        s->since = ms;
        s->first = f[0];
        s->x0 = f[0].x;
        s->y0 = f[0].y;
        mine = f;
    }
    if (s->doing == kTouchHeld) {
        if (n > 1) {                                    /* no click: the wheel turns what lies under the two */
            s->doing = kTouchScroll;
            for (int k = 0; k < 2; k++) { two[k] = &f[k]; s->pair[k] = f[k].id; }
            s->sx = (f[0].x + f[1].x) / 2;
            s->sy = (f[0].y + f[1].y) / 2;
            touch_put(p, o, 0, (uint16_t)s->sx, (uint16_t)s->sy);
        } else if (!mine) {                             /* a tap */
            touch_put(p, o, 1, s->x0, s->y0);
            touch_put(p, o, 0, s->x0, s->y0);
            s->doing = n ? kTouchWait : kTouchIdle;
        } else if (ms - s->since >= kTouchHoldMs || touch_far(mine->x, s->x0, kTouchSlopX) || touch_far(mine->y, s->y0, kTouchSlopY)) {
            s->doing = kTouchDown;                      /* from where it came down: that is what it wants to drag */
            touch_put(p, o, 1, s->x0, s->y0);
            if (mine->x != s->x0 || mine->y != s->y0) touch_put(p, o, 1, mine->x, mine->y);
            s->first = *mine;
        }
    } else if (s->doing == kTouchDown) {
        if (mine) s->first = *mine;
        touch_put(p, o, mine != nullptr, s->first.x, s->first.y);
        if (!mine) s->doing = n ? kTouchWait : kTouchIdle;
    } else if (s->doing == kTouchScroll) {
        if (two[0] && two[1]) {
            const int wheel = touch_turn(&s->sy, (two[0]->y + two[1]->y) / 2, kTouchWheelY), pan = touch_turn(&s->sx, (two[0]->x + two[1]->x) / 2, kTouchWheelX);
            if (wheel || pan) {
                /* what lies there goes along with the fingers, with macOS's natural scrolling, its default */
                const uint8_t r[6] = {(uint8_t)(p->own + 1), 0, 0, 0, (uint8_t)-wheel, (uint8_t)pan};
                memcpy(o->report[o->n++], r, 6);
            }
        } else s->doing = n ? kTouchWait : kTouchIdle;
    } else if (!n) s->doing = kTouchIdle;
}

/* the panel forgot its fingers (reset, sleep): whatever was pressed is let go where it was */
static inline void touch_reset(const TouchPanel *p, TouchState *s, TouchOut *o) {
    o->n = 0;
    if (s->doing == kTouchDown) touch_put(p, o, 0, s->first.x, s->first.y);
    memset(s, 0, sizeof(*s));
}

/* One report, id first. False: not one of the fingers', to be handed on as it is. A frame with more fingers than a report
 * has places comes in several: the first says how many, the others 0. */
static inline bool touch_report(const TouchPanel *p, TouchState *s, const uint8_t *r, size_t size, uint32_t ms, TouchOut *o) {
    o->n = 0;
    if (!size || r[0] != p->report) return false;
    if (size < 1 + (size_t)(p->bits + 7) / 8) return true;                  /* cut short: nothing in it can be trusted */
    unsigned here = p->places;
    if (p->count.size) {
        const uint32_t count = touch_bits(r + 1, p->count.bit, p->count.size);
        if (count > 32) return true;                    /* nobody has so many: a damaged report */
        if (count || !s->due) { s->due = (uint8_t)count; s->have = 0; }     /* a new frame, also if the last one never ended */
        if (here > s->due) here = s->due;
        s->due = (uint8_t)(s->due - here);
    } else s->have = 0;
    for (unsigned i = 0; i < here; i++) {
        const TouchPlace *q = &p->place[i];
        if (!touch_bits(r + 1, q->tip.bit, q->tip.size) || (q->sure.size && !touch_bits(r + 1, q->sure.bit, q->sure.size))) continue;
        const int64_t x = touch_value(&q->x, r + 1), y = touch_value(&q->y, r + 1);
        if (x < q->x.min || x > q->x.max || y < q->y.min || y > q->y.max || s->have == kTouchPlaces) continue;     /* outside: HID's "no value" */
        s->got[s->have++] = {q->id.size ? touch_value(&q->id, r + 1) : 0,
                             (uint16_t)((x - q->x.min) * kTouchMax / ((int64_t)q->x.max - q->x.min)),
                             (uint16_t)((y - q->y.min) * kTouchMax / ((int64_t)q->y.max - q->y.min))};
    }
    if (!s->due) touch_frame(p, s, s->got, s->have, ms, o);
    return true;
}
