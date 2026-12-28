// host test for touchpad.h, touch_track.h and apple_trackpad.h: clang++ -std=gnu++17 -o /tmp/t test_touchpad.cpp && /tmp/t
#include "apple_trackpad.h"
#include <vector>
#include "touch_track.h"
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

static TouchFrame frameOf(std::initializer_list<C> c, unsigned ms, bool button = false) {
    TouchFrame f = {};
    f.scan = (uint16_t)(ms * 10);
    f.clock = ms * 10;
    f.button = button;
    for (const C &o : c) f.finger[f.count++] = {o.id, o.tip, !o.sure, o.x, o.y};
    return f;
}
// what Apple's side takes from the reports: who is down, that each began and that no stamp is older than the last
struct Seen {
    unsigned down = 0, starts = 0, stops = 0, last = 0, longest = 0;         // longest: step with something down, ms
    bool button = false, any = false;
    void see(const AppleTrackpad::Reports &r) {
        for (unsigned k = 0; k < r.count; k++) {
            assert(!any || stamp(r, k) > last);
            any = true;
            if ((down || button) && stamp(r, k) - last > longest) longest = stamp(r, k) - last;
            last = stamp(r, k);
            button = r.bytes[k][1];
            for (unsigned i = 0; i < fingers(r, k); i++) {
                const F f = finger(r, k, i);
                const unsigned bit = 1u << f.id;
                assert(f.id);
                if (f.state == 3) { assert(!(down & bit)); down |= bit; starts++; }
                else if (f.state == 4) assert(down & bit);
                else { stops += f.state == 7; down &= ~bit; }
            }
        }
    }
};

// the way of a frame in the driver
struct Chain {
    TouchTrack track = {};
    AppleTrackpad m;
    AppleTrackpad::Reports r;               // of the last frame
    Seen s;
    unsigned frames = 0;
    struct Tell {
        Chain *c;
        void operator()(const TouchFrame &f) const {
            c->m.convert(f, c->r);
            c->s.see(c->r);
            c->frames++;
        }
    };
    explicit Chain(const Touchpad &t) { m.pad = track.pad = t; }
    void take(const TouchFrame &f) { frames = 0; track.take(f, Tell{this}); }
    void nothing(unsigned ms, bool repeats = false, bool gone = false) { frames = 0; track.nothing(ms * 10, repeats, gone, Tell{this}); }
    void reset() { track.reset(Tell{this}); }
};

// Pads whose scan time is of no use: it never changes, or only counts the reports. macOS makes no movement out of frames with
// one time stamp, so the stamps have to follow the clock. A scan time that works is kept, however late the reports are read.
static void clocks(const Touchpad &t) {
    enum { kStill, kCounts, kSteps, kGood, kLate, kStalls };       // kSteps: every fourth report
    for (int kind = kStill; kind <= kStalls; kind++) {
        TouchAssembler a;
        Chain m(t);
        const AppleTrackpad::Reports &r = m.r;
        uint8_t p[20];
        uint32_t clock = 65000, first = 0, last = 0;        // 100 us; its low 16 bits wrap on the way
        for (int i = 0; i < 98; i++, clock += 80) {
            const unsigned scan = kind == kStill ? 1234 : kind == kCounts ? 7 + (unsigned)i : kind == kSteps ? 500 + 320 * (i / 4u) : (unsigned)(500 + 80 * i);
            uint32_t read = clock;
            if (kind == kLate && i >= 20 && i < 40) read = 65000 + 80 * 39 + (uint32_t)i;       // 20 at once
            if (kind == kStalls && i % 14 >= 4) read = 65000 + 80 * (i - i % 14 + 13u) + i % 14;    // 10 at once, often
            report(p, {{0, 1000 + 10 * i, 900}}, scan, 1);
            assert(a.take(t, p, 20, read));
            m.take(a.frame);
            assert(r.count == 1 && finger(r, 0, 0).state == (i ? 4u : 3u));
            const uint32_t ms = stamp(r, 0);
            if (i) assert(ms > last);
            if (i && kind != kCounts && kind != kSteps) assert(ms - last == 8);
            if (!i) first = ms;
            last = ms;
        }
        assert(last - first >= 97 * 8 - 40 && last - first <= 97 * 8 + 4);
    }
}

