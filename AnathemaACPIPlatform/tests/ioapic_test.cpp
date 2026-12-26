// AnathemaIOAPIC's real code against a made-up I/O APIC, on the host: run it with ioapic.sh, which cuts the class out of
// ../anacpi.h and its functions out of ../interrupts.cpp.
//   ioapic_test orders    every order of the steps of two or three CPUs, within a few switches. A store may stay in its
//                         CPU's store buffer, as on x86, until something there empties it
//   ioapic_test threads   the same code on real threads, for some seconds
//   ioapic_test storm     a line that stays up is braked, a burst of edges is not
// The part of IOInterruptController it stands on is written here in our own words, with the same steps in the same order;
// ioapic.sh takes Apple's published functions instead if XNU names a copy of that source.
// AMD: the same scenes with AnathemaAMDGPIO's real code and a pin's register of its own (../../AnathemaAMDGPIO/irq_test.sh).
#undef NDEBUG
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <ucontext.h>
#include <pthread.h>

typedef uint32_t UInt32;
typedef int IOReturn, IOInterruptVectorNumber;
typedef unsigned long IOInterruptState;
enum { kIOReturnSuccess = 0, kIOInterruptTypeEdge = 0, kIOInterruptTypeLevel = 1 };
#ifdef AMD
#include "amdgpio.h"
#define kAnIOAPICBase 0
#define PIC AnathemaAMDGPIO
#define OF "amdgpio"
enum { kMaxPins = 184 };
#define override
#else
#define kAnIOAPICBase 0x40
#define PIC AnathemaIOAPIC
#define OF "ioapic"
#endif
#define kAnIOAPICMaxPins 240
#define kAnIOAPICMaxGSI 0x30
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define APPLE_KEXT_OVERRIDE override
#define OSMemberFunctionCast(t, o, f) ((t)nullptr)
#define IONew(t, n) ((t *)calloc(n, sizeof(t)))
#define bzero(p, n) ((void)0)

// ---------------------------------------------------------------- the CPUs of `orders`

static bool gOrders;
struct Store { volatile void *at; uint64_t v; int size; };
struct CPU { std::vector<Store> buffer; bool interruptsOff; };
static CPU cpus[4];
struct Task { ucontext_t context; int cpu; bool interrupt, started, done, blocked; void (*body)(); char *stack; };
static Task tasks[4];
static int ntasks, current, budget;
static ucontext_t top;
static std::vector<int> script, width;     // which way was taken at each fork, and how many there were
static size_t step;
static const char *fault;
static bool gInterrupt;             // without orders and threads: this is one
static bool atInterrupt() { return gInterrupt || (gOrders && tasks[current].interrupt); }

static int fork(int ways) {
    if (ways < 2) return 0;
    if (step == script.size()) { script.push_back(0); width.push_back(ways); }
    width[step] = ways;
    return script[step++];
}
static void put(const Store &s) { memcpy((void *)s.at, &s.v, s.size); }
static void drain(int cpu) { for (auto &s : cpus[cpu].buffer) put(s); cpus[cpu].buffer.clear(); }
static bool mayRun(int t) {
    Task &k = tasks[t];
    if (k.done || k.blocked) return false;
    if (k.interrupt) return k.started || !cpus[k.cpu].interruptsOff;
    for (int i = 0; i < ntasks; i++) if (tasks[i].interrupt && tasks[i].cpu == k.cpu && tasks[i].started && !tasks[i].done) return false;
    return true;
}
// somebody else may go on here
static void pass(bool must = false) {
    if (!gOrders) return;
    int who[4], n = 0;
    if (!must && mayRun(current)) who[n++] = current;
    if (must || budget) for (int i = 0; i < ntasks; i++) if (i != current && mayRun(i)) who[n++] = i;
    if (!n) {
        if (must) { fault = "everybody waits for ever"; swapcontext(&tasks[current].context, &top); }
        return;
    }
    int next = who[fork(n)];
    if (next == current) return;
    if (!must) budget--;
    int from = current;
    current = next;
    if (!tasks[next].started) { tasks[next].started = true; if (tasks[next].interrupt) drain(tasks[next].cpu); }
    swapcontext(&tasks[from].context, &tasks[next].context);
}
static void changed() { for (int i = 0; i < ntasks; i++) tasks[i].blocked = false; }
// nothing new can be seen here before somebody else has done something
static void spin() {
    if (!gOrders) { std::this_thread::yield(); return; }
    if (!cpus[tasks[current].cpu].buffer.empty()) { drain(tasks[current].cpu); changed(); }
    tasks[current].blocked = true;
    pass(true);
}

