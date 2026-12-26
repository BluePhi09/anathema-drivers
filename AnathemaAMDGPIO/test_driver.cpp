// The driver on a made-up IOKit: see test_driver.sh
#include "../shared/test_iokit.h"
#include <thread>

static int held;                        // what start took and free has to give back
#define IONew(T, n) (refused() ? nullptr : (held++, (T *)malloc(sizeof(T) * (n))))      // not cleared, as in the kernel
#define IODelete(p, T, n) (held--, ::free(p))
struct IOSimpleLock {}; typedef int IOInterruptState;
static IOSimpleLock *IOSimpleLockAlloc() { return refused() ? nullptr : (held++, new IOSimpleLock); }
static void IOSimpleLockFree(IOSimpleLock *l) { held--; delete l; }
static int IOSimpleLockLockDisableInterrupt(IOSimpleLock *) { return 0; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *, int) {}

/* The made-up chip. A pin's status bits are cleared by writing a one. After an interrupt it sends no other one before it
 * has seen the end of interrupt. */
static bool waiting;                    // for that
static int reads, oddAfter, oddCount, dropWrites;        // so many good reads, then so many odd ones; writes that get lost
static uint32_t (*odd)(uint32_t good);
static uint32_t chipRead(uint32_t off) {
    const uint32_t v = registers[off / 4];
    reads++;
    if (!oddCount) return v;
    if (oddAfter) { oddAfter--; return v; }
    oddCount--;
    return odd(v);
}
static void chipWrite(uint32_t off, uint32_t v) {
    if (dropWrites) { dropWrites--; return; }
    const uint32_t once = 0x30000000, old = registers[off / 4];
    if (off == 0xfc) { if (v & 0x20000000) waiting = false; registers[off / 4] = v & ~0x20000000u; return; }
    registers[off / 4] = (v & ~once) | (old & ~v & once);
}

typedef int IOInterruptVectorNumber;
typedef void (*IOInterruptHandler)(void *, void *, IOService *, int);
typedef IOInterruptHandler IOInterruptAction;
enum { kIOInterruptTypeEdge, kIOInterruptTypeLevel };
#define OSMemberFunctionCast(t, o, f) ((t)nullptr)
struct IOInterruptVector {
    volatile char interruptActive, interruptDisabledSoft, interruptDisabledHard, interruptRegistered;
    IOLock *interruptLock; IOService *nub; int source; void *target; IOInterruptHandler handler; void *refCon;
};
struct IOInterruptSource { OSData *vectorData; };
static size_t mapped;
struct Map : IOMemoryMap { size_t getLength() override { return mapped; } };
static std::atomic<int> lineTaken;
static bool alone;                      // no second client: don't wait for it
static int controllers;
struct Platform { int registerInterruptController(OSSymbol *, IOService *) { if (refused()) return 1; controllers++; return 0; } } platform;
struct Nub : IOACPIPlatformDevice {
    uint32_t uid = 0;
    int evaluateInteger(const char *, UInt32 *v) { *v = uid; return refused(); }
    Map *mapDeviceMemoryWithIndex(int, int) { return refused() ? nullptr : new Map; }
    uint64_t getRegistryEntryID() { return 7; }
    int registerInterrupt(int, void *, IOInterruptAction, void *) {       // the kernel takes one handler for a source
        if (alone) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return lineTaken++ ? 9 : 0;
    }
    void enableInterrupt(int) {}
    int sentFor = 0;
    void causeInterrupt(int) { sentFor++; }
};
struct Client : Nub { OSArray *specs; };
static OSArray *specsOf(IOService *s) { return static_cast<Client *>(s)->specs; }
struct IOInterruptController : IOService {
    IOInterruptVector *vectors;
    Nub *getProvider() { return static_cast<Nub *>(under); }
    Platform *getPlatform() { return &platform; }
    virtual bool terminate(IOOptionBits = 0) { return true; }
    virtual IOReturn registerInterrupt(IOService *nub, int, void *, IOInterruptHandler handler, void *) {
        const int pin = *(const uint32_t *)static_cast<OSData *>(specsOf(nub)->getObject(0))->getBytesNoCopy();
        IOInterruptVector &v = vectors[pin];
        v.handler = handler; v.interruptDisabledSoft = v.interruptDisabledHard = 1;
        initVector(pin, &v);
        v.interruptRegistered = 1;
        return 0;
    }
    virtual IOReturn getInterruptType(IOService *, int, int *) { return 0; }
    virtual IOInterruptAction getInterruptHandlerAddress() { return nullptr; }
    virtual IOReturn handleInterrupt(void *, IOService *, int) { return 0; }
    virtual bool vectorCanBeShared(IOInterruptVectorNumber, IOInterruptVector *) { return true; }
    virtual void initVector(IOInterruptVectorNumber, IOInterruptVector *) {}
    virtual int getVectorType(IOInterruptVectorNumber, IOInterruptVector *) { return 0; }
    virtual void disableVectorHard(IOInterruptVectorNumber, IOInterruptVector *) {}
    virtual void enableVector(IOInterruptVectorNumber, IOInterruptVector *) {}
    virtual IOReturn enableInterrupt(IOService *, int) { return 0; }
    virtual IOReturn disableInterrupt(IOService *, int) { return 0; }
};
#include "driver.inc"

