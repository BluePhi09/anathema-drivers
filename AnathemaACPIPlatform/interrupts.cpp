// CPUs, the CPU interrupt controller and the I/O APIC. Copyright Anathema.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include "anacpi.h"

extern "C" void kprintf(const char *, ...);

OSDefineMetaClassAndStructors(AnathemaCPUInterruptController, IOCPUInterruptController);

IOReturn AnathemaCPUInterruptController::handleInterrupt(void *, IOService *, int source) {
    // source is the IDT vector; device controllers own ranges of it.
    if (table && source >= 0 && source < kAnVectors && table[source])
        table[source]->handleInterrupt(NULL, NULL, source);
    lapic_end_of_interrupt();
    return kIOReturnSuccess;
}

OSDefineMetaClassAndStructors(AnathemaCPU, IOCPU);

bool AnathemaCPU::bringUp(AnathemaCPUInterruptController *ic, UInt32 lapicId, UInt32 cpuIndex) {
    controller = ic; lapic = lapicId; index = cpuIndex;
    setCPUState(kAnCPUStateUninitalized);
    setCPUNumber(index);
    kern_return_t kr = ml_processor_register(this, lapic, &machProcessor, index == 0, TRUE);
    setProperty("processor-number", index, 32);
    if (kr != KERN_SUCCESS) {
        kprintf("AnathemaCPU: register lapic %u failed 0x%x\n", lapic, kr);
        controller->enableCPUInterrupt(this);   // so the controller's CPU count still completes
        return false;
    }
    controller->setCPUInterruptProperties(this);
    registerService();
    return true;
}
void AnathemaCPU::initCPU(bool) {
    // a CPU that comes back from sleep is counted and has its handler already
    if (getCPUState() != kAnCPUStateStopped) controller->enableCPUInterrupt(this);
    setCPUState(kAnCPUStateRunning);
}
void AnathemaCPU::quiesceCPU(void) {}
kern_return_t AnathemaCPU::startCPU(vm_offset_t, vm_offset_t) { return KERN_SUCCESS; }   // XNU sends the SIPI itself
// IOCPUSleepKernel, for a system sleep: the other CPUs first, which the kernel takes off line itself once this returns
// (it panics with "Spurious wakeup" if one still says it runs), then the boot CPU, on which the machine sleeps here.
void AnathemaCPU::haltCPU(void) {
    if (index) setCPUState(kAnCPUStateStopped);
    else if (platform) platform->sleepMachine();
}
const OSSymbol *AnathemaCPU::getCPUName(void) {
    char name[16];
    snprintf(name, sizeof(name), "CPU%u", (unsigned)index);
    return OSSymbol::withCString(name);
}

// An interrupt from one CPU to another (or itself) with a device's vector: the only way to have an edge again that an I/O
// APIC has already delivered. The kernel's own lapic_send_ipi can't send these vectors.
static uint64_t apicBase(void) { uint32_t lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1b)); return (uint64_t)hi << 32 | lo; }
static volatile uint32_t *localAPIC;        // NULL in x2APIC mode, where its registers are MSRs
static void mapLocalAPIC(void) {
    uint64_t base = apicBase();
    if (localAPIC || (base & 0x400)) return;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(base & 0xffffff000ull, 0x1000, kIODirectionOutIn | kIOMemoryMapperNone, NULL);
    IOMemoryMap *map = md ? md->map(kIOMapInhibitCache) : NULL;     // kept for ever, as the I/O APICs' are
    if (md) md->release();
    if (map) localAPIC = (volatile uint32_t *)map->getVirtualAddress();
}
static void sendInterrupt(uint32_t lapic, uint32_t vector) {
    boolean_t on = ml_set_interrupts_enabled(FALSE);    // the kernel writes the same two registers on this CPU
    if (apicBase() & 0x400) __asm__ volatile("mfence; lfence; wrmsr" :: "a"(vector), "d"(lapic), "c"(0x830) : "memory");
    else if (localAPIC) {
        while (localAPIC[0x300 / 4] & 0x1000) __asm__ volatile("pause");       // the last one is still on its way
        localAPIC[0x310 / 4] = lapic << 24;
        localAPIC[0x300 / 4] = vector;
    }
    ml_set_interrupts_enabled(on);
}

OSDefineMetaClassAndStructors(AnathemaIOAPIC, IOInterruptController);

static uint32_t apicRead(AnathemaIOAPIC::Chip &c, uint32_t reg) { c.regs[0] = reg; return c.regs[4]; }
static void apicWrite(AnathemaIOAPIC::Chip &c, uint32_t reg, uint32_t v) { c.regs[0] = reg; c.regs[4] = v; }