/* a word of memory that others look at */
template <class T> struct V {
    volatile T value;
    operator T() const {
        if (!gOrders) return value;
        pass();
        auto &b = cpus[tasks[current].cpu].buffer;
        for (size_t i = b.size(); i--;) if (b[i].at == &value) { T v; memcpy(&v, &b[i].v, sizeof(T)); return v; }
        return value;
    }
    T operator=(T v) {
        if (!gOrders) return value = v;
        pass();
        auto &b = cpus[tasks[current].cpu].buffer;
        Store s = {&value, 0, sizeof(T)};
        memcpy(&s.v, &v, sizeof(T));
        if (!b.empty()) b.push_back(s);
        else if (budget && fork(2)) { budget--; b.push_back(s); }
        else { put(s); changed(); }
        return v;
    }
    T operator->() const { return (T)*this; }
};
static void FENCE() {
    if (gOrders) { pass(); drain(tasks[current].cpu); changed(); } else std::atomic_thread_fence(std::memory_order_seq_cst);
}

struct IOSimpleLock { std::atomic<bool> held; };
[[maybe_unused]] static IOSimpleLock *IOSimpleLockAlloc() { return new IOSimpleLock(); }
[[maybe_unused]] static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) {
    IOInterruptState was = 1;
    if (gOrders) {
        pass();
        was = !cpus[tasks[current].cpu].interruptsOff;
        cpus[tasks[current].cpu].interruptsOff = true;
        drain(tasks[current].cpu); changed();
    }
    while (l->held.exchange(true)) spin();
    return was;
}
[[maybe_unused]] static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, IOInterruptState was) {
    if (gOrders) { drain(tasks[current].cpu); changed(); }
    l->held.store(false);
    if (gOrders) { if (was) cpus[tasks[current].cpu].interruptsOff = false; pass(); }
}

// ---------------------------------------------------------------- the made-up I/O APIC: a register is chosen, then accessed

struct Hardware { std::atomic<uint32_t> select, entry[2 * kAnIOAPICMaxGSI]; } hw;
[[maybe_unused]] static uint32_t hwRead() {
    uint32_t r = hw.select;
    return r == 1 ? (kAnIOAPICMaxGSI - 1) << 16 : r >= 0x10 && r < 0x10 + 2 * kAnIOAPICMaxGSI ? hw.entry[r - 0x10].load() : 0;
}
#ifdef AMD
#define PIN_OPEN (AMDGPIO_CONF_INT_MASK | AMDGPIO_CONF_INT_EN)
static uint32_t pinRead(uint32_t off) { if (gOrders) { pass(); drain(tasks[current].cpu); changed(); } return hw.entry[off / 4]; }
static void pinWrite(uint32_t off, uint32_t v) { if (gOrders) { pass(); drain(tasks[current].cpu); changed(); } 
    // the status bit is cleared by writing a one, and only so
    uint32_t old = hw.entry[off / 4], now;
    do now = (v & ~AMDGPIO_CONF_INT_STS) | (old & ~v & AMDGPIO_CONF_INT_STS); while (!hw.entry[off / 4].compare_exchange_weak(old, now));
}
static bool masked(int pin) { return !(hw.entry[pin] & AMDGPIO_CONF_INT_MASK); }
#else
struct Regs {
    struct At {
        int i;
        void operator=(uint32_t v) {
            if (gOrders) { pass(); drain(tasks[current].cpu); changed(); }
            if (!i) hw.select = v;
            else { uint32_t r = hw.select; if (r >= 0x10 && r < 0x10 + 2 * kAnIOAPICMaxGSI) hw.entry[r - 0x10] = v; }
        }
        operator uint32_t() { if (gOrders) { pass(); drain(tasks[current].cpu); changed(); } return i ? hwRead() : hw.select.load(); }
    };
    At operator[](int i) { return {i}; }
};
static bool masked(int gsi) { return hw.entry[2 * gsi] >> 16 & 1; }
#endif

// ---------------------------------------------------------------- as much of IOKit as the code asks for

struct OSData { IOInterruptVectorNumber n; const void *getBytesNoCopy() const { return &n; } };
struct IOInterruptSource { OSData *vectorData; };
static std::atomic<bool> sent{false};       // the code asked for client 0's interrupt again: it arrives like any other
struct IOPlatformExpert {
    bool atInterruptLevel() { return atInterrupt(); }
    void send() { if (gOrders) { pass(); drain(tasks[current].cpu); changed(); } sent = true; }
} gPlatform;
struct IOService {
    virtual ~IOService() {}
    IOPlatformExpert *getPlatform() { return &gPlatform; }
    IOService *getProvider() { return this; }
    IOReturn causeInterrupt(int) { gPlatform.send(); return kIOReturnSuccess; }
    IOInterruptSource *_interruptSources = nullptr;
};
struct OSSymbol;
typedef void (*IOInterruptHandler)(void *target, void *refCon, IOService *nub, int source);
typedef IOInterruptHandler IOInterruptAction;
struct IOLock;
struct IOInterruptVector {
    V<char> interruptActive, interruptDisabledSoft, interruptDisabledHard, interruptRegistered;
    V<IOService *> nub;
    V<int> source;
    V<void *> target;
    V<IOInterruptHandler> handler;
    V<void *> refCon;
};
struct IOMemoryMap;
[[maybe_unused]] static void IOLockLock(int) {}
[[maybe_unused]] static void IOLockUnlock(int) {}
[[maybe_unused]] static void OSSynchronizeIO() {}

