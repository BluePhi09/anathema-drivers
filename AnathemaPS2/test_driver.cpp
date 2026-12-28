// The driver itself on a made-up IOKit with a made-up i8042 behind it: a controller that is gone, slow, stuck or babbles, a
// device that falls silent or is plugged in, sleep, unloading in any state. Run it with test_driver.sh.
#include "../shared/test_iokit.h"
#include <deque>

// ---------------------------------------------------------------- the controller at ports 0x60 and 0x64
struct Port {
    struct Byte { uint8_t b; bool aux; };
    std::deque<Byte> out;
    uint8_t config = 0x47, command = 0;
    bool there = true, busy = false;            // answers at all; never takes a byte
    int stuck = -1;                             // this byte is there for ever
    bool stuckAux = false;
    bool mute[2] = {false, false};              // keyboard, mouse: nothing plugged in
    bool on[2] = {false, false};                // the device was told to report
    bool babble = false;                        // the mouse never stops while the keyboard is asked
    bool noLights = false;                      // the keyboard does not take its lights
    uint8_t lights = 0;
    unsigned long reads = 0, writes = 0;
} port;
static bool toAux;
static uint8_t expect[2];
static void reply(bool aux, uint8_t b) { port.out.push_back({b, aux}); }
static void deviceByte(bool aux, uint8_t b) {
    if (port.mute[aux]) return;
    if (expect[aux]) { if (expect[aux] == 0xed) port.lights = b; expect[aux] = 0; reply(aux, 0xfa); return; }
    if (!aux && b == 0xed && port.noLights) return;
    reply(aux, 0xfa);
    if (b == 0xf3 || b == 0xed) expect[aux] = b;
    if (b == 0xf2) reply(aux, 0);
    if (b == 0xf4) port.on[aux] = true;
    if (b == 0xf6) port.on[aux] = false;
}
static uint8_t inb_(uint16_t p) {
    port.reads++;
    if (!port.there) return 0xff;
    if (port.babble && port.out.empty()) reply(true, 0x08);
    if (p == 0x64) {
        uint8_t s = 0x14 | (port.busy ? 2 : 0);
        if (port.stuck >= 0) return s | 1 | (port.stuckAux ? 0x20 : 0);
        if (!port.out.empty()) s |= 1 | (port.out.front().aux ? 0x20 : 0);
        return s;
    }
    if (port.stuck >= 0) return (uint8_t)port.stuck;
    if (port.out.empty()) return 0;
    const uint8_t b = port.out.front().b; port.out.pop_front(); return b;
}
static void outb_(uint16_t p, uint8_t v) {
    port.writes++;
    if (!port.there || port.busy) return;
    if (p == 0x64) {
        port.command = v; toAux = v == 0xd4;
        if (v == 0x20) reply(false, port.config);
        return;
    }
    if (port.command == 0x60) port.config = v;
    else deviceByte(toAux, v);
    port.command = 0; toAux = false;
}

// ---------------------------------------------------------------- what the shared IOKit lacks and only this driver uses
typedef void *thread_t; typedef int wait_result_t; enum { KERN_SUCCESS = 0 };
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *t) { *t = nullptr; f(a, 0); return 0; }
static void thread_deallocate(thread_t) {} static void thread_terminate(thread_t) {} static thread_t current_thread() { return nullptr; }
#include "driver.inc"

