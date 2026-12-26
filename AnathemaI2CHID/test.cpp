// host test for i2chid.h against a fake DesignWare controller: clang++ -std=gnu++17 -o /tmp/t test.cpp && /tmp/t
#include "i2chid.h"
#include "../shared/input_watch.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <vector>

struct Fake {
    uint32_t reg[64] = {};
    std::vector<uint32_t> commands;
    std::deque<uint8_t> rx;
    uint8_t next = 0;
    int nak = 0;
    bool stuck = false;             // a device holds the clock line: nothing moves, and it can't be switched off
    uint32_t crawl = 0, from = 0;   // a device that holds the clock line for so many us at every byte
    uint32_t spun = 0, slept = 0;   // what the driver waited, in us
};
static uint32_t rd(void *c, uint32_t r) {
    Fake *f = (Fake *)c;
    switch (r) {
    case DW_COMP_TYPE: return DW_MAGIC;
    case DW_COMP_PARAM: return 7u << 16 | 7u << 8;          // 8 deep fifos
    case DW_ENABLE_STATUS: return f->stuck && !f->commands.empty() ? 1 : f->reg[DW_ENABLE / 4];
    case DW_RXFLR: {
        const uint32_t us = f->spun + f->slept;
        if (f->rx.empty()) f->from = us;
        return f->crawl ? !f->rx.empty() && us - f->from >= f->crawl : (uint32_t)f->rx.size();
    }
    case DW_TXFLR: return f->stuck ? (uint32_t)f->commands.size() : 0;
    case DW_STATUS: return f->stuck && !f->commands.empty();
    case DW_DATA_CMD: { assert(!f->rx.empty()); uint8_t v = f->rx.front(); f->rx.pop_front(); f->from = f->spun + f->slept; return v; }
    case DW_TX_ABRT_SOURCE: return (uint32_t)f->nak;
    default: return f->reg[r / 4];
    }
}
static void wr(void *c, uint32_t r, uint32_t v) {
    Fake *f = (Fake *)c;
    if (r != DW_DATA_CMD) { f->reg[r / 4] = v; return; }
    f->commands.push_back(v);
    if (v & DW_CMD_READ && !f->stuck) { assert(f->rx.size() < 8); f->rx.push_back(f->next++); }
}
static void dl(void *c, uint32_t us) { (us < DW_NAP_US ? ((Fake *)c)->spun : ((Fake *)c)->slept) += us; }

/* a bus that runs out of time, a pad that refuses and one that answers nonsense: how long the driver keeps a processor
 * busy, how often it asks, how much it says */
static void checkPause() {
    Fake f;
    DWBus b = {rd, wr, dl, &f};
    const uint8_t w[2] = {3, 0};
    uint8_t r[30];
    f.stuck = true;
    assert(dw_init(&b, 0x15) && !dw_transfer(&b, w, 2, r, 30) && b.stuck);
    assert(f.spun <= 2000 && f.spun + f.slept >= DW_TRANSFER_LIMIT_US && f.spun + f.slept <= DW_TRANSFER_LIMIT_US + 1000);
    f.spun = f.slept = 0;
    assert(!dw_init(&b, 0x15) && b.stuck && f.spun <= 2000 && f.slept >= 10000);     // still held: not even switched off
    f.spun = f.slept = 0; f.stuck = false; f.commands.clear();
    assert(dw_init(&b, 0x15) && dw_transfer(&b, w, 2, r, 30) && !b.stuck && !f.spun && !f.slept);
    f.crawl = 20000; f.spun = f.slept = 0; f.commands.clear();                      // each byte in time, all of them 0.6 s
    assert(!dw_transfer(&b, w, 2, r, 30) && b.stuck && f.spun + f.slept < 2 * DW_TRANSFER_LIMIT_US);
    f.crawl = 0; f.rx.clear();
    assert(dw_init(&b, 0x15) && dw_transfer(&b, w, 2, r, 30) && !b.stuck);
    f.nak = 1;
    assert(!dw_transfer(&b, w, 2, r, 30) && !b.stuck);                              // a refusal is no time-out

    struct { BusAnswer answer; uint32_t cost, most, reads; int setUps; } bus[] = {
        {kBusStuck, 100, kPauseStuckMs, 36, 0}, {kBusRefuses, 1, kPauseMs, 930, 0}, {kBusNonsense, 1, kPauseMs, 930, 15}};
    for (auto &k : bus) {
        BusPause p = {};
        int said = 0, setUps = 0;
        uint32_t reads = 0, last = 0;
        for (uint32_t ms = 0; ms < 60000; reads++) {                                // a minute of it
            int what = pause_read(&p, k.answer);
            said += what & kPauseSay; setUps += !!(what & kPauseSetUp);
            assert(p.ms >= last && p.ms <= k.most && (reads >= 2 || !p.ms));        // the first tries come at the usual pace
            last = p.ms;
            ms += k.cost + (p.ms > 8 ? p.ms : 8);
        }
        assert(said == 1 && reads <= k.reads && p.ms == k.most && setUps == k.setUps && p.failed == reads);
        assert(pause_read(&p, kBusAnswers) == (kPauseSay | (k.answer == kBusRefuses ? 0 : kPauseSetUp)));
        assert(!p.ms && !p.run && !pause_read(&p, kBusAnswers));                    // the usual pace at once
        // it goes and comes for ever: a line for each of the first four, then the counts alone
        for (int i = 0; i < 1000; i++) {
            for (int n = 0; n < 4; n++) said += pause_read(&p, k.answer) & kPauseSay;
            said += pause_read(&p, kBusAnswers) & kPauseSay;
        }
        assert(said == 1 + 3 * 2 && p.silences == 1001);
    }
    // a dozing pad refuses once and wakes up: nothing to say, nothing slower
    BusPause p = {};
    for (int i = 0; i < 1000; i++) { assert(!pause_read(&p, kBusRefuses) && !p.ms && !pause_read(&p, kBusAnswers)); }
    assert(!p.silences && p.failed == 1000);
}