// contact IDs of any size, taps 8 ms apart, more fingers than there are places
static void places(const Touchpad &t) {
    Chain c(t);
    const AppleTrackpad::Reports &r = c.r;
    Seen &s = c.s;
    unsigned ms = 1000;
    for (unsigned id = 0; id < 300; id++, ms += 8) {
        for (int i = 0; i < 5; i++, ms += 8) {
            c.take(frameOf({{id, 1000 + i, 900}}, ms));
            assert(finger(r, 0, 0).type == 2 && finger(r, 0, 0).id == 1);      // an index finger, whatever its number
        }
        c.take(frameOf({}, ms));
        assert(s.starts == id + 1 && s.stops == id + 1 && !s.down);
    }
    // the second of two stays what it was when the first goes, and a third takes the free place
    c.take(frameOf({{40, 1000, 900}, {41, 2000, 900}}, ms += 8));
    c.take(frameOf({{41, 2000, 900}, {42, 500, 900}}, ms += 8));
    assert(fingers(r, 0) == 3 && finger(r, 0, 1).id == 2 && finger(r, 0, 1).state == 4 && finger(r, 0, 2).id == 3);
    c.take(frameOf({{41, 2000, 900}, {42, 500, 900}, {43, 100, 900}}, ms += 8));
    assert(finger(r, 0, 0).state == 3 && s.down == 0xe);
    c.take(frameOf({}, ms += 8));
    // ten go in the frame in which ten others come: these begin one frame later
    TouchFrame ten = frameOf({}, ms += 8), other = frameOf({}, ms += 8);
    for (unsigned i = 0; i < 10; i++) {
        ten.finger[ten.count++] = {i, true, false, 100 + 200 * (int)i, 500};
        other.finger[other.count++] = {20 + i, true, false, 100 + 200 * (int)i, 500};
    }
    c.take(ten); assert(s.down == 0x7fe);
    c.take(other); assert(!s.down);
    other.scan = (uint16_t)((ms += 8) * 10); other.clock = ms * 10;
    c.take(other); assert(s.down == 0x7fe);
    c.take(frameOf({}, ms += 8)); assert(!s.down && s.starts == s.stops);
}