bool AnathemaIOAPIC::addChip(uint64_t pa, UInt32 gsiBase) {
    if (nchips >= 8) return false;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(pa, 0x20, kIODirectionOutIn | kIOMemoryMapperNone, NULL);
    if (!md) return false;
    IOMemoryMap *map = md->map(kIOMapInhibitCache);
    md->release();
    if (!map) return false;
    Chip &c = chips[nchips++];
    c.map = map; c.regs = (volatile uint32_t *)map->getVirtualAddress();
    c.gsiBase = gsiBase;
    c.pins = ((apicRead(c, 1) >> 16) & 0xff) + 1;
    if (c.pins > kAnIOAPICMaxPins) c.pins = kAnIOAPICMaxPins;
    for (UInt32 p = 0; p < c.pins; p++) { apicWrite(c, 0x10 + 2 * p, 0x10000); apicWrite(c, 0x11 + 2 * p, 0); }
    UInt32 end = gsiBase + c.pins;
    if (end > kAnIOAPICMaxGSI) end = kAnIOAPICMaxGSI;
    if (end > count) count = end;
    return true;
}

bool AnathemaIOAPIC::setUp(IOService *platform, const OSSymbol *name, UInt32 lapicId) {
    destination = lapicId;
    if (!count || !(lock = IOSimpleLockAlloc())) return false;
    again = thread_call_allocate(reopen, this);
    vectors = IONew(IOInterruptVector, count);
    if (!vectors) return false;
    bzero(vectors, count * sizeof(IOInterruptVector));
    for (UInt32 i = 0; i < count; i++) if (!(vectors[i].interruptLock = IOLockAlloc())) return false;
    if (!attach(platform)) return false;
    mapLocalAPIC();
    setProperty("InterruptControllerName", const_cast<OSSymbol *>(name));
    setProperty("Base Vector Number", kAnIOAPICBase, 32);
    setProperty("Vector Count", count, 32);
    registerService();
    return platform->getPlatform()->registerInterruptController(const_cast<OSSymbol *>(name), this) == kIOReturnSuccess;
}

void AnathemaIOAPIC::route(UInt32 gsi, bool masked) {
    open[gsi] = !masked;
    for (UInt32 i = 0; i < nchips; i++) {
        Chip &c = chips[i];
        if (gsi < c.gsiBase || gsi >= c.gsiBase + c.pins) continue;
        UInt32 pin = gsi - c.gsiBase;
        uint32_t low = (kAnIOAPICBase + gsi);
        if (flags[gsi] & 2) low |= 1u << 13;
        if (flags[gsi] & 1) low |= 1u << 15;
        if (masked || hushed[gsi]) low |= 1u << 16;
        apicWrite(c, 0x11 + 2 * pin, destination << 24);
        apicWrite(c, 0x10 + 2 * pin, low);
        return;
    }
}

void AnathemaIOAPIC::lockedRoute(UInt32 gsi, bool masked) {
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    route(gsi, masked);
    IOSimpleLockUnlockEnableInterrupt(lock, s);
}

// Without the lock: the other CPUs are halted by then, and none of them can have been halted holding it.
void AnathemaIOAPIC::save(void) {
    for (UInt32 i = 0; i < nchips; i++)
        for (UInt32 p = 0; p < chips[i].pins; p++)
            saved[i][p] = apicRead(chips[i], 0x10 + 2 * p) | (uint64_t)apicRead(chips[i], 0x11 + 2 * p) << 32;
}
void AnathemaIOAPIC::restore(void) {
    for (UInt32 i = 0; i < nchips; i++)
        for (UInt32 p = 0; p < chips[i].pins; p++) {
            apicWrite(chips[i], 0x11 + 2 * p, (uint32_t)(saved[i][p] >> 32));
            apicWrite(chips[i], 0x10 + 2 * p, (uint32_t)saved[i][p] & ~0x5000u);      // not the two read-only status bits
        }
}

IOInterruptAction AnathemaIOAPIC::getInterruptHandlerAddress(void) {
    return OSMemberFunctionCast(IOInterruptAction, this, &AnathemaIOAPIC::handleInterrupt);
}
int AnathemaIOAPIC::getVectorType(IOInterruptVectorNumber n, IOInterruptVector *) {
    return (n >= 0 && (UInt32)n < count && (flags[n] & 1)) ? kIOInterruptTypeLevel : kIOInterruptTypeEdge;
}
bool AnathemaIOAPIC::vectorCanBeShared(IOInterruptVectorNumber, IOInterruptVector *) { return true; }
void AnathemaIOAPIC::initVector(IOInterruptVectorNumber n, IOInterruptVector *) {
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    missed[n] = false;      // the last client's
    route((UInt32)n, true);
    IOSimpleLockUnlockEnableInterrupt(lock, s);
}
// For registerInterrupt and unregisterInterrupt, which change the client next: an interrupt at work may be about to call it.
// They take the hard mark away themselves, but later: the client's enableInterrupt would open the pin again before that.
void AnathemaIOAPIC::disableVectorHard(IOInterruptVectorNumber n, IOInterruptVector *vector) {
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    vector->interruptDisabledHard = 0;
    route((UInt32)n, true);
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    if (!getPlatform()->atInterruptLevel()) while (vector->interruptActive) {}
}
void AnathemaIOAPIC::enableVector(IOInterruptVectorNumber n, IOInterruptVector *) { lockedRoute((UInt32)n, false); }