class IOInterruptController : public IOService {
public:
    IOInterruptVector *vectors;
    virtual int getVectorType(IOInterruptVectorNumber, IOInterruptVector *) = 0;
    virtual bool vectorCanBeShared(IOInterruptVectorNumber, IOInterruptVector *) = 0;
    virtual void initVector(IOInterruptVectorNumber, IOInterruptVector *) = 0;
    virtual void disableVectorHard(IOInterruptVectorNumber, IOInterruptVector *) = 0;
    virtual void enableVector(IOInterruptVectorNumber, IOInterruptVector *) = 0;
    virtual void causeVector(IOInterruptVectorNumber, IOInterruptVector *) {}
    virtual IOReturn handleInterrupt(void *, IOService *, int) = 0;
    virtual IOInterruptAction getInterruptHandlerAddress() = 0;
    virtual IOReturn unregisterInterrupt(IOService *nub, int source);
    virtual IOReturn enableInterrupt(IOService *nub, int source);
    virtual IOReturn disableInterrupt(IOService *nub, int source);
    void registerInterrupt(IOService *nub, int source, void *target, IOInterruptHandler handler, void *refCon) {
        int n = nub->_interruptSources[source].vectorData->n;
        IOInterruptVector *v = &vectors[n];
        v->handler = handler; v->nub = nub; v->source = source; v->target = target; v->refCon = refCon;
        initVector(n, v);
        v->interruptDisabledHard = 1; v->interruptDisabledSoft = 1; v->interruptRegistered = 1;
        FENCE();                // the vector's IOLock is given back
    }
};
#ifdef XNU
#define interruptLock source * 0        /* one client registers and unregisters at a time here */
#include "xnu.inc"
#undef interruptLock
#else
IOReturn IOInterruptController::enableInterrupt(IOService *nub, int source) {
    int n = nub->_interruptSources[source].vectorData->n;
    IOInterruptVector *v = &vectors[n];
    if (!v->interruptDisabledSoft) return kIOReturnSuccess;
    v->interruptDisabledSoft = 0;
    if (!getPlatform()->atInterruptLevel()) while (v->interruptActive) spin();
    if (v->interruptDisabledHard) { v->interruptDisabledHard = 0; enableVector(n, v); }
    return kIOReturnSuccess;
}
IOReturn IOInterruptController::disableInterrupt(IOService *nub, int source) {
    IOInterruptVector *v = &vectors[nub->_interruptSources[source].vectorData->n];
    v->interruptDisabledSoft = 1;
    if (!getPlatform()->atInterruptLevel()) while (v->interruptActive) spin();
    return kIOReturnSuccess;
}
IOReturn IOInterruptController::unregisterInterrupt(IOService *nub, int source) {
    int n = nub->_interruptSources[source].vectorData->n;
    IOInterruptVector *v = &vectors[n];
    if (!v->interruptRegistered) return kIOReturnSuccess;
    disableInterrupt(nub, source);
    disableVectorHard(n, v);
    v->interruptActive = 0; v->interruptDisabledSoft = 0; v->interruptDisabledHard = 0; v->interruptRegistered = 0;
    v->nub = nullptr; v->source = 0; v->handler = nullptr; v->target = nullptr; v->refCon = nullptr;
    FENCE();
    return kIOReturnSuccess;
}
#endif

[[maybe_unused]] static void sendInterrupt(uint32_t, uint32_t vector) { if (vector == kAnIOAPICBase + 4u) gPlatform.send(); }     // client 0's
// what the pauses need: a clock that stands until told, and one call
static uint64_t gNow; static bool gAgain; static uint32_t gPause;
typedef void *thread_call_param_t;
struct ThreadCall; typedef ThreadCall *thread_call_t;
enum { kMillisecondScale = 1000000 };
[[maybe_unused]] static uint64_t mach_absolute_time() { return gNow; }
[[maybe_unused]] static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *out) { gPause = n; *out = gNow + (uint64_t)n * scale; }
[[maybe_unused]] static void thread_call_enter_delayed(thread_call_t, uint64_t) { gAgain = true; }
[[maybe_unused]] static int gLines;
#define IOLog(...) ((void)gLines++)

#include "ioapic.inc"           // the code under test

// ---------------------------------------------------------------- the clients

