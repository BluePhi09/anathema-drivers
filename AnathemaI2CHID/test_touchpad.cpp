// host test for touchpad.h and apple_trackpad.h: clang++ -std=gnu++17 -o /tmp/t test_touchpad.cpp && /tmp/t
#include "apple_trackpad.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>

// the report descriptor of a Cirque pad (0488:1054, Lenovo 83JN) as Linux reads it: a mouse (6), fingers (1: three a report, up
// to five), the input mode (4) and the switches (5)
static const char *const kCirque =
    "05010902a10185060901a1000509190129031500250195037501810295017505810305010930093109381581257f750895038106c0c0050d0905a1018501"
    "050d0922a10215002501094709429502750181029501750325050951810281030501150026450c7510550e65110930350046320595018102263207460c0309"
    "318102c0050d0922a10215002501094709429502750181029501750325050951810281030501150026450c7510550e65110930350046320595018102263207"
    "460c0309318102c0050d0922a10215002501094709429502750181029501750325050951810281030501150026450c7510550e651109303500463205950181"
    "02263207460c0309318102c0550c66011047ffff000027ffff000075109501050d095681020954250595017508810205090901250175019501810295078103"
    "050d85020955750895012505b1020959b1020600ff850309c5150026ff007508960001b102c0050d090ea10185040922a10209521500250a75089501b102c0"
    "0922a100850509570958750195022501b1029506b103c0c00601ff0902a10109008507150026ff007508961202b102c00600ff0901a101850d150026ff0075"
    "0895110901810209019102c0";
static size_t bytes(const char *hex, uint8_t *out) {
    size_t n = 0;
    for (unsigned v; sscanf(hex + 2 * n, "%2x", &v) == 1; n++) out[n] = (uint8_t)v;
    return n;
}

struct C { unsigned id; int x, y; bool tip = true, sure = true; };
// one report of it: up to three fingers, the count of all in the first
static void report(uint8_t p[20], std::initializer_list<C> c, unsigned scan, unsigned count, bool button = false) {
    memset(p, 0, 20);
    p[0] = 1;
    unsigned i = 0;
    for (const C &f : c) {
        uint8_t *q = p + 1 + 5 * i++;
        q[0] = (uint8_t)(f.sure | f.tip << 1 | f.id << 2);
        q[1] = (uint8_t)f.x; q[2] = (uint8_t)(f.x >> 8); q[3] = (uint8_t)f.y; q[4] = (uint8_t)(f.y >> 8);
    }
    p[16] = (uint8_t)scan; p[17] = (uint8_t)(scan >> 8); p[18] = (uint8_t)count; p[19] = button;
}
struct F { int x, y; unsigned type, state, id; };
static F finger(const AppleTrackpad::Reports &r, unsigned k, unsigned i) {
    const uint8_t *p = r.bytes[k] + AppleTrackpad::kHeader + AppleTrackpad::kFinger * i;
    const uint32_t v = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    F f = {(int)(v & 0x1fff), (int)(v >> 13 & 0x1fff), v >> 26 & 7, v >> 29, p[8] & 15u};
    if (f.x & 0x1000) f.x -= 0x2000;
    if (f.y & 0x1000) f.y -= 0x2000;
    return f;
}
static unsigned fingers(const AppleTrackpad::Reports &r, unsigned k) { return (r.length[k] - AppleTrackpad::kHeader) / AppleTrackpad::kFinger; }

static uint32_t stamp(const AppleTrackpad::Reports &r, unsigned k) { return (uint32_t)(r.bytes[k][9] | r.bytes[k][10] << 8 | r.bytes[k][11] << 16) >> 3; }

