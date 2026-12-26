// The driver itself on a made-up IOKit with a made-up touchpad (a mouse in its first report) behind it: a pad that falls silent, a
// controller without power, a bus that hangs, sleep, unloading in any state. Run it with test_driver.sh.
#include "../shared/test_iokit.h"
#include <deque>

struct Controller; struct DWBus;
static int play_init(Controller *, DWBus *, uint8_t);
static int play_transfer(Controller *, DWBus *, const uint8_t *, size_t, uint8_t *, size_t);
#include "driver.inc"

struct Pad {
    std::vector<uint8_t> descriptor = {0x05,1,0x09,2,0xa1,1,0x85,1,0x09,1,0xa1,0,0x05,9,0x19,1,0x29,2,0x15,0,0x25,1,0x75,1,0x95,2,0x81,2,0x95,6,0x81,1,
        0x05,1,0x09,0x30,0x09,0x31,0x15,0x81,0x25,0x7f,0x75,8,0x95,2,0x81,6,0xc0,0xc0};
    std::deque<std::vector<uint8_t>> waiting;
    bool silent = false, hangs = false;         // refuses, or keeps the bus until the time is up
    unsigned resets = 0, reads = 0;
} pad;
static int play_init(Controller *, DWBus *b, uint8_t) { b->stuck = false; return registers[DW_COMP_TYPE / 4] == DW_MAGIC; }
static int play_transfer(Controller *, DWBus *b, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) {
    pad.reads++;
    if (pad.hangs) { b->stuck = true; IOSleep(100); return 0; }
    if (pad.silent) return 0;
    if (wn == 2) {
        uint8_t h[30] = {30, 0, 0, 1};
        h[4] = (uint8_t)pad.descriptor.size(); h[6] = 2; h[8] = 3; h[10] = 64; h[16] = 5; h[18] = 6; h[20] = 0x88; h[24] = 1;
        const uint8_t *from = w[0] == 1 ? h : pad.descriptor.data();
        const size_t have = w[0] == 1 ? sizeof(h) : pad.descriptor.size();
        for (size_t i = 0; i < rn; i++) r[i] = i < have ? from[i] : 0;
    } else if (wn >= 4) {
        if (w[3] == 1) { pad.resets++; pad.waiting.clear(); }
    } else {
        memset(r, 0, rn);
        if (rn > 2 && !pad.waiting.empty()) {
            const auto p = pad.waiting.front(); pad.waiting.pop_front();
            r[0] = (uint8_t)(p.size() + 2);
            memcpy(r + 2, p.data(), p.size());
        }
    }
    return 1;
}