// A drag that rests for 2.5 s keeps the button: the pad goes on, says nothing, gives equal reports the driver holds back, or
// the driver is late and most reports are lost. A lift that is really lost ends, too.
static void rests(const Touchpad &t, bool scans, unsigned look) {
    enum { kGoesOn, kSaysNothing, kRepeats, kLost };
    unsigned ms = 1000;
    auto put = [&](Chain &c, int x, bool button) {
        TouchFrame f = frameOf({{0, x, 900}}, ms, button);
        if (!scans) f.scan = 77;
        c.take(f);
        ms += 8;
    };
    for (int kind = kGoesOn; kind <= kLost; kind++) {
        Chain c(t);
        Seen &s = c.s;
        const unsigned began = ms;
        put(c, 1000, false);
        const unsigned first = s.last;
        for (int i = 0; i < 40; i++) put(c, 1000 + 10 * i, true);
        for (unsigned until = ms + 2500; ms < until;) {
            if (kind == kGoesOn) { put(c, 1390, true); continue; }
            ms += look;
            const unsigned before = s.last;
            if (kind != kLost) c.nothing(ms, kind == kRepeats);
            if (kind != kLost && look >= 150) assert(s.last > before);      // told again: macOS must not take it for over
        }
        for (int i = 0; i < 40; i++) put(c, kind == kLost ? 1700 + 10 * i : 1395 + 10 * i, true);
        assert(s.starts == 1 && !s.stops && s.button && s.down == 2);
        assert(s.longest <= 200);
        const unsigned took = s.last - first, real = ms - 8 - began;        // a rest is as long as it was: no tap comes of it
        assert(took + 10 >= real && took <= real + 10);
        c.take(frameOf({}, ms));
        assert(!s.down && !s.button);
        ms += 1000;
    }
    // the lift is lost, no button held. A pad known to go on at rest: over after 0.5 s
    Chain c(t);
    Seen &s = c.s;
    for (int i = 0; i < 200; i++) put(c, 1000 + i % 2, false);
    assert(c.track.rest == TouchTrack::kReports);
    c.nothing(ms + 400); assert(s.down);
    c.nothing(ms += 600); assert(!s.down && s.stops == 1);
    // it reports a resting finger for seconds, then falls asleep over it: a drag goes on, without a button the touch ends
    for (int button = 0; button < 2; button++) {
        Chain e(t);
        for (int i = 0; i < 300; i++) put(e, 1000, button);
        assert(e.track.rest == TouchTrack::kReports && e.s.down);
        for (int i = 0; i < 400; i++) e.nothing(ms += 8);
        assert(e.s.button == !!button && !!e.s.down == !!button && e.s.stops == (button ? 0u : 1u));
        put(e, 1000, false);                // let go at last
        assert(!e.s.button);
    }
    // the same pad with equal reports held back by the driver: they are a sign of life
    {
        Chain e(t);
        for (int i = 0; i < 200; i++) put(e, 1000 + i % 2, false);
        for (int i = 0; i < 300; i++) e.nothing(ms += 8, true);
        assert(e.s.down && !e.s.stops);
    }
    // it was wrong: the finger is still there. Not again
    put(c, 1000, false);
    assert(c.track.rest == TouchTrack::kSays0 && s.starts == 2);
    c.nothing(ms + 5000); assert(s.down);
    c.nothing(ms += 5000, false, true); assert(!s.down && !c.track.down());        // the pad does not answer any more
    // a pad not known, or silent at rest: the next touch ends the lost one, and does not go on from its place
    put(c, 1000, false); put(c, 1010, true); ms += 3000;
    c.nothing(ms); assert(s.down);
    unsigned stops = s.stops;
    put(c, 2500, false);
    assert(s.stops == stops + 1 && s.down && !s.button && c.r.count == 1 && finger(c.r, 0, 0).state == 3);
    ms += 6550;                                                 // the scan time has gone round: that was no moment
    put(c, 500, false);
    assert(s.stops == stops + 2 && s.down);
    c.reset(); assert(!s.down && !c.track.down());
}