// causeInterrupt: a pin's interrupt without its device. It goes the way of a real one, to the same CPU.
void AnathemaIOAPIC::causeVector(IOInterruptVectorNumber n, IOInterruptVector *) { sendInterrupt(destination, kAnIOAPICBase + (UInt32)n); }

// the way from a client's interrupt to its vector, as IOInterruptController goes it itself
struct AnInterruptSources : IOService {
    static IOInterruptVectorNumber vector(IOService *nub, int source) {
        return *(const IOInterruptVectorNumber *)(nub->*&AnInterruptSources::_interruptSources)[source].vectorData->getBytesNoCopy();
    }
};

// IOInterruptController's own clears the soft mark and then looks whether handleInterrupt is at work. On x86 the look can be
// over before the other CPU sees the mark: it then masks the pin, and nobody unmasks it any more.
// An edge that came meanwhile is not repeated by its device, which may wait for ever to be asked: it is sent again.
IOReturn AnathemaIOAPIC::enableInterrupt(IOService *nub, int source) {
    IOInterruptVectorNumber gsi = AnInterruptSources::vector(nub, source);
    IOInterruptVector *vector = &vectors[gsi];
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    bool lost = missed[gsi];
    missed[gsi] = false;
    if (vector->interruptDisabledSoft) {
        vector->interruptDisabledSoft = 0;
        if (vector->interruptDisabledHard) {
            vector->interruptDisabledHard = 0;
            route((UInt32)gsi, false);
        }
    }
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    if (lost) causeVector(gsi, vector);
    return kIOReturnSuccess;
}
// The same here: the mark has to be out before IOInterruptController's looks for a handler at work.
IOReturn AnathemaIOAPIC::disableInterrupt(IOService *nub, int source) {
    vectors[AnInterruptSources::vector(nub, source)].interruptDisabledSoft = 1;
    __asm__ volatile("mfence" ::: "memory");
    return IOInterruptController::disableInterrupt(nub, source);
}

// at interrupt level
void AnathemaIOAPIC::hush(UInt32 gsi, uint32_t ms) {
    if (!again) return;
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    hushed[gsi] = true;
    route(gsi, !open[gsi]);
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    thread_call_enter_delayed(again, deadline);
}
void AnathemaIOAPIC::reopen(thread_call_param_t p, thread_call_param_t) {
    AnathemaIOAPIC *me = (AnathemaIOAPIC *)p;
    for (UInt32 gsi = 0; gsi < me->count; gsi++) {
        if (!me->hushed[gsi]) continue;
        if (!me->told[gsi]) {
            me->told[gsi] = true;
            IOLog("AnathemaACPI: interrupt %u does not go away, its device may be dead: pauses from now on\n", (unsigned)gsi);
        }
        IOInterruptState s = IOSimpleLockLockDisableInterrupt(me->lock);
        me->hushed[gsi] = false;
        me->route(gsi, !me->open[gsi]);
        IOSimpleLockUnlockEnableInterrupt(me->lock, s);
    }
}

IOReturn AnathemaIOAPIC::handleInterrupt(void *, IOService *, int source) {
    int gsi = source - kAnIOAPICBase;
    if (gsi < 0 || (UInt32)gsi >= count) return kIOReturnSuccess;
    IOInterruptVector *vector = &vectors[gsi];
    if (flags[gsi] & 1) if (uint32_t ms = anStorm(&storms[gsi], mach_absolute_time())) hush(gsi, ms);
    vector->interruptActive = 1;
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    // unregisterInterrupt takes the soft mark away before the handler, but masks the pin first, as a second client's
    // registerInterrupt does: a late interrupt of a pin they closed is nobody's, and theirs to open again
    bool wanted = open[gsi] && !vector->interruptDisabledSoft;
    if (open[gsi] && !wanted) {
        vector->interruptDisabledHard = 1;
        missed[gsi] = !(flags[gsi] & 1);        // a level interrupt comes back by itself
        route(gsi, true);
    }
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    if (wanted) {
        vector->handler(vector->target, vector->refCon, vector->nub, vector->source);
        // a level interrupt left disabled by its handler would fire again at once
        if (flags[gsi] & 1) {
            s = IOSimpleLockLockDisableInterrupt(lock);
            if (vector->interruptDisabledSoft) {
                vector->interruptDisabledHard = 1;
                route(gsi, true);
            }
            IOSimpleLockUnlockEnableInterrupt(lock, s);
        }
    }
    vector->interruptActive = 0;
    if (flags[gsi] & 1) storms[gsi].last = mach_absolute_time();
    return kIOReturnSuccess;
}