static int bad;
static void ok(bool yes, const char *what) { printf("%-90s %s\n", what, yes ? "ok" : "FAILED"); bad += !yes; }
static AnathemaAMDGPIO *make(Nub *nub) {
    auto *d = new AnathemaAMDGPIO; if (d->attach(nub)) {
        if (d->start(nub)) return d;
        d->detach(nub);
    }
    d->release(); return nullptr;
}
static int calls;
static void called(void *, void *, IOService *, int) { calls++; }
static Client *client(uint32_t pin, uint32_t flags) {
    const uint32_t w[2] = {pin, flags}; const uint64_t n = pin;
    const OSObject *o = OSData::withBytes(w, 8);
    Client *c = new Client; c->specs = OSArray::withObjects(&o, 1);
    c->_interruptSources = new IOInterruptSource{OSData::withBytes(&n, 8)};
    return c;
}
static const uint32_t kOpen = AMDGPIO_CONF_INT_MASK | AMDGPIO_CONF_INT_EN, kOwn = 0x00160025, kMaster = 0x40008000;
// the chip sends interrupts as long as an open pin has something latched; how many it took
static int deliver(AnathemaAMDGPIO *d) {
    int n = 0;
    for (; n < 50 && !waiting; n++) {
        uint64_t groups = 0;
        for (int pin = 0; pin < 184; pin++)
            if (pin != 63 && registers[pin] & AMDGPIO_CONF_INT_STS && (registers[pin] & kOpen) == kOpen) groups |= 1ull << pin / 4;
        if (!groups) break;
        registers[AMDGPIO_IRQ_STS / 4] = (uint32_t)groups; registers[AMDGPIO_IRQ_STS / 4 + 1] = (uint32_t)(groups >> 32);
        waiting = true;
        d->handleInterrupt(nullptr, nullptr, 0);
    }
    return n;
}
static bool hears(AnathemaAMDGPIO *d, int pin) {
    const int was = calls;
    registers[pin] |= AMDGPIO_CONF_INT_STS;
    return deliver(d) < 50 && calls > was;
}
static void again(AnathemaAMDGPIO *d, Client *c) { d->disableInterrupt(c, 0); d->enableInterrupt(c, 0); }
static void firmware() {
    for (auto &x : registers) x = 0;
    registers[9] = registers[10] = kOwn; registers[20] = 0x0004a000; registers[AMDGPIO_IRQ_MASTER / 4] = kMaster;
    waiting = false; oddCount = oddAfter = dropWrites = 0;
}
static uint32_t seed = 1, last;
static uint32_t (*const kinds[])(uint32_t) = {
    [](uint32_t) { return 0xffffffffu; }, [](uint32_t) { return 0u; }, [](uint32_t) { return 0x5a5a5a5au; },
    [](uint32_t v) { return v ^ 0x1700u; }, [](uint32_t) { return seed = seed * 1664525 + 1013904223; }, [](uint32_t) { return last; }};