// a descriptor with one finger a report whose x and y have these limits, and sizes in 10^exponent of the unit
static size_t limits(uint8_t *d, int32_t from, int32_t to, int32_t low, int32_t high, uint8_t exponent, uint8_t unit) {
    size_t n = 0;
    auto add = [&](std::initializer_list<int> l) { for (int v : l) d[n++] = (uint8_t)v; };
    auto four = [&](int tag, int32_t v) { add({tag, v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24 & 255}); };
    add({5, 0x0d, 9, 5, 0xa1, 1, 0x85, 1, 9, 0x22, 0xa1, 2, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 2, 9, 0x42, 9, 0x47, 0x81, 2, 0x75, 6, 0x95, 1, 9, 0x51, 0x81, 2, 5, 1});
    four(0x17, from); four(0x27, to); four(0x37, low); four(0x47, high);
    add({0x55, exponent, 0x65, unit, 0x75, 16, 9, 0x30, 0x81, 2, 9, 0x31, 0x81, 2, 0xc0, 5, 0x0d, 0x15, 0, 0x26, 0xff, 0x7f, 9, 0x56, 0x81, 2});
    add({0x75, 8, 9, 0x54, 0x81, 2, 5, 9, 9, 1, 0x75, 1, 0x81, 2, 0x75, 7, 0x81, 3, 0xc0, 5, 0x0d, 9, 0x0e, 0xa1, 1, 0x85, 4, 9, 0x52, 0x75, 8, 0x95, 1, 0xb1, 2, 0xc0});
    return n;
}
static void odd() {
    uint8_t d[256];
    Touchpad t;
    AppleTrackpad m;
    // sizes and ranges as large as 32 bits allow: no overflow, a usual size
    assert(touchpad_parse(d, limits(d, 0, 1000, INT32_MIN, INT32_MAX, 7, 0x13), &t) && t.width == 10500 && t.height == 10500);
    assert(!touchpad_parse(d, limits(d, INT32_MIN, INT32_MAX, 0, 0, 0, 0), &t) && !touchpad_parse(d, limits(d, -1, INT32_MAX, 0, 0, 0, 0), &t));
    assert(touchpad_parse(d, limits(d, INT32_MIN, -1, 0, 0, 0, 0), &t) && t.width == 10500 && t.height == 10500);
    m.pad = t;
    assert(m.unitsX(INT32_MIN) < m.unitsX(-(1 << 30)) && m.unitsX(-(1 << 30)) < m.unitsX(INT32_MAX));
    {   // x of one step, y of 2^31: a strip without end
        uint8_t e[256];
        const size_t n = limits(e, 0, 1, 0, 0, 0, 0);
        uint8_t *y = (uint8_t *)memmem(e, n, "\x09\x31\x81\x02", 4);
        memmove(y + 5, y, (size_t)(e + n - y));
        memcpy(y, "\x27\xff\xff\xff\x7f", 5);
        assert(touchpad_parse(e, n + 5, &t) && t.maxX == 1 && t.maxY == INT32_MAX && t.height == 100000);
    }
    // coordinates with a sign
    assert(touchpad_parse(d, limits(d, -1000, 1000, 0, 1000, 14, 0x11), &t) && t.width == 10000 && t.bytes == 10);
    const uint8_t p[] = {1, 3, 0x9c, 0xff, 50, 0, 0, 0, 1, 0};
    TouchAssembler a;
    assert(a.take(t, p, sizeof(p), 0) && a.frame.finger[0].x == -100 && a.frame.finger[0].y == 50);
}
// a pad that is silent at rest, one finger still beside another that moves (then a palm): both rest for seconds, and stay
static void besides(const Touchpad &t) {
    for (int palm = 0; palm < 2; palm++) {
        Chain c(t);
        unsigned ms = 1000;
        for (int i = 0; i < 300; i++) c.take(frameOf({{0, 1000, 900}, {1, 1500 + 4 * i, 900, true, !palm}}, ms += 8));
        const unsigned down = c.s.down;
        for (int i = 0; i < 20; i++) c.nothing(ms += 250);
        assert(down && c.s.down == down && !c.s.stops);
    }
}