/* a PCI function's configuration space: in D3 at first, and with its header lost on the way out if `forgets` */
struct FakePCI { uint32_t cfg[64] = {}; bool forgets = false; int writes = 0; };
static void checkWake() {
    auto rd = [](void *c, int r) { return ((FakePCI *)c)->cfg[r / 4]; };
    auto wr = [](void *c, int r, uint32_t v) {
        FakePCI *f = (FakePCI *)c;
        f->writes++;
        if (r == 0x84 && (f->cfg[r / 4] & 3) && !(v & 3) && f->forgets) f->cfg[1] = f->cfg[4] = f->cfg[5] = 0;
        f->cfg[r / 4] = v;
    };
    auto wait = [](void *, uint32_t) {};
    for (bool forgets : {false, true}) {
        FakePCI f;
        f.forgets = forgets;
        f.cfg[1] = 0x00100006; f.cfg[4] = 0x1114d004; f.cfg[5] = 0x60; f.cfg[0x84 / 4] = 0x8103;
        assert(lpss_wake(rd, wr, wait, &f, 0x80) == 1);
        assert(!(f.cfg[0x84 / 4] & 0x8103));                       // awake, no PME, its status not cleared by accident
        assert((f.cfg[1] & 0xffff) == 6 && f.cfg[4] == 0x1114d004 && f.cfg[5] == 0x60);
        f.writes = 0;
        assert(lpss_wake(rd, wr, wait, &f, 0x80) == 0 && !f.writes);   // awake already: left alone
    }
    FakePCI none;
    assert(lpss_wake(rd, wr, wait, &none, 0) == 0 && !none.writes);
}

/* A pad in its mouse mode and the driver's loop around input_read: the clock every 8 ms when polled, else watch_ms, and
 * the interrupt, a level that stays up while there is something to read. */
struct Pad {
    bool repeats = false, dead = false, stuck = false;          // no length of 0; the line never moves; it never falls
    std::deque<std::vector<uint8_t>> queue;
    std::vector<uint8_t> held;                                  // what the input register holds; empty: a length of 0
    InputRepeat r = {};
    InputWatch w = {};
    bool polled = false;
    uint64_t us = 0, due = 0, readEnd = 0;
    int made = 0, passed = 0, gaveUp = 0, sum = 0, late = 0;    // late: every so many-th interrupt is served 1 ms late
    uint8_t buttons = 0;