struct Client : IOService {
    OSData data; IOInterruptSource one;
    std::atomic<int> state{0};          // 1: may be called, 2: disabled, and disableInterrupt is back
    std::atomic<int> calls{0}, late{0};
    bool disables = false;              // from its handler, as a level interrupt's does
    int strikes = 0;                    // so many edges more come while its handler runs
    void make(int gsi) { data.n = gsi; one.vectorData = &data; _interruptSources = &one; }
};
static PIC *pic;
static Client client[4];
static void called(void *target, void *refCon, IOService *nub, int) {
    Client *c = (Client *)target;
    if (!c || refCon != c || nub != c) { fault = "a handler was called with half of a client"; return; }
    c->calls++;
    if (c->state == 2) { c->late++; fault = "a handler ran after disableInterrupt was back"; }
    if (c->disables) pic->disableInterrupt(c, 0);
#ifdef AMD
    if (c->strikes) { c->strikes--; hw.entry[c->data.n] |= AMDGPIO_CONF_INT_STS; }
#endif
}
static void reg(Client &c) { pic->registerInterrupt(&c, 0, &c, called, &c); }
static void enable(Client &c) { c.state = 1; pic->enableInterrupt(&c, 0); }
static void disable(Client &c) { pic->disableInterrupt(&c, 0); c.state = 2; pass(); }
static void interrupt(int i) {
#ifdef AMD
    hw.entry[client[i].data.n] |= AMDGPIO_CONF_INT_STS;
    pic->amdgpio_pin_intr(client[i].data.n);
#else
    pic->handleInterrupt(nullptr, nullptr, kAnIOAPICBase + client[i].data.n);
#endif
}
// the interrupt the code sent itself, if it did
template <class P> auto missed(P *p, int) -> decltype(p->amdgpio_missed(), void()) { p->amdgpio_missed(); }
template <class P> void missed(P *, long) {}
static void again() {
    if (!sent.exchange(false)) return;
#ifdef AMD
    missed(pic, 0);
#else
    pic->handleInterrupt(nullptr, nullptr, kAnIOAPICBase + client[0].data.n);
#endif
}
// what the driver has learned of its pins, if it keeps that
template <class P> auto forget(P *p, int) -> decltype(p->sc_known[0], void()) { p->sc_eoi = 0; for (auto &k : p->sc_known) k = false; for (auto &c : p->sc_pin_cfg) c = 0; }
template <class P> void forget(P *, long) {}
template <class P> auto keep(P *p, int) -> decltype(p->amdgpio_save(), void()) { p->amdgpio_save(); }
template <class P> void keep(P *, long) {}
static void level(int i, bool yes) {
#ifdef AMD
    pic->sc_flags[client[i].data.n] = yes ? LR_GPIO_LEVEL : LR_GPIO_EDGE;
#else
    pic->flags[client[i].data.n] = yes ? 3 : 0;
#endif
}
static void fresh() {
    fault = nullptr; sent = false;
    for (auto &c : cpus) { c.buffer.clear(); c.interruptsOff = false; }
#ifdef AMD
    if (!pic) {
        pic = new PIC();
        pic->sc_npins = kAnIOAPICMaxGSI; pic->sc_lock = IOSimpleLockAlloc();
        pic->sc_regs = {PIC::read4_cb, PIC::write4_cb, pic};
        pic->vectors = (IOInterruptVector *)calloc(kAnIOAPICMaxGSI, sizeof(IOInterruptVector));
    }
    pic->sc_lock->held = false;
    forget(pic, 0);
    memset((void *)pic->vectors, 0, kAnIOAPICMaxGSI * sizeof(IOInterruptVector));
    for (int i = 0; i < kAnIOAPICMaxGSI; i++) hw.entry[i] = 0;
#else
    if (!pic) {
        pic = (AnathemaIOAPIC *)new AnathemaIOAPIC();
        pic->nchips = 1; pic->count = kAnIOAPICMaxGSI; pic->chips[0].pins = kAnIOAPICMaxGSI; pic->chips[0].gsiBase = 0;
        pic->vectors = (IOInterruptVector *)calloc(kAnIOAPICMaxGSI, sizeof(IOInterruptVector));
        LOCK_IT(pic);
    }
    UNLOCK_IT(pic);
    memset((void *)pic->vectors, 0, kAnIOAPICMaxGSI * sizeof(IOInterruptVector));
    for (int i = 0; i < kAnIOAPICMaxGSI; i++) { hw.entry[2 * i] = 0x10000; hw.entry[2 * i + 1] = 0; pic->flags[i] = 0; }
#endif
    for (int i = 0; i < 4; i++) { client[i].make(4 + 5 * i); client[i].state = 0; client[i].disables = false; client[i].calls = 0; }
}
// what has to hold once everybody is done
static const char *settled(int n) {
    static char text[160];
    for (int i = 0; i < n; i++) {
        int gsi = client[i].data.n;
        IOInterruptVector &v = pic->vectors[gsi];
        if (v.interruptRegistered && !v.interruptDisabledSoft && masked(gsi)) {
            snprintf(text, sizeof(text), "a pin stays masked for ever: enabled, hard mark %d", (int)v.interruptDisabledHard); return text; }
        if (v.interruptRegistered && !v.interruptDisabledSoft && v.interruptDisabledHard) return "a pin is open and marked as masked";
        if (!v.interruptRegistered && !masked(gsi)) return "a pin nobody has is open";
#ifndef AMD
        uint32_t low = hw.entry[2 * gsi];
        if ((int)(low & 0xff) != kAnIOAPICBase + gsi) {
            snprintf(text, sizeof(text), "a pin has another one's vector: %u instead of %d", low & 0xff, kAnIOAPICBase + gsi); return text; }
#endif
    }
    return nullptr;
}