// Pads whose scan time is of no use: it never changes, or only counts the reports. macOS makes no movement out of frames with
// one time stamp, so the stamps have to follow the clock. A scan time that works is kept, however late the reports are read.
static void clocks(const Touchpad &t) {
    enum { kStill, kCounts, kGood, kLate };
    for (int kind = kStill; kind <= kLate; kind++) {
        TouchAssembler a;
        AppleTrackpad m;
        AppleTrackpad::Reports r;
        m.pad = t;
        uint8_t p[20];
        uint32_t clock = 65000, first = 0, last = 0;        // 100 us; its low 16 bits wrap on the way
        for (int i = 0; i < 50; i++, clock += 80) {
            const unsigned scan = kind == kStill ? 1234 : kind == kCounts ? 7 + (unsigned)i : (unsigned)(500 + 80 * i);
            const uint32_t read = kind == kLate && i >= 20 && i < 40 ? 65000 + 80 * 40 + (uint32_t)i : clock;   // 20 at once
            report(p, {{0, 1000 + 20 * i, 900}}, scan, 1);
            assert(a.take(t, p, 20, read));
            m.convert(a.frame, r);
            assert(r.count == 1 && finger(r, 0, 0).state == (i ? 4u : 3u));
            const uint32_t ms = stamp(r, 0);
            if (i) assert(ms > last);
            if (i && kind != kCounts) assert(ms - last == 8);
            if (!i) first = ms;
            last = ms;
        }
        assert(last - first >= 49 * 8 - 40 && last - first <= 49 * 8);
    }
}