static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("  FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static IOACPIPlatformDevice *bus, *node;
static AnathemaI2CHID *d;
static void begin(bool wired, bool starts = true) {
    pad = Pad(); logLines = 0;
    bus = new IOACPIPlatformDevice; node = new IOACPIPlatformDevice;
    const uint8_t memory[] = {0x86, 9, 0, 1, 0, 0, 0, 0xfe, 0, 0x10, 0, 0, 0x79, 0};
    const uint8_t serial[] = {0x8e, 19, 0, 1, 0, 1, 2, 0, 0, 1, 6, 0, 0x80, 0x1a, 6, 0, 0x2c, 0, 'A', 'B', 'C', 0, 0x79, 0};
    bus->says["_CRS"] = OSData::withBytes(memory, sizeof(memory));
    node->names = {"PNP0C50"};
    node->says["_CRS"] = OSData::withBytes(serial, sizeof(serial));
    node->says["_DSM"] = OSNumber::withNumber(1, 32);
    bus->children = {node};
    pad.silent = !starts;
    registers[DW_COMP_TYPE / 4] = DW_MAGIC;
    d = new AnathemaI2CHID; d->init(); d->attach(bus);
    const bool ok = d->start(bus);
    CHECK(ok == starts, "start: %s", d->stage);
    if (!ok || !wired) return;
    AnathemaI2CDevice *h = d->devices[0];       // its interrupt works after all
    h->interrupt = IOInterruptEventSource::interruptEventSource(d, AnathemaI2CHID::raised, bus, 0);
    d->loop->addEventSource(h->interrupt);
    h->interrupt->enable(); h->polled = false; h->watch.proven = true;
}
static void run(uint32_t ms) {
    for (uint64_t end = clockNs + ms * 1000000ull; d->timer->armed && clockNs + d->timer->ms * 1000000ull <= end;) {
        clockNs += d->timer->ms * 1000000ull;
        d->timer->armed = false;
        d->loop->runAction([](OSObject *, void *, void *, void *, void *) { AnathemaI2CHID::fired(d, d->timer); return 0; }, d);
    }
}
static void interrupt() {
    IOInterruptEventSource *s = d->devices[0]->interrupt;
    if (s && s->on) d->loop->runAction([](OSObject *, void *p, void *, void *, void *) { AnathemaI2CHID::raised(d, (IOInterruptEventSource *)p, 1); return 0; }, d, s);
}
static void report(uint8_t buttons, uint8_t x) { pad.waiting.push_back({1, buttons, x, 0}); interrupt(); run(20); }
static bool pressed() { auto &l = d->devices[0]->last; return l.size() > 1 && l[1]; }
static void clean() {
    for (auto *o : {bus, node}) { for (auto &s : o->says) s.second->release(); o->says.clear(); }
    bus->children.clear(); bus->release(); node->release();
}
static void end() {
    AnathemaI2CDevice *h = d->devices[0];
    h->retain();
    d->willTerminate(bus, 0);
    CHECK(!d->timer->armed, "the timer runs after the end");
    CHECK(!h->interrupt || !h->interrupt->on, "the interrupt is on after the end");
    h->stop(d); h->detach(d);
    const unsigned reads = pad.reads;
    d->stop(bus); d->stop(bus);
    d->setPowerState(0, bus); d->setPowerState(1, bus);
    if (d->timer->armed) run(100);
    CHECK(pad.reads == reads, "it is read after the end");
    CHECK(!h->late, "reports to a device that has stopped");
    d->detach(bus); d->release(); h->release(); clean();
}

static void unload() {
    const int o = objects, l = locks;
    for (int i = 0; i < 6; i++) {
        begin(i & 1);
        report(1, 5); CHECK(pressed(), "no button");
        if (i == 2) d->setPowerState(0, bus);
        if (i == 3) { pad.hangs = true; run(5000); }
        if (i == 4) { d->setPowerState(0, bus); d->setPowerState(1, bus); }
        end();
        CHECK(objects == o && locks == l, "round %d: %d objects, %d locks left", i, objects - o, locks - l);
    }
    begin(false, false);                        // a start that fails leaves nothing behind either
    d->detach(bus); d->release(); clean();
    CHECK(objects == o && locks == l, "a failed start: %d objects, %d locks left", objects - o, locks - l);
}
static void silent() {                          // it refuses, or holds the bus, with the button down
    for (int how = 0; how < 4; how++) {
        begin(how & 1);
        report(1, 5); report(1, 6); CHECK(pressed(), "no button");
        AnathemaI2CDevice *h = d->devices[0];
        bool &fault = how < 2 ? pad.silent : pad.hangs;
        fault = true; interrupt(); run(100); if (how < 2) CHECK(pressed(), "way %d: a pad that dozes drops what it drags", how);
        fault = false; run(200); report(1, 7); CHECK(pressed(), "way %d: no button", how);
        fault = true; interrupt(); run(6000);
        CHECK(!pressed(), "way %d: the button is held for ever", how);
        const unsigned got = h->got, lines = logLines;
        run(60000);
        CHECK(h->got == got, "way %d: %u reports made up", how, h->got - got);
        CHECK(logLines - lines < 3, "way %d: %u lines", how, logLines - lines);
        fault = false; run(5000);
        report(1, 7); CHECK(pressed(), "way %d: dead after it came back", how);
        report(0, 0); CHECK(!pressed(), "way %d: held", how);
        end();
    }
}
static void wake() {
    for (int irq = 0; irq < 2; irq++) {
        begin(irq);
        for (int i = 0; i < 5; i++) {
            report(1, 5);
            d->setPowerState(0, bus);
            unsigned reads = pad.reads; interrupt(); if (d->timer->armed) run(1000);
            CHECK(pad.reads == reads, "read while asleep");
            if (i == 1 || i == 2) registers[DW_COMP_TYPE / 4] = 0xffffffff;     // no power for 5 s
            if (i == 3) pad.hangs = true;
            if (i == 4) pad.silent = true;
            const uint64_t t = sleptMs; const unsigned resets = pad.resets;
            d->setPowerState(1, bus);
            CHECK(sleptMs - t < 50, "round %d: waking waits %lu ms", i, (unsigned long)(sleptMs - t));
            run(5000);
            CHECK(!pressed(), "round %d: the button is held", i);
            registers[DW_COMP_TYPE / 4] = DW_MAGIC; pad.hangs = pad.silent = false;
            run(20000);
            if (i < 3) CHECK(pad.resets > resets, "round %d: not set up again", i);
            report(1, 5); CHECK(pressed(), "round %d: dead", i);
        }
        end();
    }
}
static void anything() {                        // random reports, faults and sleep
    begin(true); srand(5);
    for (int i = 0; i < 100000; i++) {
        const int w = rand() % 1000;
        if (w == 0) pad.silent = !pad.silent;
        if (w == 1) pad.hangs = !pad.hangs;
        if (w == 2) registers[DW_COMP_TYPE / 4] = rand() & 1 ? DW_MAGIC : 0xffffffff;
        if (w == 3) d->setPowerState(rand() & 1, bus);
        if (w > 700 && pad.waiting.size() < 9) { std::vector<uint8_t> v(1 + rand() % 61); for (auto &b : v) b = (uint8_t)rand(); pad.waiting.push_back(v); }
        interrupt(); run(rand() % 20);
    }
    d->setPowerState(1, bus); registers[DW_COMP_TYPE / 4] = DW_MAGIC; pad.hangs = pad.silent = false; pad.waiting.clear(); run(60000);
    report(1, 5); CHECK(pressed(), "dead at the end"); report(0, 1); CHECK(!pressed(), "held at the end");
    end();
}
int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    clockNs = 1000000000;
    const struct { const char *name; void (*run)(); } cases[] = {{"unload", unload}, {"silent", silent}, {"wake", wake}, {"random", anything}};
    for (auto &c : cases) {
        bool want = argc < 2;
        for (int i = 1; i < argc; i++) want |= !strcmp(argv[i], c.name);
        if (!want) continue;
        const int before = bad;
        c.run();
        printf("%s: %s\n", c.name, bad == before ? "ok" : "BAD");
    }
    return bad != 0;
}