// ---------------------------------------------------------------- orders

static void h0() { interrupt(0); }
[[maybe_unused]] static void h0twice() { h0(); if (!masked(client[0].data.n)) h0(); }
static void enable0() { enable(client[0]); }
static void enable1() { enable(client[1]); }
static void disable0() { disable(client[0]); }
static void toggle0() { disable(client[0]); enable(client[0]); }
static void leave0() { pic->unregisterInterrupt(&client[0], 0); client[0].state = 2; pass(); }
static void change0() { leave0(); client[0].state = 0; reg(client[0]); enable(client[0]); }
// registerInterrupt of a second client: the pin goes over to a controller that serves both (client 1 stands for it)
[[maybe_unused]] static void share0() {
    int n = client[0].data.n;
    IOInterruptVector *v = &pic->vectors[n];
    pic->disableVectorHard(n, v);
    v->interruptDisabledHard = 0;
    Client &c = client[1];
    c.make(n); c.state = 1;
    v->handler = called; v->nub = &c; v->source = 0; v->target = &c; v->refCon = &c;
    bool was = v->interruptDisabledSoft;
    v->interruptDisabledSoft = 1; v->interruptDisabledHard = 1; v->interruptRegistered = 1;
    if (!was) pic->enableInterrupt(&c, 0);
}
static void h0again() { h0(); again(); }
static void enableToggle0() { enable0(); toggle0(); }
static void enableLeave0() { enable0(); leave0(); }
static void come1() { reg(client[1]); enable(client[1]); }
static void leave1() { pic->unregisterInterrupt(&client[1], 0); }
#ifdef AMD
// its setPowerState: the other CPUs still run at the first half and run again at the second
static void save() { keep(pic, 0); }
static void wake() { for (int i = 0; i < kAnIOAPICMaxGSI; i++) hw.entry[i] = 0; pic->amdgpio_restore(); }
static void nap() { save(); wake(); }
static void saveEnableWake0() { save(); enable0(); wake(); }
static void saveWakeEnable0() { save(); for (int i = 0; i < kAnIOAPICMaxGSI; i++) hw.entry[i] = 0; enable0(); pic->amdgpio_restore(); }
#else
static void nap() {             // sleepMachine: the boot CPU with its interrupts off, and what S3 does to the I/O APIC
    bool was = cpus[tasks[current].cpu].interruptsOff;
    cpus[tasks[current].cpu].interruptsOff = true;
    pic->save();
    for (int i = 0; i < kAnIOAPICMaxGSI; i++) { hw.entry[2 * i] = 0x10000; hw.entry[2 * i + 1] = 0; }
    pic->restore();
    cpus[tasks[current].cpu].interruptsOff = was;
}
#endif
static void toggleNapToggle0() { toggle0(); nap(); toggle0(); }

