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
static int controllers;
struct Platform { int registerInterruptController(OSSymbol *, IOService *) { if (refused()) return 1; controllers++; return 0; } } platform;
struct Nub : IOACPIPlatformDevice {
    uint32_t uid = 0;
    int evaluateInteger(const char *, UInt32 *v) { *v = uid; return refused(); }
    Map *mapDeviceMemoryWithIndex(int, int) { return refused() ? nullptr : new Map; }
    uint64_t getRegistryEntryID() { return 7; }
    int registerInterrupt(int, void *, IOInterruptAction, void *) {       // the kernel takes one handler for a source
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return lineTaken++ ? 9 : 0;
    }
    void enableInterrupt(int) {}
    int sentFor = 0;
    void causeInterrupt(int) { sentFor++; }
};
struct Client : Nub { OSArray *specs; };
static OSObject *specsOf(IOService *s) { return static_cast<Client *>(s)->specs; }
struct IOInterruptController : IOService {
    IOInterruptVector *vectors;
    Nub *getProvider() { return static_cast<Nub *>(under); }
    Platform *getPlatform() { return &platform; }
    virtual bool terminate(IOOptionBits = 0) { return true; }
    virtual IOReturn registerInterrupt(IOService *, int, void *, IOInterruptHandler, void *) { return 0; }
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
    IOReturn r[2]; Client *c[2];
    for (unsigned i = 0; i < 2; i++) {
        const uint32_t w[2] = {9 + i, 0};
        const OSObject *o = OSData::withBytes(w, 8);
        c[i] = new Client; c[i]->specs = OSArray::withObjects(&o, 1);
    }
    std::thread a([&] { r[0] = d->registerInterrupt(c[0], 0, nullptr, called, nullptr); }), b([&] { r[1] = d->registerInterrupt(c[1], 0, nullptr, called, nullptr); });
    a.join(); b.join();
    ok(!r[0] && !r[1] && lineTaken == 1, "two clients at the same moment both get their pin");
    IOInterruptVector &v = d->vectors[9]; v.handler = called; v.interruptRegistered = 1;
    for (auto &x : registers) x = 0xffffffff;
    d->handleInterrupt(nullptr, nullptr, 0);
    ok(!calls, "a chip that reads as all ones calls nobody");
    d->sc_missed[9] = true; d->sc_flags[9] = LR_GPIO_EDGE;     // an edge that was to be handed on, and then it dies
    d->handleInterrupt(nullptr, nullptr, 0);
    ok(!calls && registers[9] == 0xffffffff && d->sc_missed[9], "nor for an edge that came before it died");
    registers[9] = 0x1900; registers[AMDGPIO_IRQ_STS / 4] = registers[AMDGPIO_IRQ_STS / 4 + 1] = 0;
    d->handleInterrupt(nullptr, nullptr, 0);
    ok(calls == 1 && !d->sc_missed[9], "which is handed on once it answers again");
    calls = 0; for (auto &x : registers) x = 0xffffffff;
    d->setPowerState(0, d); registers[9] = 0x0004e000; d->setPowerState(1, d);
    ok(registers[9] == 0x0004e000, "nor is that written back into it after a sleep");
    registers[9] = 0x1900; d->setPowerState(0, d); registers[9] = 0; d->setPowerState(1, d);
    ok(registers[9] == 0x1900, "while a pin that was well comes back");
    registers[9] = 0x1900 | AMDGPIO_CONF_INT_STS; registers[AMDGPIO_IRQ_STS / 4] = 1 << 2; registers[AMDGPIO_IRQ_STS / 4 + 1] = 0;
    d->handleInterrupt(nullptr, nullptr, 0);
    ok(calls == 1, "and its client is called");
    // an end of interrupt that never arrives: the controller is silent for every pin from then on
    IOInterruptSource wire; const uint64_t nine = 9; wire.vectorData = OSData::withBytes(&nine, 8); c[0]->_interruptSources = &wire;
    uint32_t &master = registers[AMDGPIO_IRQ_MASTER / 4];
    for (uint32_t trigger : {LR_GPIO_LEVEL, LR_GPIO_EDGE}) {
        d->sc_flags[9] = trigger; registers[9] = 0x1900; v.interruptDisabledSoft = v.interruptDisabledHard = 0;
        master = 0x8000; d->handleInterrupt(nullptr, nullptr, 0);
        bool said = master == (0x8000 | AMDGPIO_IRQ_MASTER_EOI);
        master = 0x8000;                                        // lost
        d->disableInterrupt(c[0], 0); d->enableInterrupt(c[0], 0);
        ok(said && master == (0x8000 | AMDGPIO_IRQ_MASTER_EOI), "a client that tries its pin again makes up for a lost end of interrupt");
    }
    master = 0x8000; d->setPowerState(0, d); d->setPowerState(1, d);
    ok(master == (0x8000 | AMDGPIO_IRQ_MASTER_EOI), "and so does a wake");
    master = 0xffffffff; d->disableInterrupt(c[0], 0); d->enableInterrupt(c[0], 0); d->handleInterrupt(nullptr, nullptr, 0);
    ok(master == 0xffffffff, "none is written into a chip that does not answer");
    printf("amdgpio driver: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