int main() {
    auto *nub = new Nub; mapped = 0x400;
    bool clean = true; int places = 0;
    for (failAt = 1;; failAt++) {
        asked = 0; const int o = objects, l = locks, h = held;
        if (AnathemaAMDGPIO *d = make(nub)) { failAt = 0; (void)d; break; }
        places++; clean &= objects == o && locks == l && held == h;
    }
    ok(places > 180 && clean, "a start that fails at any place gives everything back");
    failAt = 0; mapped = 0x100;
    { const int n = controllers; ok(!make(nub) && controllers == n, "fewer registers than it uses: not taken"); }
    mapped = 0x400;
    AnathemaAMDGPIO *d = make(nub);
    ok(!d->terminate(0) && !d->terminate(1), "an unload is refused: clients hold its pins");
    firmware();
    IOReturn r[2]; Client *c[2] = {client(9, LR_GPIO_LEVEL), client(10, LR_GPIO_EDGE | LR_GPIO_ACTLO)};
    std::thread a([&] { r[0] = d->registerInterrupt(c[0], 0, nullptr, called, nullptr); }), b([&] { r[1] = d->registerInterrupt(c[1], 0, nullptr, called, nullptr); });
    a.join(); b.join();
    ok(!r[0] && !r[1] && lineTaken == 1, "two clients at the same moment both get their pin");
    const uint32_t level = kOwn | AMDGPIO_CONF_LEVEL, edge = kOwn | AMDGPIO_CONF_ACTLO;
    ok(registers[9] == level && registers[10] == edge, "off as yet, the firmware's other settings kept");
    for (Client *x : c) d->enableInterrupt(x, 0);
    ok(registers[9] == (level | kOpen) && registers[10] == (edge | kOpen) && hears(d, 9) && hears(d, 10), "then open and heard");

    uint32_t well[1024]; memcpy(well, registers, sizeof(well));
    for (auto &x : registers) x = 0xffffffff;
    calls = reads = 0; d->handleInterrupt(nullptr, nullptr, 0);
    ok(!calls && reads < 1000, "a chip that reads as all ones calls nobody, and that is soon over");
    d->sc_missed[10] = true;                // an edge that was to be handed on, and then it dies
    d->handleInterrupt(nullptr, nullptr, 0);
    ok(!calls && d->sc_missed[10], "nor for an edge that came before it died");
    memcpy(registers, well, sizeof(well)); registers[AMDGPIO_IRQ_STS / 4] = registers[AMDGPIO_IRQ_STS / 4 + 1] = 0;
    d->handleInterrupt(nullptr, nullptr, 0);
    ok(calls == 1 && !d->sc_missed[10], "which is handed on once it answers again");
    d->setPowerState(0, d); registers[9] = registers[10] = kOwn; waiting = true; d->setPowerState(1, d);
    ok(registers[9] == (level | kOpen) && registers[10] == (edge | kOpen) && hears(d, 9) && hears(d, 10),
       "pins that were well come back after a sleep, an end of interrupt due before it included");
    for (auto &x : registers) x = 0xffffffff;
    d->setPowerState(0, d); firmware(); d->setPowerState(1, d);
    ok(registers[9] == (level | kOpen) && registers[20] == 0x0004a000 && hears(d, 10), "also if the chip did not answer when it fell asleep");

    // an end of interrupt that never arrives: the controller is silent for every pin from then on
    for (int i = 0; i < 2; i++) {
        firmware(); for (Client *x : c) again(d, x);
        registers[9 + i] |= AMDGPIO_CONF_INT_STS; deliver(d);
        waiting = true;                     // that one was lost
        bool silent = !hears(d, 9) && !hears(d, 10);
        again(d, c[i]); deliver(d);
        ok(silent && hears(d, 9) && hears(d, 10), i ? "the same, tried again by an edge pin" : "a client that tries its pin again makes up for a lost end of interrupt, for all pins");
    }
    firmware(); for (Client *x : c) again(d, x);
    d->disableInterrupt(c[1], 0); dropWrites = 1; d->enableInterrupt(c[1], 0); registers[10] = edge;    // the enabling itself was lost
    again(d, c[1]);
    ok(hears(d, 10), "and for a lost write of its pin");

    // odd reads: at any place of registering, enabling, interrupts, a sleep; the pins are as they should be after one more try
    alone = true;
    int wrong = 0, deaf = 0, foreign = 0, tries = 0; long most = 0;
    for (auto kind : kinds) for (int count : {1, 2, 5, 16}) for (int after = 0; after < 130; after += after < 60 ? 1 : 7) {
        AnathemaAMDGPIO *e = make(nub);
        firmware(); odd = kind; last = registers[9]; oddAfter = after; oddCount = count;
        for (Client *x : c) e->registerInterrupt(x, 0, nullptr, called, nullptr);
        for (Client *x : c) e->enableInterrupt(x, 0);
        for (int k = 0; k < 6; k++) { hears(e, 9); hears(e, 10); }
        e->setPowerState(0, e); e->setPowerState(1, e);
        oddCount = 0;
        for (Client *x : c) again(e, x);
        deliver(e);
        tries++;
        wrong += (registers[9] & ~0x30010000u) != (level | kOpen) || (registers[10] & ~0x30010000u) != (edge | kOpen) || registers[63] != kMaster;
        foreign += registers[20] != 0x0004a000;
        for (int pin = 0; pin < 184; pin++) foreign += pin != 9 && pin != 10 && pin != 20 && pin != 63 && registers[pin] != 0;
        deaf += !hears(e, 9) || !hears(e, 10);
    }
    printf("%d times 1 to 16 odd reads: %d with wrong settings, %d deaf, %d pins of others written\n", tries, wrong, deaf, foreign);
    ok(tries > 1000 && !wrong && !deaf && !foreign, "odd reads change nothing for good");

    // for good
    for (auto kind : {kinds[0], kinds[4]}) {
        AnathemaAMDGPIO *e = make(nub);
        firmware(); odd = kind; oddCount = 1 << 30; reads = 0;
        for (Client *x : c) { e->registerInterrupt(x, 0, nullptr, called, nullptr); most = std::max<long>(most, reads); reads = 0; }
        for (int k = 0; k < 50; k++) { again(e, c[k & 1]); e->handleInterrupt(nullptr, nullptr, 0); most = std::max<long>(most, reads); reads = 0; }
        const bool quiet = registers[9] == kOwn && registers[10] == kOwn && registers[20] == 0x0004a000 && registers[63] == kMaster;
        oddCount = 0; for (Client *x : c) again(e, x);
        ok(quiet && hears(e, 9) && hears(e, 10), kind == kinds[0] ? "all ones for long: nothing is written, and it works once the chip answers" : "nonsense for long: the same");
    }
    printf("at most %ld reads in a row\n", most);
    ok(most < 1500, "no long wait for a chip that never says anything sensible");
    // a pin without a client that calls: turned off, else left as it is; not while its value is in doubt
    firmware(); again(d, c[0]); registers[20] |= kOpen | AMDGPIO_CONF_INT_STS;
    const int n = deliver(d);
    ok(n == 1 && registers[20] == 0x0004a000 && hears(d, 9), "an interrupt of a pin without a client is turned off, the rest of that pin stays");
    printf("amdgpio driver: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