struct Player { int cpu; bool interrupt; void (*body)(); };
struct Scene { const char *name; int clients, level; bool on, disables; int switches; std::vector<Player> players; bool calls = false, edge = false; };
static void run1() {
    tasks[current].body();
    drain(tasks[current].cpu); changed();
    tasks[current].done = true;
    int left = 0;
    for (int i = 0; i < ntasks; i++) left += !tasks[i].done;
    if (left) pass(true);
    setcontext(&top);
}
static long play(const Scene &s, const char **why) {
    long n = 0;
    script.clear(); width.clear();
    for (;;) {
        gOrders = false;
        fresh();
        for (int i = 0; i < s.clients; i++) {
            level(i, s.level);
            reg(client[i]);
            if (i) continue;            // the second one is new: masked, and about to be enabled
            enable(client[i]);
            if (!s.on) { disable(client[i]); client[i].state = 0; }     // the soft mark only: the pin is still open
            client[i].disables = s.disables;
        }
        ntasks = (int)s.players.size(); step = 0; budget = s.switches;
        for (int i = 0; i < ntasks; i++) {
            Task &t = tasks[i];
            if (!t.stack) t.stack = (char *)malloc(65536);
            t.cpu = s.players[i].cpu; t.interrupt = s.players[i].interrupt; t.body = s.players[i].body;
            t.started = t.done = t.blocked = false;
            getcontext(&t.context);
            t.context.uc_stack.ss_sp = t.stack; t.context.uc_stack.ss_size = 65536; t.context.uc_link = &top;
            makecontext(&t.context, run1, 0);
        }
        gOrders = true;
        // anybody may be the first
        current = fork(ntasks);
        tasks[current].started = true;
        swapcontext(&top, &tasks[current].context);
        gOrders = false;
        n++;
        if (!fault && !s.calls) fault = settled(s.clients);
        if (!fault && s.edge) {         // it came, and the pin is enabled now: its client has to hear of it
            again();
            if (!pic->vectors[client[0].data.n].interruptDisabledSoft && !client[0].calls) fault = "an edge is lost";
            if (!fault) fault = settled(s.clients);
        }
        if (fault) { *why = fault; return n; }
        while (!script.empty() && script.back() + 1 == width[script.size() - 1]) { script.pop_back(); width.pop_back(); }
        if (script.empty()) return n;
        script.back()++;
    }
}
static int orders() {
    const Scene scenes[] = {
        {"an interrupt of a disabled pin, while another CPU enables it", 1, 0, false, false, 4, {{0, true, h0}, {1, false, enable0}}, false, true},
        {"the same, enabled at interrupt level", 1, 0, false, false, 4, {{0, true, h0}, {1, true, enable0}}, false, true},
        {"the same on the CPU that enables it", 1, 0, false, false, 4, {{0, true, h0}, {0, false, enable0}}, false, true},
        {"a level interrupt whose handler disables it, while another CPU enables it", 1, 1, true, true, 4, {{0, true, h0}, {1, false, enable0}}},
        {"two pins, one masked by its interrupt, one enabled elsewhere", 2, 1, false, false, 4, {{0, true, h0}, {1, false, enable1}}},
        {"two pins on one CPU: the interrupt of one comes while the other is enabled", 2, 0, false, false, 4, {{0, true, h0}, {0, false, enable1}}},
        {"an edge while another CPU disables and enables the pin", 1, 0, true, false, 4, {{0, true, h0}, {1, false, toggle0}}, false, true},
        {"an edge of a disabled pin, enabled, and disabled and enabled as it comes again", 1, 0, false, false, 3, {{0, true, h0again}, {1, false, enableToggle0}}, false, true},
        {"an edge of a disabled pin, whose client enables it and leaves", 1, 0, false, false, 4, {{0, true, h0again}, {1, false, enableLeave0}}},
        {"an interrupt while another CPU disables the pin", 1, 0, true, false, 4, {{0, true, h0}, {1, false, disable0}}},
        {"an interrupt while another CPU disables and enables the pin", 1, 1, true, false, 4, {{0, true, h0}, {1, false, toggle0}}},
        {"an interrupt while its client leaves", 1, 0, true, false, 4, {{0, true, h0}, {1, false, leave0}}},
        {"an interrupt while its client leaves and comes back", 1, 0, true, false, 3, {{0, true, h0}, {1, false, change0}}},
        {"two pins, one masked by its interrupt, the other's client comes elsewhere", 2, 1, false, false, 3, {{0, true, h0}, {1, false, come1}}},
        {"two pins, one masked by its interrupt, the other's client leaves elsewhere", 2, 1, false, false, 3, {{0, true, h0}, {1, false, leave1}}},
#ifdef AMD
        {"a pin its interrupt masked is enabled between the save and the sleep", 1, 1, false, false, 3, {{0, true, h0}, {1, false, saveEnableWake0}}},
        {"a pin its interrupt masked is enabled after the sleep, before the controller is back", 1, 1, false, false, 3, {{0, true, h0}, {1, false, saveWakeEnable0}}},
#else
        {"an interrupt while a second client comes to the pin", 1, 1, true, false, 4, {{0, true, h0}, {1, false, share0}}},
        // only what is called: whether the pin ends open is up to registerInterrupt, which has no lock against the first client
        {"the same, and the first one enables it meanwhile", 1, 1, false, false, 3, {{0, true, h0twice}, {1, false, share0}, {2, false, enable0}}, true},
#endif
        {"disabled and enabled, a sleep, and again", 1, 1, true, false, 3, {{0, true, h0}, {0, false, toggleNapToggle0}}},
    };
    int bad = 0;
    for (auto &s : scenes) {
        const char *why = nullptr;
        long n = play(s, &why);
        printf("%-80s %8ld orders  %s\n", s.name, n, why ? why : "ok");
        fflush(stdout);
        bad += why != nullptr;
    }
    return bad;
}

// ---------------------------------------------------------------- storm: a line that stays up