int main() {
    uint8_t d[1024], p[20], out[80];
    const size_t n = bytes(kCirque, d);
    Touchpad t;
    assert(touchpad_parse(d, n, &t));
    assert(t.report == 1 && t.bytes == 20 && t.slots == 3 && t.maxX == 3141 && t.maxY == 1842 && t.width == 13300 && t.height == 7800);
    assert(t.slot[1].x.bit == 8 * 7 && t.scan.bit == 8 * 16 && t.count.bit == 8 * 18 && t.button.bit == 8 * 19 && t.button.size == 1);
    // cut off anywhere it is refused or harmless, never read beyond the end
    for (size_t k = 0; k < n; k++) { uint8_t *c = new uint8_t[k ? k : 1]; memcpy(c, d, k); Touchpad u; touchpad_parse(c, k, &u); delete[] c; }
    const uint8_t mouse[] = {0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x01, 0xc0};
    Touchpad none;
    assert(!touchpad_parse(mouse, sizeof(mouse), &none));

    clocks(t);

    // the input mode and the two switches, as set report commands to command register 5, data register 6
    const uint8_t on[] = {5, 0, 0x34, 3, 6, 0, 4, 0, 4, 3}, off[] = {5, 0, 0x34, 3, 6, 0, 4, 0, 4, 0}, sw[] = {5, 0, 0x35, 3, 6, 0, 4, 0, 5, 3};
    assert(touchpad_command(&t, 0, 1, 5, 6, out, sizeof(out)) == 10 && !memcmp(out, on, 10));
    assert(touchpad_command(&t, 0, 0, 5, 6, out, sizeof(out)) == 10 && !memcmp(out, off, 10));
    assert(touchpad_command(&t, 1, 1, 5, 6, out, sizeof(out)) == 10 && !memcmp(out, sw, 10));

    // five fingers come in two reports, the second with a count of 0; a frame that never ends does not swallow the next
    TouchAssembler a;
    report(p, {{0, 100, 200}, {1, 300, 400}, {2, 500, 600}}, 1000, 5, true);
    assert(!a.take(t, p, 20, 0));
    report(p, {{3, 700, 800}, {4, 900, 1000}}, 1000, 0);
    assert(a.take(t, p, 20, 0) && a.frame.count == 5 && a.frame.button && a.frame.scan == 1000);
    assert(a.frame.finger[4].id == 4 && a.frame.finger[4].x == 900 && a.frame.finger[4].y == 1000 && a.frame.finger[3].tip);
    report(p, {{0, 1, 1}, {1, 1, 1}, {2, 1, 1}}, 1100, 4);
    assert(!a.take(t, p, 20, 0));
    report(p, {{0, 1, 1}}, 1200, 1);
    assert(a.take(t, p, 20, 0) && a.frame.count == 1 && a.frame.scan == 1200);
    report(p, {}, 1300, 0, true);                          // only the button
    assert(a.take(t, p, 20, 0) && !a.frame.count && a.frame.button);
    assert(!a.take(t, p, 19, 0));

    // the corners are the sensor's, up is positive, 13 bits are enough, 1 mm is 50 counts
    AppleTrackpad m;
    m.pad = t;
    assert(m.unitsX(0) == -3135 && m.unitsX(3141) == 3354 && m.unitsY(0) == 1827 && m.unitsY(1842) == -1750);
    assert(m.unitsX(-5) == m.unitsX(0) && m.unitsX(9999) == m.unitsX(3141));

    // the feature reports of a real one, for its size
    m.pad.width = AppleTrackpad::kWidth; m.pad.height = AppleTrackpad::kHeight;
    const uint8_t d9[] = {0xd9, 0xf0, 0x3c, 0, 0, 0x20, 0x2b, 0, 0, 0x44, 0xe3, 0x52, 0xff, 0xbd, 0x1e, 0xe4, 0x26};
    assert(m.feature(0xd9, out) == 17 && !memcmp(out, d9, 17));
    assert(m.feature(0xdb, out) == 2 + 6 * 2 + 2 + 13 + 16 + 7 + 17 + 5 && out[0] == 0xdb && out[2] == 2 && out[4] == 0xd1);
    assert(!m.feature(0x55, out) && m.answer(0xd9, out) == 5 && out[1] == 0xd9 && out[3] == 16);
    m.pad = t;

    // a touch: starts, moves, leaves, is over; then silence
    AppleTrackpad::Reports r;
    auto feed = [&](std::initializer_list<C> c, unsigned scan, bool button = false) {
        report(p, c, scan, (unsigned)c.size(), button);
        assert(a.take(t, p, 20, 0));
        m.convert(a.frame, r);
    };
    feed({}, 1000); assert(!r.count);
    feed({{1, 1570, 921}}, 1080);
    assert(r.count == 1 && r.length[0] == 21 && r.bytes[0][0] == 2 && r.bytes[0][7] == 3 && r.bytes[0][8] == 0x31);
    F f = finger(r, 0, 0);
    assert(f.state == 3 && f.id == 2 && f.type == 3 && f.x > 100 && f.x < 115 && f.y > 30 && f.y < 45);
    feed({{1, 1670, 821}}, 1160); f = finger(r, 0, 0);
    assert(r.count == 1 && f.state == 4 && f.x > 300 && f.y > 220);
    feed({{1, 1670, 821, false}}, 1240);                   // the pad says so with the tip switch off
    assert(r.count == 3 && finger(r, 0, 0).state == 7 && finger(r, 1, 0).state == 0 && fingers(r, 2) == 0 && r.bytes[2][7] == 2);
    feed({}, 1320); assert(!r.count);

    // two fingers and the button (a secondary click is Apple's to make), then a palm beside a finger, then a lost lift
    feed({{0, 1000, 900}, {1, 2000, 900}}, 2000, true);
    assert(r.count == 1 && fingers(r, 0) == 2 && r.bytes[0][1] == 1);
    feed({{0, 1000, 900}, {1, 2000, 900, true, false}}, 2080);
    assert(r.count == 1 && fingers(r, 0) == 2 && finger(r, 0, 1).state == 7 && r.bytes[0][1] == 0);
    feed({{0, 3000, 100}}, 9000);
    assert(r.count == 4 && finger(r, 0, 0).state == 7 && finger(r, 3, 0).state == 3);
    assert(m.expire(r) && r.count == 3 && !m.mask && !m.expire(r));
    puts("touchpad ok");
}