// what the trackpad says of its own reports against what frame() makes: bits of each input report without its ID, and where its fields are
static void saysWhatItSends() {
    struct { unsigned bits, button, x; } said[256] = {};
    unsigned size = 0, times = 0, page = 0, id = 0, depth = 0; int low = 0, high = 0; std::vector<unsigned> usage;
    const uint8_t *d = AppleTrackpad::kDescriptor, *end = d + sizeof(AppleTrackpad::kDescriptor);
    while (d < end) {
        const unsigned n = (*d & 3) == 3 ? 4 : *d & 3, tag = *d & 0xfc;
        assert(d + 1 + n <= end);
        unsigned v = 0;
        for (unsigned i = 0; i < n; ++i) v |= (unsigned)d[1 + i] << 8 * i;
        const int s = n == 1 ? (int8_t)v : n == 2 ? (int16_t)v : (int)v;
        switch (tag) {
        case 0x04: page = v; break;
        case 0x08: usage.push_back(v); break;
        case 0x14: low = s; break;
        case 0x24: high = s; break;
        case 0x74: size = v; break;
        case 0x84: id = v; assert(v && !said[v].bits); break;
        case 0x94: times = v; break;
        case 0xa0: ++depth; usage.clear(); break;
        case 0xc0: assert(depth); --depth; break;
        case 0x80:
            assert(depth && id && size && times);
            if (!(v & 1)) {                                 // a field, not filling: it has a meaning and limits its bits can hold
                assert(!usage.empty() && low < high && high < 1 << size);
                if (page == 9) { assert(size == 1 && times == 1 && usage[0] == 1); said[id].button = said[id].bits + 1; }
                if (page == 1) { assert(size == 8 && times == 2 && usage[0] == 0x30 && usage[1] == 0x31 && (v & 4)); said[id].x = said[id].bits; }
            }
            said[id].bits += size * times;
            usage.clear();
            break;
        default: assert(!"an item this table does not need");
        }
        d += 1 + n;
    }
    assert(!depth);
    const auto &mouse = said[AppleTrackpad::kMouseReport];
    AppleTrackpad::Reports r = {};
    AppleTrackpad::frame(r, nullptr, 0, 0, true, false);
    assert(r.bytes[0][0] == AppleTrackpad::kMouseReport && r.bytes[0][1] == 1 << (mouse.button - 1));   // the button's bit
    assert(mouse.x == 8 && mouse.bits == 8 * 7);            // dx and dy are bytes 2 and 3, the frame starts at byte 8
    unsigned longest = 0;
    for (const auto &one : said) { assert(one.bits % 8 == 0); if (one.bits > longest) longest = one.bits; }
    assert(longest / 8 + 1 > AppleTrackpad::kReportSize);   // room for every finger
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

    // a finger or the scan time in another report than the count of fingers: no pad for us, or one without a scan time
    {
        uint8_t c[1024]; Touchpad u;
        memcpy(c, d, n);
        size_t at = 0;
        const uint8_t scan[] = {0x09, 0x56, 0x81, 0x02};
        while (at < n && memcmp(d + at, scan, 4)) at++;
        assert(at < n && touchpad_parse(c, n, &u) && u.scan.size);
        memmove(c + at + 6, c + at + 4, n - at - 4);
        const uint8_t other[] = {0x85, 0x09, 0x09, 0x56, 0x81, 0x02}; memcpy(c + at, other, 6);
        // back to report 1 behind it
        memmove(c + at + 8, c + at + 6, n - at - 4); c[at + 6] = 0x85; c[at + 7] = 1;
        assert(touchpad_parse(c, n + 4, &u) && u.report == 1 && !u.scan.size && u.slots == 3 && u.button.size == 1);
        c[at + 7] = 9;                                      // the count is in report 9, the fingers are in report 1
        assert(!touchpad_parse(c, n + 4, &u));
    }
    odd();
    besides(t);
    clocks(t);
    places(t);
    for (unsigned look : {2u, 8u, 250u}) { rests(t, true, look); rests(t, false, look); }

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

    // the second report of a frame gets lost and the next frame has no finger: that is no rest of the first one
    for (int news = 1; news < 4; news++) {                  // 1: a new scan time, 2: the button is up, 3: both
        TouchAssembler b;
        report(p, {{0, 100, 200}, {1, 300, 400}, {2, 500, 600}}, 1000, 5, true);
        assert(!b.take(t, p, 20, 0));
        report(p, {}, news & 1 ? 1080 : 1000, 0, !(news & 2));
        assert(b.take(t, p, 20, 80) && !b.frame.count && b.frame.button == !(news & 2));
    }
    // but a rest it is with a finger on the pad, whatever the scan time says, and with fingers that go up in the same scan
    for (int up = 0; up < 2; up++) {
        TouchAssembler b;
        report(p, {{0, 100, 200}, {1, 300, 400}, {2, 500, 600}}, 1000, 4, true);
        assert(!b.take(t, p, 20, 0));
        report(p, {{3, 700, 800, !up}}, up ? 1000 : 1001, 0);
        assert(b.take(t, p, 20, 0) && b.frame.count == 4 && b.frame.button && b.frame.finger[3].tip == !up);
    }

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
    saysWhatItSends();
    puts("touchpad ok");
}