// ---------------------------------------------------------------- the machine around it
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("  FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static AnathemaPS2 *d;
static IOService *root;
static std::vector<IOHIDDevice *> kids;         // as IOKit would keep them: until they are stopped
static IOACPIPlatformDevice *acpi[2];
static void run(uint32_t ms) {                  // the clock of the machine
    for (uint64_t end = clockNs + ms * 1000000ull; d->timer && d->timer->armed && clockNs + d->timer->ms * 1000000ull <= end;) {
        clockNs += d->timer->ms * 1000000ull;
        d->timer->armed = false;
        d->loop->runAction([](OSObject *, void *, void *, void *, void *) { d->timer->action(d->timer->owner, d->timer); return 0; }, d);
    }
}
static void interrupt(int which) {
    IOInterruptEventSource *s = d->source[which];
    if (s && s->on) d->loop->runAction([](OSObject *, void *p, void *, void *, void *) { auto *s = (IOInterruptEventSource *)p; s->action(s->owner, s, 1); return 0; }, d, s);
}
static void key(uint8_t b) { reply(false, b); interrupt(0); }
static void begin(bool irq = true) {
    port = Port(); expect[0] = expect[1] = 0; toAux = false; logLines = 0; busyUs = sleptMs = 0;
    root = new IOService; d = new AnathemaPS2;
    static const char *const id[2] = {"PNP0303", "PNP0F13"};
    for (int i = 0; i < 2; i++) { acpi[i] = new IOACPIPlatformDevice; acpi[i]->names.insert(id[i]); acpi[i]->line = irq; planeEntries.push_back(acpi[i]); }
    d->init(); d->attach(root);
    CHECK(d->start(root), "start");
    run(200);
}
static void end(bool twice = false) {           // as IOKit does it: from the top "will", then the stops from the bottom
    d->willTerminate(root, 0);
    AnathemaPS2HID *h[2] = {d->keyboard, d->pointer};
    for (auto *x : h) if (x) { x->willTerminate(d, 0); x->retain(); x->stop(d); x->detach(d); }
    const unsigned long before = port.reads;
    if (d->timer && d->timer->armed) CHECK(false, "the timer runs after the end");
    for (auto *s : d->source) if (s && s->on) CHECK(false, "an interrupt is on after the end");
    d->stop(root);
    if (twice) d->stop(root);
    d->setPowerState(1, root);
    CHECK(port.reads == before, "the ports are read after the end");
    uint8_t b[2] = {1, 2};
    auto *m = IOBufferMemoryDescriptor::withBytes(b, 2, 0);
    if (h[0]) h[0]->setReport(m, kIOHIDReportTypeOutput, 0);        // somebody still holds the keyboard
    m->release();
    CHECK(port.reads == before, "the ports are read by a keyboard whose driver has gone");
    d->detach(root); d->release();
    for (auto *x : h) if (x) x->release();
    for (auto *&a : acpi) { a->release(); a = nullptr; }
    planeEntries.clear(); root->release();
}
static bool held() { auto &l = d->keyboard->last; for (size_t i = 1; i < l.size(); i++) if (l[i]) return true; return false; }
static bool pressed() { return !d->pointer->last.empty() && d->pointer->last[0]; }

static void unload() {
    const int o = objects, l = locks;
    for (int i = 0; i < 5; i++) {
        begin(i & 1);
        CHECK(d->keyboard && d->pointer, "devices");
        key(0x1e);
        if (i == 2) d->setPowerState(0, root);
        if (i == 3) { port.there = false; run(3000); }
        end(i == 4);
        CHECK(objects == o && locks == l, "round %d: %d objects, %d locks left", i, objects - o, locks - l);
    }
}
static void gone() {                            // all ones, and back after 5 s
    begin();
    key(0x1e); CHECK(held(), "the key is not down");
    reply(true, 0x09); reply(true, 0); reply(true, 0); interrupt(1); CHECK(pressed(), "the button is not down");
    port.there = false;
    const unsigned got = d->pointer->got, lines0 = logLines;
    interrupt(0); interrupt(1); run(100);
    CHECK(!held() && !pressed(), "held while the controller is gone");
    const unsigned long r = port.reads; busyUs = 0;
    for (int i = 0; i < 1000; i++) interrupt(i & 1);
    run(5000);
    CHECK(d->pointer->got - got <= 2, "%u movements made up", d->pointer->got - got);
    CHECK(port.reads - r < 200, "%lu reads of a controller that is gone", port.reads - r);
    CHECK(busyUs < 5000, "%lu us busy", (unsigned long)busyUs);
    CHECK(logLines - lines0 <= 2, "%u lines of log", logLines - lines0);
    port.there = true; run(20000);
    key(0x1e); CHECK(held(), "dead after it came back"); key(0x9e); CHECK(!held(), "still down");
    end();
}
static void stuck() {                           // a byte that never goes away: Enter, then a mouse packet's first byte
    for (int aux = 0; aux < 2; aux++) {
        begin();
        const unsigned got = d->keyboard->got + d->pointer->got;
        port.stuck = aux ? 0x09 : 0x1c; port.stuckAux = aux;
        interrupt(aux); run(100);
        CHECK(!held() && !pressed(), "held");
        CHECK(d->keyboard->got + d->pointer->got - got <= 8, "%u reports", d->keyboard->got + d->pointer->got - got);
        const unsigned long r = port.reads; busyUs = 0;
        run(60000);
        CHECK(port.reads - r < 60000, "%lu reads in a minute", port.reads - r);
        CHECK(busyUs < 600000, "%lu us of a minute busy", (unsigned long)busyUs);
        CHECK(logLines < 24, "%u lines", (unsigned)logLines);
        port.stuck = -1; port.out.clear(); run(30000);
        key(0x1e); CHECK(held(), "dead after it came back");
        end();
    }
}
static void wake() {
    begin();
    for (int i = 0; i < 5; i++) {
        key(0x1e);
        d->setPowerState(0, root);
        const unsigned long r = port.reads;
        interrupt(0); run(1000);
        CHECK(port.reads == r, "read while asleep");
        if (i == 1 || i == 2) port.there = false;                   // slow to come back
        if (i == 3) port.busy = true;
        if (i == 4) port.mute[0] = true;                            // the controller is there, its keyboard not yet
        port.out.clear();
        const uint64_t t = sleptMs + busyUs / 1000;
        d->setPowerState(1, root);
        CHECK(sleptMs + busyUs / 1000 - t < 100, "round %d: waking waits %lu ms", i, (unsigned long)(sleptMs + busyUs / 1000 - t));
        busyUs = 0;
        run(3000);
        CHECK(busyUs < 30000, "round %d: %lu us busy", i, (unsigned long)busyUs);
        port.there = true; port.busy = false; port.mute[0] = false;
        run(10000);
        CHECK(!held(), "round %d: held", i);
        key(0x1e); CHECK(held(), "round %d: keyboard dead", i); key(0x9e);
        reply(true, 0x08); reply(true, 5); reply(true, 0);
        const unsigned got = d->pointer->got; interrupt(1);
        CHECK(d->pointer->got == got + 1, "round %d: mouse dead", i);
    }
    end();
}
static void plugged() {
    begin();
    port.on[1] = false; reply(true, 0xaa); reply(true, 0); interrupt(1); run(3000);
    CHECK(port.on[1], "a mouse plugged in stays dead");
    CHECK(!pressed(), "a button");
    key(0x1e); key(0xaa); CHECK(!held(), "held by a keyboard that was pulled out");
    key(0x2a); key(0x1e); key(0xaa); CHECK(held(), "a left shift going up lets go of a key"); key(0x9e); CHECK(!held(), "held");
    end();
}
static void lights() {                          // who switches them waits for it
    begin();
    uint8_t b[2] = {1, 2}; auto *m = IOBufferMemoryDescriptor::withBytes(b, 2, 0);
    CHECK(d->keyboard->setReport(m, kIOHIDReportTypeOutput, 0) == 0 && port.lights == 4, "caps lock's light");
    port.lights = 0; port.out.clear(); key(0xaa); run(100);
    CHECK(port.lights == 4, "a keyboard plugged in again: lights %d", port.lights);
    d->setPowerState(0, root); port.lights = 0; port.out.clear(); d->setPowerState(1, root); run(3000);
    CHECK(port.lights == 4, "after a sleep: lights %d", port.lights);
    d->setPowerState(0, root); port.lights = 4; port.out.clear();
    uint8_t c[2] = {1, 1}; auto *w = IOBufferMemoryDescriptor::withBytes(c, 2, 0);
    CHECK(d->keyboard->setReport(w, kIOHIDReportTypeOutput, 0) == 0, "changed while asleep: refused");
    d->setPowerState(1, root); run(3000);
    CHECK(port.lights == 2, "changed while asleep: lights %d", port.lights);
    c[1] = 0; auto *off = IOBufferMemoryDescriptor::withBytes(c, 2, 0);
    port.there = false; interrupt(0); run(50); d->keyboard->setReport(off, kIOHIDReportTypeOutput, 0);
    port.there = true; run(20000);
    CHECK(port.lights == 0, "off while the controller was gone: lights %d", port.lights);
    w->release(); off->release();
    key(0xe0); key(0x22); CHECK(d->keyboard->last.size() == 3 && d->keyboard->last[0] == 2 && d->keyboard->last[1] == 8, "play key");
    key(0xe0); key(0xa2); key(0xe0); key(0x5f); CHECK(d->keyboard->last.size() == 3 && d->keyboard->last[2] == 1, "sleep key");
    run(100); key(0xe0); key(0xdf); CHECK(d->keyboard->last[2] == 1, "a tap on Sleep is over after 100 ms: a mistake to macOS");
    run(300); CHECK(d->keyboard->last[2] == 1, "sleep key: up after 400 ms");
    run(800); CHECK(d->keyboard->last[2] == 0, "sleep key: still down after 1200 ms, macOS shows the dialog");
    key(0xe0); key(0x5e); run(2000); CHECK(d->keyboard->last[1] == 0x80, "power key held: up by itself"); key(0xe0); key(0xde); CHECK(d->keyboard->last[1] == 0, "power key up");
    port.noLights = true; port.babble = true; sleptMs = 0; busyUs = 0;
    d->keyboard->setReport(m, kIOHIDReportTypeOutput, 0);
    CHECK(sleptMs + busyUs / 1000 < 1000, "beside a mouse that never stops: %lu ms", (unsigned long)(sleptMs + busyUs / 1000));
    port.babble = false; port.out.clear(); run(100); sleptMs = 0;
    for (int i = 0; i < 20; i++) d->keyboard->setReport(m, kIOHIDReportTypeOutput, 0);
    CHECK(sleptMs < 1000, "20 presses of caps lock wait %lu ms", (unsigned long)sleptMs);
    m->release();
    end();
}
static void first() {                           // at the first look: silent, then there; never there
    for (int i = 0; i < 2; i++) {
        port = Port(); root = new IOService; d = new AnathemaPS2;
        acpi[0] = new IOACPIPlatformDevice; acpi[0]->names.insert("PNP0303"); acpi[1] = new IOACPIPlatformDevice;
        planeEntries = {acpi[0]};
        d->init(); d->attach(root); logLines = 0;
        port.busy = true; busyUs = 0;
        CHECK(d->start(root), "start");
        run(1000); if (!i) port.busy = false;
        run(60000);
        CHECK(!d->keyboard == !!i, "looked for %d: keyboard %d", i, d->keyboard != nullptr);
        CHECK(logLines == 1, "%u lines", (unsigned)logLines);
        CHECK(busyUs < 100000, "%lu us busy", (unsigned long)busyUs);
        const unsigned long r = port.reads; run(60000);
        CHECK(!i || port.reads == r, "goes on for ever");
        end();
    }
}
/* Each thing the start, the set-up after it and a wake ask for refused once. None of that may break anything or leave
 * something behind, what came up works, and what did not come up is not said to be there */
static void nomemory() {
    int places = 0, deaf = 0;
    for (int when = 0; when < 2; when++) for (int at = 1;; at++) {
        const int o = objects, l = locks;
        port = Port(); logLines = 0; lastLog[0] = 0;
        root = new IOService; d = new AnathemaPS2;
        static const char *const id[2] = {"PNP0303", "PNP0F13"};
        for (int i = 0; i < 2; i++) { acpi[i] = new IOACPIPlatformDevice; acpi[i]->names.insert(id[i]); acpi[i]->line = true; planeEntries.push_back(acpi[i]); }
        d->init(); failAt = 0; d->attach(root);
        if (!when) { asked = 0; failAt = at; }
        const bool up = d->start(root);
        if (up && d->timer) run(200);
        if (when && d->keyboard) {              // in use: a key, the lights, a sleep with a key held
            asked = 0; failAt = at;
            uint8_t b[2] = {1, 2}; auto *m = IOBufferMemoryDescriptor::withBytes(b, 2, 0);
            key(0x1e); if (m) { d->keyboard->setReport(m, kIOHIDReportTypeOutput, 0); m->release(); }
            d->setPowerState(0, root); d->setPowerState(1, root); run(3000);
        }
        const bool all = failAt > asked;
        failAt = 0; places += !all;
        CHECK(logLines <= 3, "place %d.%d: %u lines", when, at, (unsigned)logLines);
        if (d->keyboard) { key(0x1e); d->report(); run(100); CHECK(held(), "place %d.%d: a keyboard that is there is dead", when, at); key(0x9e); }
        else { deaf++; CHECK(!all, "no keyboard with memory"); CHECK(!strstr(lastLog, "keyboard 1"), "place %d.%d: no keyboard, but the log says there is one", when, at); }
        if (up) end();
        else { d->detach(root); d->release(); for (auto *&a : acpi) { a->release(); a = nullptr; } planeEntries.clear(); root->release(); }
        CHECK(objects == o && locks == l, "place %d.%d: %d objects, %d locks left", when, at, objects - o, locks - l);
        if (all) break;
    }
    CHECK(places > 20, "%d places", places);
    printf("  %d places, %d of them leave no keyboard\n", places, deaf);
}
static void anything() {                          // any status, any data, for long: nothing may break
    begin();
    srand(7);
    for (int i = 0; i < 200000; i++) {
        const int w = rand() % 1000;
        if (w == 0) port.there = !port.there;
        if (w == 1) port.busy = !port.busy;
        if (w == 2) port.stuck = rand() % 3 ? -1 : rand() & 0xff;
        if (w == 3) port.mute[rand() & 1] ^= 1;
        if (w == 4) d->setPowerState(rand() & 1, root);
        if (w > 500 && port.out.size() < 64) reply(rand() & 1, (uint8_t)rand());
        if (w > 700) interrupt(rand() & 1);
        run(rand() % 20);
    }
    d->setPowerState(1, root); port.there = true; port.busy = false; port.stuck = -1; port.mute[0] = port.mute[1] = false;
    port.out.clear(); run(60000);
    key(0xb6); key(0x1e); CHECK(held(), "dead at the end"); key(0x9e); CHECK(!held(), "held at the end");
    end();
}
int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const struct { const char *name; void (*run)(); } cases[] = {{"unload", unload}, {"gone", gone}, {"stuck", stuck}, {"wake", wake},
        {"plugged", plugged}, {"lights", lights}, {"first", first}, {"nomemory", nomemory}, {"random", anything}};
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