#ifndef AMD
static int stuck(long most, uint64_t apart = 1000) {     // interrupts until the pin is masked
    long n = 0;
    while (!masked(client[0].data.n) && n < most) { gNow += apart; h0(); n++; }
    return (int)n;
}
static int storm() {
    int bad = 0;
    auto ok = [&](bool yes, const char *what) { printf("%-80s %s\n", what, yes ? "ok" : "FAILED"); bad += !yes; };
    fresh(); gNow = 1000000000000;
    level(0, true); reg(client[0]); enable(client[0]);
    pic->again = (thread_call_t)1;
    int first = stuck(100000), gsi = client[0].data.n;
    ok(masked(gsi) && gAgain, "a level interrupt that comes back at once for ever is given a pause");
    disable(client[0]); enable(client[0]);
    ok(masked(gsi), "which its driver does not end");
    uint32_t longest = 0; int most = 0;
    for (int i = 0; i < 10 && gAgain; i++) {
        gAgain = false; gNow += gPause * 1000000ull;
        AnathemaIOAPIC::reopen(pic, nullptr);
        if (masked(gsi)) most = 1 << 30;
        int n = stuck(100000); if (n > most) most = n;
        if (gPause > longest) longest = gPause;
    }
    ok(first <= 20001 && most <= 1002, "after it the line is tried again, and off again sooner");
    ok(longest == 100, "for a tenth of a second at most, others may be on that line");
    ok(gLines == 1, "one line in the log");
    if (!masked(gsi)) stuck(100000);
    disable(client[0]); pic->vectors[gsi].interruptDisabledHard = 1; pic->lockedRoute(gsi, true); pic->reopen(pic, nullptr);
    ok(masked(gsi), "a pin that is closed meanwhile stays closed");
    fresh(); memset(pic->storms, 0, sizeof(pic->storms)); level(0, true); reg(client[0]); enable(client[0]);
    ok(stuck(300000, 25000) == 300000, "a busy device, 40000 a second, is left alone");
    long burst = 0; for (int i = 0; i < 300 && !masked(gsi); i++) { stuck(900); gNow += 100000; burst++; }
    ok(burst == 300, "and so is one that comes in bursts");
    fresh(); level(0, false); reg(client[0]); enable(client[0]);
    ok(stuck(100000) == 100000, "an edge is not taken away: it would not come again");
    // The brake beside the edges that are sent again. Client 0: a touchpad's pin. Client 1: the line of a device that died.
    auto quiet = [&] { fresh(); memset(pic->storms, 0, sizeof(pic->storms)); memset((void *)pic->hushed, 0, sizeof(pic->hushed)); gAgain = false; };
    auto dead = [&](long most) { long n = 0; while (!masked(client[1].data.n) && n < most) { gNow += 1000; interrupt(1); n++; } return n; };
    quiet(); level(0, false); level(1, true); reg(client[0]); enable(client[0]); come1();
    long lost = 0;
    for (int i = 0; i < 100000; i++) {      // each comes while the pin is disabled, and at once, as in a guest that gets no turn
        int had = client[0].calls;
        gNow += 1000; disable(client[0]); h0(); enable(client[0]); again();
        lost += client[0].calls != had + 1 || masked(gsi);
    }
    ok(!lost && !gAgain, "100000 edges at once, each sent again: all are heard and nothing is braked");
    ok(dead(100000) <= 20001 && masked(client[1].data.n) && !masked(gsi), "the dead line beside it is braked, the touchpad's is not");
    int had = client[0].calls;
    disable(client[0]); h0(); enable(client[0]); again();
    ok(client[0].calls == had + 1 && masked(client[1].data.n), "an edge is sent again in the other line's pause too, and does not end it");
    pic->reopen(pic, nullptr);
    ok(dead(100000) <= 1001 && masked(client[1].data.n), "the dead line is braked again after it");
    // A touchpad behind a GPIO controller, whose own line is a level one: its edges, and what the controller sends itself
    quiet(); level(0, true); reg(client[0]); enable(client[0]);
    long rounds = 0;
    for (; rounds < 3000 && !gAgain; rounds++) {    // 300 reports held up and then at once, one more sent for each
        for (int i = 0; i < 300; i++) { gNow += 1000; h0(); gNow += 1000; pic->causeVector(gsi, nullptr); again(); }
        gNow += 300000;
    }
    ok(rounds == 3000 && client[0].calls == 3000 * 600, "a GPIO controller's level line: 900000 reports in clumps of 300 are not braked");
    ok(stuck(100000) <= 20001 && masked(gsi) && gAgain, "and the same line is when it stays up");
    had = client[0].calls; pic->causeVector(gsi, nullptr); again();
    ok(client[0].calls == had + 1, "in its pause the controller still gets what it sends itself");
    return bad;
}
#endif

// ---------------------------------------------------------------- threads: one takes the interrupts, the others are drivers