    void reset() { queue.clear(); held.clear(); repeat_reset(&r); }
    void read(InputHow how) {
        std::vector<uint8_t> a;
        if (!queue.empty()) { a = held = queue.front(); queue.pop_front(); }
        else if (repeats) a = held;
        int what = input_read(&r, polled ? nullptr : &w, a.data(), (int)a.size(), how, us - readEnd);
        readEnd = us += 700;
        if (what & kInputPass) { passed++; sum += (int8_t)a[2]; buttons = a[1]; }
        if (what & kInputGiveUp) { polled = true; gaveUp++; due = us + 8000; }
    }
    void run(int ms) {
        for (uint64_t end = us + (uint64_t)ms * 1000; us < end;) {
            if (us >= due) { read(kInputClock); due = us + (polled ? 8 : watch_ms(&w)) * 1000; }
            else if (!polled && (stuck || (!dead && !queue.empty()))) { us += late && w.interrupts % late == 0 ? 1000 : 40; read(kInputInterrupt); }
            else us += 100;
        }
    }
    void report(uint8_t b, int x, int ms) { queue.push_back({2, b, (uint8_t)x, 0}); made++; run(ms); }
    /* 30 steps, no two in a row alike, 10 ms apart; the last one is a movement, no "finger lifted" follows */
    void stroke() { for (int i = 0; i < 30; i++) report(0, 3 + (i & 1), 10); }
};

static void checkRest() {
    for (int polled = 0; polled < 2; polled++) {
        for (int repeats = 0; repeats < 2; repeats++) {
            Pad p;
            p.polled = polled; p.repeats = repeats;
            p.reset();
            p.run(3000);                                        // the reset's length of 0 proves nothing
            assert(!p.r.honest);
            p.stroke();
            p.run(60000);                                       // nobody touches it
            assert(p.passed == p.made && p.sum == 30 * 3 + 15 && !p.gaveUp && p.r.honest == !repeats);

            // a slow steady movement: every report counts, but on a pad that repeats and has no interrupt
            int before = p.passed;
            for (int i = 0; i < 200; i++) p.report(0, 1, 10);
            assert(!(polled && repeats) ? p.passed == before + 200 : p.passed < before + 5);
            assert(!p.gaveUp);

            // a button held at rest stays down, and comes up
            p.report(1, 0, 10000);
            assert(p.buttons == 1);
            p.report(0, 0, 10000);
            assert(p.buttons == 0);

            // asleep and awake: it still knows the pad, and moves nothing
            p.reset();
            p.run(5000);
            before = p.passed;
            p.report(0, 5, 20000);
            assert(p.passed == before + 1 && !p.gaveUp);
        }
    }
    for (int repeats = 0; repeats < 2; repeats++) {
        // the interrupt never comes: found out, also with a pad that repeats
        Pad dead;
        dead.dead = true; dead.repeats = repeats;
        dead.stroke(); dead.stroke(); dead.stroke(); dead.stroke();
        dead.run(60000);
        assert(dead.gaveUp == 1 && dead.passed <= dead.made);
        // it never stops: found out, and the pointer stands still until then
        Pad stuck;
        stuck.stuck = true; stuck.repeats = repeats;
        stuck.stroke();
        stuck.run(60000);
        assert(stuck.gaveUp == 1 && stuck.passed == stuck.made);
        // on a busy PC too, where a repeat now and then looks like a report asked for: a few steps at most
        Pad busy;
        busy.stuck = true; busy.repeats = repeats; busy.late = 50;
        busy.report(0, 3, 10);
        busy.run(60000);
        assert(busy.gaveUp == 1 && busy.passed <= busy.made + 5);
    }
    // a pad as fast as the clock reads is never found empty while it moves
    Pad fast;
    fast.polled = true;
    fast.report(0, 4, 100);
    for (int i = 0; i < 240; i++) fast.report(0, 1, 8);
    fast.run(1000);
    assert(fast.passed == fast.made);
    // one that was silent once and repeats now: the pointer stops after two seconds
    fast.repeats = true;
    fast.run(60000);
    assert(fast.passed <= fast.made + kRepeatDoubt);
    // the same beside an interrupt that works: nothing moves, and the interrupt keeps its good name
    Pad late;
    late.stroke();
    late.run(3000);
    assert(late.r.honest && late.w.proven);
    late.repeats = true;
    late.report(0, 5, 60000);
    assert(late.passed == late.made && !late.gaveUp);
    late.repeats = false;
    late.stroke();
    assert(late.passed == late.made);
    // a senseless length is no "nothing to report"
    InputRepeat r = {};
    const uint8_t report[4] = {2, 0, 3, 0};
    assert(input_read(&r, nullptr, report, 4, kInputClock, 8000) == kInputPass);
    assert(!input_read(&r, nullptr, report, kInputBad, kInputClock, 8000) && !r.honest);
    assert(!input_read(&r, nullptr, report, 4, kInputClock, 8000) && r.dropped == 1);
}