static int threads(int seconds, int drivers) {
    fresh();
    for (int i = 0; i < drivers; i++) { level(i, true); reg(client[i]); enable(client[i]); }
    std::atomic<bool> stop{false};
    std::atomic<int> round{0}, ready{0};
    long lost = 0, rounds = 0, wrong = 0;
    std::thread cpu0([&] {
        unsigned x = 1;
        while (!stop) {
            for (int i = 0; i < drivers; i++) {
                x = x * 1103515245 + 12345;
                if (masked(client[i].data.n)) continue;
                for (volatile unsigned k = 0; k < (x >> 16) % 60; k++) {}      // on its way
                interrupt(i);
            }
        }
    });
    std::vector<std::thread> t;
    for (int i = 0; i < drivers; i++) t.emplace_back([&, i] {
        unsigned x = 7 + i;
        for (int seen = 0; !stop;) {
            for (int k = 0; k < 50; k++) {
                disable(client[i]);
                x = x * 1103515245 + 12345;
                for (volatile unsigned j = 0; j < (x >> 16) % 80; j++) {}
                enable(client[i]);
            }
            ready++;
            while (round == seen && !stop) std::this_thread::yield();
            seen = round;
        }
    });
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end) {
        while (ready < drivers) std::this_thread::yield();
        // every driver has enabled its pin; an interrupt still at work gets its time
        for (int i = 0; i < drivers; i++) {
            const int gsi = client[i].data.n;
            bool stays = true;
            for (int k = 0; k < 2000 && stays; k++) { stays = masked(gsi); if (stays) std::this_thread::yield(); }
#ifdef AMD
            if (stays) { lost++; pic->vectors[gsi].interruptDisabledHard = 0; hw.entry[gsi] |= PIN_OPEN; }
#else
            if (stays) { lost++; pic->vectors[gsi].interruptDisabledHard = 0; hw.entry[2 * gsi] = (kAnIOAPICBase + gsi) | 0xa000; }
            if ((int)(hw.entry[2 * gsi] & 0xff) != kAnIOAPICBase + gsi) { wrong++; hw.entry[2 * gsi] = (kAnIOAPICBase + gsi) | 0xa000; }
#endif
        }
        rounds++;
        ready = 0;
        round++;
    }
    stop = true;
    for (auto &i : t) i.join();
    cpu0.join();
    long calls = 0, late = 0;
    for (int i = 0; i < drivers; i++) { calls += client[i].calls; late += client[i].late; client[i].calls = client[i].late = 0; }
    printf("%d driver%s: %ld times disabled and enabled, %ld interrupts; %ld pins left masked, %ld with a wrong vector, %ld calls after disableInterrupt\n",
           drivers, drivers == 1 ? "" : "s", rounds * 50 * drivers, calls, lost, wrong, late);
    assert(calls > 1000 && rounds > 10);        // or nothing was tried
    return lost || wrong || late;
}

#ifdef AMD
// an edge pin whose device speaks again while the handler runs, or while the pin is masked
static int edges() {
    int bad = 0;
    auto check = [&](bool ok, const char *what) { printf("%-80s %s\n", what, ok ? "ok" : "FAILED"); bad += !ok; };
    Client &c = client[0];
    auto line = [&] { gInterrupt = true; for (int k = 0; k < 8 && !masked(c.data.n) && hw.entry[c.data.n] & AMDGPIO_CONF_INT_STS; k++) pic->amdgpio_pin_intr(c.data.n); gInterrupt = false; };
    auto strike = [&] { gInterrupt = true; interrupt(0); gInterrupt = false; };
    auto begin = [&](bool isLevel) { fresh(); level(0, isLevel); reg(c); enable(c); c.strikes = 0; };
    begin(false); strike(); line();
    check(c.calls == 1, "one edge, one call");
    begin(false); c.strikes = 2; strike(); line();
    check(c.calls == 3 && !(hw.entry[c.data.n] & AMDGPIO_CONF_INT_STS), "edges that come while the handler runs are handed on");
    begin(false); c.disables = true; c.strikes = 1; strike(); line();
    c.disables = false; enable(c); again(); line();
    check(c.calls == 2, "the same, and the handler had disabled the pin");
    begin(false); disable(c); strike();             // masks it
    hw.entry[c.data.n] |= AMDGPIO_CONF_INT_STS;         // and once more
    enable(c); again(); line();
    check(c.calls >= 1 && !masked(c.data.n) && !(hw.entry[c.data.n] & AMDGPIO_CONF_INT_STS), "an edge on a masked pin is handed on when it is enabled");
    begin(false); pic->disableVectorHard(c.data.n, nullptr); hw.entry[c.data.n] |= AMDGPIO_CONF_INT_STS;
    pic->enableVector(c.data.n, nullptr); line();
    check(c.calls == 1, "the same through IOKit's own masking");
    begin(false); pic->unregisterInterrupt(&c, 0); hw.entry[c.data.n] |= AMDGPIO_CONF_INT_STS; reg(c); enable(c); line();
    check(!c.calls, "a new client hears nothing of an edge before its time");
    begin(true); c.disables = true; strike(); c.disables = false; hw.entry[c.data.n] &= ~AMDGPIO_CONF_INT_STS; enable(c); line();
    check(c.calls == 1, "a level pin: one call, none after its line is quiet");
    begin(true); c.disables = true; strike();
    hw.entry[c.data.n] |= AMDGPIO_CONF_INT_STS;         // latched before the device was read
    c.disables = false; enable(c); line();
    check(c.calls == 1, "a level pin: what it latched before the device was read is not told again");
    return bad;
}
#endif

int main(int argc, char **argv) {
    std::string how = argc > 1 ? argv[1] : "orders";
#ifndef AMD
    if (how == "storm") { int bad = storm(); printf("%s storm: %s\n", OF, bad ? "FAILED" : "ok"); return bad != 0; }
#endif
    int bad = how == "threads" ? threads(argc > 2 ? atoi(argv[2]) : 3, 1) + threads(argc > 2 ? atoi(argv[2]) : 3, 2) : orders();
#ifdef AMD
    if (how == "orders") bad += edges();
#endif
    printf("%s %s: %s\n", OF, how.c_str(), bad ? "FAILED" : "ok");
    return bad != 0;
}