// a pad with room for 32 reports, read by the clock alone for a minute: every tick comes late by so much
static unsigned lostByClock(unsigned every_ms, unsigned late_ms) {
    unsigned waiting = 0, lost = 0, look = 0;
    for (unsigned ms = 0; ms < 60000; ms++) {
        if (ms % every_ms == 0) { if (waiting == 32) lost++; else waiting++; }
        if (ms < look) continue;
        int reads = 0;
        bool data;
        do {
            data = waiting;
            waiting -= data;
        } while (poll_on(data, ++reads));
        look = ms + kPollMs + late_ms;
    }
    return lost;
}

int main() {
    checkWake();
    assert(!lostByClock(7, 0) && !lostByClock(10, 3) && !lostByClock(7, 40));
    checkRest();
    checkPause();
    Fake f;
    DWBus b = {rd, wr, dl, &f};
    assert(dw_init(&b, 0x2c) && f.reg[DW_TAR / 4] == 0x2c && f.reg[DW_ENABLE / 4] == 1 && f.reg[DW_FS_HCNT / 4]);

    const uint8_t w[2] = {0x20, 0x00};
    uint8_t r[30];
    assert(dw_transfer(&b, w, 2, r, 30));                    // more than the fifo holds
    assert(f.commands.size() == 32 && f.commands[0] == 0x20 && f.commands[2] == (DW_CMD_READ | DW_CMD_RESTART));
    assert(f.commands[31] == (DW_CMD_READ | DW_CMD_STOP) && r[0] == 0 && r[29] == 29);
    f.commands.clear();
    assert(dw_transfer(&b, w, 2, nullptr, 0) && f.commands[1] == DW_CMD_STOP);
    f.nak = 1;
    assert(!dw_transfer(&b, w, 2, r, 4));

    uint8_t d[30] = {30, 0, 0, 1, 0x40, 0x01, 2, 0, 3, 0, 20, 0, 4, 0, 0, 0, 5, 0, 6, 0, 0x6d, 0x04, 1, 0, 2, 0};
    I2CHIDDescriptor h;
    assert(hid_descriptor(d, &h) && h.report_desc_length == 0x140 && h.input_register == 3 && h.command_register == 5);
    assert(h.vendor == 0x046d && h.max_input_length == 20);
    d[0] = 29;
    assert(!hid_descriptor(d, &h));

    const uint8_t in[8] = {6, 0, 1, 2, 3, 4};
    assert(hid_input(in, 8) == 4);
    const uint8_t none[8] = {0, 0}, bad[8] = {0xff, 0xff};
    assert(hid_input(none, 8) == 0 && hid_input(bad, 8) < 0);     // nothing to report; no answer at all

    // GpioInt (Level, ActiveLow, ExclusiveAndWake, PullUp, 0, "\\_SB.GPIO") {8}, as an AMD laptop's touchpad has it
    const uint8_t gpio[] = {0x8c, 32, 0, 1, 0, 1, 0, 0x12, 0, 1, 0, 0, 0, 0, 23, 0, 0, 25, 0, 35, 0, 0, 0,
                            8, 0, '\\', '_', 'S', 'B', '.', 'G', 'P', 'I', 'O', 0, 0x79, 0};
    uint16_t pin = 0, flags = 0;
    char path[16];
    assert(crs_gpio_int(gpio, sizeof(gpio), &pin, &flags, path, sizeof(path)));
    assert(pin == 8 && (flags & GPIO_INT_POLARITY) == GPIO_INT_ACTIVE_LOW && !(flags & GPIO_INT_EDGE));
    assert(!strcmp(path, "\\_SB.GPIO"));
    assert(!crs_gpio_int(gpio, sizeof(gpio), &pin, &flags, path, 9));      // the path does not fit
    assert(!crs_gpio_int(gpio, 30, &pin, &flags, path, sizeof(path)));     // cut short
    uint8_t io[sizeof(gpio)];
    memcpy(io, gpio, sizeof(io));
    io[4] = 1;                                                           // GpioIo: not an interrupt
    assert(!crs_gpio_int(io, sizeof(io), &pin, &flags, path, sizeof(path)));

    // the bus speed of an I2cSerialBus (100 kHz here)
    const uint8_t bus100k[] = {0x8e, 15, 0, 2, 0, 1, 0, 0, 0, 1, 6, 0, 0xa0, 0x86, 0x01, 0, 0x15, 0, 0x79, 0};
    assert(crs_i2c_speed(bus100k, sizeof(bus100k)) == 100000 && !crs_i2c_speed(bus100k, 12));

    // the firmware's timing and standard mode
    DWTiming t = {0x1b0, 0x1fb, 0x48, 0xa0, 9, 1};
    Fake g;
    DWBus tb = {rd, wr, dl, &g, &t};
    assert(dw_init(&tb, 0x2c) && g.reg[DW_CON / 4] == 0x63 && g.reg[DW_SS_HCNT / 4] == 0x1b0);
    assert(g.reg[DW_FS_LCNT / 4] == 0xa0 && g.reg[DW_SDA_HOLD / 4] == 9);
    t = {};
    Fake h2;
    DWBus fb = {rd, wr, dl, &h2, &t};
    assert(dw_init(&fb, 0x15) && h2.reg[DW_CON / 4] == 0x65 && h2.reg[DW_FS_HCNT / 4] == 0x87 && !h2.reg[DW_SS_HCNT / 4]);

    // I2cSerialBus(0x2C, ControllerInitiated, 400000, AddressingMode7Bit, "\_SB.PCI0.I2C0") and a Memory32Fixed
    uint8_t crs[] = {0x86, 9, 0, 1, 0x00, 0x20, 0xdc, 0xfe, 0, 0x10, 0, 0,
                     0x8e, 15, 0, 2, 0, 1, 0, 0, 0, 1, 6, 0, 0x80, 0x1a, 0x06, 0, 0x2c, 0, 0x79, 0};
    // the slave address sits 16 bytes into the descriptor
    assert(crs_i2c_address(crs, sizeof(crs)) == 0x2c);
    assert(crs_memory32(crs, sizeof(crs)) == 0xfedc2000);
    assert(!crs_i2c_address(crs, 12));

    // The controller is 7-bit only. A 10-bit device must not alias a
    // different device at the low seven bits of its firmware address.
    uint8_t *bus = crs + 12;
    for (size_t len = 0; len < 18; ++len) assert(!crs_i2c_address(bus, len));
    bus[7] = 1;
    assert(!crs_i2c_address(bus, 18)); // 10-bit mode even at address 0x02c
    bus[17] = 1;
    assert(!crs_i2c_address(bus, 18)); // 0x12c is not 0x2c
    bus[7] = 0;
    assert(!crs_i2c_address(bus, 18)); // high byte in 7-bit mode
    bus[17] = 0;
    bus[16] = 0xac;
    assert(!crs_i2c_address(bus, 18)); // bit 7 in 7-bit mode
    bus[16] = 0x2c;
    bus[10] = 5;
    assert(!crs_i2c_address(bus, 18)); // address straddles the type data
    bus[10] = 7;
    assert(!crs_i2c_address(bus, 18)); // type data exceeds this descriptor
    bus[10] = 6;
    assert(crs_i2c_address(bus, 18) == 0x2c);
    const uint8_t vendor[] = {0x8e, 19, 0, 2, 0, 1, 0, 0, 0, 1, 7, 0,
                              0x80, 0x1a, 0x06, 0, 0x15, 0, 0xaa, 'I', '2', 0, 0x79, 0};
    assert(crs_i2c_address(vendor, sizeof(vendor)) == 0x15);
    // a mouse, a precision touchpad, its configuration and a vendor collection: the two in the middle are left out
    uint8_t pad[] = {0x05,0x01,0x09,0x02,0xa1,0x01,0x85,0x01,0x09,0x01,0xa1,0x00,0x05,0x09,0x81,0x02,0xc0,0xc0,
                     0x05,0x0d,0x09,0x05,0xa1,0x01,0x85,0x04,0x09,0x22,0xa1,0x02,0x81,0x02,0xc0,0xc0,
                     0x05,0x0d,0x09,0x0e,0xa1,0x01,0x85,0x03,0xb1,0x02,0xc0,
                     0x06,0x00,0xff,0x09,0x01,0xa1,0x01,0x85,0x0d,0xb1,0x02,0xc0};
    assert(hid_mouse_only(pad, sizeof(pad)) == 34);          // 30 kept, and the usage page item of each left out one
    assert(pad[22] == 0x06 && pad[23] == 0x00 && pad[24] == 0xff);
    // touchpad first: the report size and logical minimum it declares still reach the mouse collection after it
    uint8_t first[] = {0x05,0x0d,0x09,0x05,0xa1,0x01,0x85,0x04,0x15,0x00,0x75,0x08,0x81,0x02,0xc0,
                       0x05,0x01,0x09,0x02,0xa1,0x01,0x81,0x02,0xc0};
    const uint8_t after[] = {0x05,0x0d,0x15,0x00,0x75,0x08, 0x05,0x01,0x09,0x02,0xa1,0x01,0x81,0x02,0xc0};
    assert(hid_mouse_only(first, sizeof(first)) == sizeof(after) && !memcmp(first, after, sizeof(after)));
    // without a mouse collection the descriptor stays as it is
    uint8_t only[] = {0x05,0x0d,0x09,0x05,0xa1,0x01,0xc0};
    assert(hid_mouse_only(only, sizeof(only)) == sizeof(only));
    // the mice of a descriptor: a digitizer is none, a report counts once, one without an id is 0
    uint8_t ids[4] = {9, 9, 9, 9};
    assert(hid_mice(only, sizeof(only), ids, 4) == 0);
    const uint8_t noId[] = {0x05,1,0x09,2,0xa1,1,0x75,8,0x81,6,0xc0}, tablet[] = {0x05,1,0x09,2,0xa1,1,0x85,3,0x75,1,0x81,2,0x75,16,0x81,2,0x75,8,0x81,6,0xc0};
    assert(hid_mice(noId, sizeof(noId), ids, 4) == 1 && ids[0] == 0);
    assert(hid_mice(tablet, sizeof(tablet), ids, 4) == 0);      // buttons, a place, a wheel
    const uint8_t two[] = {0x05,0x0d,0x09,0x05,0xa1,1,0x85,4,0x81,2,0xc0, 0x05,1,0x09,2,0xa1,1,0x85,2,0x09,1,0xa1,0,0x81,2,0x81,6,0xc0,0xc0,
                           0x05,1,0x09,6,0xa1,1,0x85,5,0x81,2,0xc0, 0x05,1,0x09,2,0xa1,1,0x85,7,0xb1,2,0x81,6,0xc0};
    assert(hid_mice(two, sizeof(two), ids, 4) == 2 && ids[0] == 2 && ids[1] == 7);
    assert(hid_mice(two, sizeof(two), ids, 1) == 1);
    for (size_t n = 0; n < sizeof(two); n++) hid_mice(std::vector<uint8_t>(two, two + n).data(), n, ids, 4);
    // another try for an interrupt: the pauses, and what counts as working
    InputRetry retry = {};
    for (uint32_t ms = 30000; ms <= 960000; ms *= 2) assert(retry_lost(&retry, 0) == ms);
    assert(!retry_lost(&retry, 0) && !retry_lost(&retry, kRetryLong - 1) && retry_lost(&retry, kRetryLong) == 30000);
    auto run = [&](int good, int late) {        // of every good + late reports; what it says, and after how many
        retry_start(&retry);
        for (int i = 0;; i++) {
            const RetrySays s = retry_look(&retry, i % (good + late) < good ? kInputInterrupt : kInputClock, true);
            retry_look(&retry, kInputClock, false);
            if (s != kRetryGoesOn) return s == kRetryWorks ? i + 1 : -(i + 1);
        }
    };
    assert(run(1, 0) == 64 && run(1, 1) == 64 && run(1, 3) == -64 && run(0, 1) == -16);
    retry_start(&retry);
    for (int i = 1; i < 200; i++) assert(retry_look(&retry, kInputInterrupt, false) == kRetryGoesOn);
    assert(retry_look(&retry, kInputInterrupt, false) == kRetryFails);
    retry_start(&retry);
    for (int i = 1; i < 390; i++) assert(retry_look(&retry, kInputInterrupt, i == 195) == kRetryGoesOn);
    puts("i2chid: ok");
}
