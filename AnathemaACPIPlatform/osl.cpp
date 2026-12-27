// ACPICA OS services layer for XNU. Copyright Anathema.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread_call.h>
#include <kern/clock.h>

extern "C" {
#include "acpi.h"
#include "accommon.h"
int vsnprintf(char *, size_t, const char *, va_list);
void kprintf(const char *, ...);
}
#include "anacpi.h"

static ACPI_PHYSICAL_ADDRESS gRsdp;
void anacpiSetRsdp(uint64_t pa) { gRsdp = pa; }

// ---- port, memory and PCI access ----
static inline void out8(uint16_t p, uint8_t v)   { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline void out16(uint16_t p, uint16_t v) { __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(p)); }
static inline void out32(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint8_t in8(uint16_t p)   { uint8_t v;  __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t in16(uint16_t p) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t in32(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }

struct Mapping { Mapping *next; void *va; ACPI_SIZE len; IOMemoryDescriptor *md; IOMemoryMap *map; };
static Mapping *gMaps;
static IOLock *gMapLock;

extern "C" {

// ACPICA calls AcpiOsExecute for a GPE with its GPE spinlock held, where nothing may be allocated: the calls are made
// beforehand. There are never more outstanding than GPEs and notifications firing at the same moment.
struct Deferred { ACPI_OSD_EXEC_CALLBACK fn; void *ctx; thread_call_t call; volatile UInt32 busy; };
static Deferred gDeferred[64];
static volatile SInt32 gPending;
static void runDeferred(thread_call_param_t p0, thread_call_param_t) {
    Deferred *d = (Deferred *)p0;
    ACPI_OSD_EXEC_CALLBACK fn = d->fn;
    void *ctx = d->ctx;
    OSCompareAndSwap(1, 0, &d->busy);
    fn(ctx);
    OSDecrementAtomic(&gPending);
}

ACPI_STATUS AcpiOsInitialize(void) {
    if (!gMapLock) gMapLock = IOLockAlloc();
    for (Deferred &d : gDeferred)
        if (!d.call && !(d.call = thread_call_allocate(runDeferred, &d))) return AE_NO_MEMORY;
    return gMapLock ? AE_OK : AE_NO_MEMORY;
}
ACPI_STATUS AcpiOsTerminate(void) { return AE_OK; }
ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void) { return gRsdp; }
ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *, ACPI_STRING *v) { *v = NULL; return AE_OK; }
ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER *, ACPI_TABLE_HEADER **t) { *t = NULL; return AE_OK; }
ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *, ACPI_PHYSICAL_ADDRESS *a, UINT32 *l) { *a = 0; *l = 0; return AE_OK; }

// ACPICA often goes on without what it wanted the memory for, and says nothing.
static void shortOf(ACPI_SIZE size) {
    static volatile SInt32 told;
    if (OSIncrementAtomic(&told) < 8) IOLog("AnathemaACPI: no memory for ACPICA (%u bytes)\n", (unsigned)size);
}

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS pa, ACPI_SIZE len) {
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(anacpiFirmwareMemory(pa, len), len,
                                                                    kIODirectionOutIn | kIOMemoryMapperNone, NULL);
    if (!md) { shortOf(len); return NULL; }
    IOMemoryMap *map = md->map();
    Mapping *m = IONew(Mapping, 1);
    if (!map || !m) { OSSafeReleaseNULL(map); md->release(); if (m) IODelete(m, Mapping, 1); shortOf(len); return NULL; }
    m->va = (void *)map->getVirtualAddress(); m->len = len; m->md = md; m->map = map;
    IOLockLock(gMapLock); m->next = gMaps; gMaps = m; IOLockUnlock(gMapLock);
    return m->va;
}
void AcpiOsUnmapMemory(void *va, ACPI_SIZE len) {
    IOLockLock(gMapLock);
    for (Mapping **p = &gMaps; *p; p = &(*p)->next) {
        Mapping *m = *p;
        if (m->va == va && m->len == len) {
            *p = m->next;
            IOLockUnlock(gMapLock);
            m->map->release(); m->md->release(); IODelete(m, Mapping, 1);
            return;
        }
    }
    IOLockUnlock(gMapLock);
}
ACPI_STATUS AcpiOsGetPhysicalAddress(void *, ACPI_PHYSICAL_ADDRESS *) { return AE_NOT_IMPLEMENTED; }

void *AcpiOsAllocate(ACPI_SIZE size) {
    size_t total = size + 16;
    uint64_t *p = (uint64_t *)IOMallocData(total);
    if (!p) { shortOf(size); return NULL; }
    p[0] = total;
    return p + 2;
}
void AcpiOsFree(void *mem) {
    if (!mem) return;
    uint64_t *p = (uint64_t *)mem - 2;
    IOFreeData(p, p[0]);
}
BOOLEAN AcpiOsReadable(void *, ACPI_SIZE) { return TRUE; }
BOOLEAN AcpiOsWritable(void *, ACPI_SIZE) { return TRUE; }

ACPI_THREAD_ID AcpiOsGetThreadId(void) { return (ACPI_THREAD_ID)(uintptr_t)IOThreadSelf(); }

ACPI_STATUS AcpiOsExecute(ACPI_EXECUTE_TYPE, ACPI_OSD_EXEC_CALLBACK fn, void *ctx) {
    for (Deferred &d : gDeferred) {
        if (!d.call || !OSCompareAndSwap(0, 1, &d.busy)) continue;
        d.fn = fn; d.ctx = ctx;
        OSIncrementAtomic(&gPending);
        thread_call_enter(d.call);
        return AE_OK;
    }
    kprintf("AnathemaACPI: an ACPI event was lost, too many at once\n");
    return AE_NO_MEMORY;
}
void AcpiOsWaitEventsComplete(void) { while (gPending) IOSleep(1); }
void AcpiOsSleep(UINT64 ms) { IOSleep((unsigned)ms); }
void AcpiOsStall(UINT32 us) { IODelay(us); }
UINT64 AcpiOsGetTimer(void) {   // 100 ns units
    uint64_t abs, ns;
    clock_get_uptime(&abs);
    absolutetime_to_nanoseconds(abs, &ns);
    return ns / 100;
}

struct Sema { IOLock *lock; UInt32 units; };
ACPI_STATUS AcpiOsCreateSemaphore(UINT32, UINT32 initial, ACPI_SEMAPHORE *out) {
    Sema *s = IONew(Sema, 1);
    if (!s) return AE_NO_MEMORY;
    s->lock = IOLockAlloc(); s->units = initial;
    if (!s->lock) { IODelete(s, Sema, 1); return AE_NO_MEMORY; }
    *out = s;
    return AE_OK;
}
ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE h) {
    Sema *s = (Sema *)h;
    if (!s) return AE_BAD_PARAMETER;
    IOLockFree(s->lock); IODelete(s, Sema, 1);
    return AE_OK;
}
ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE h, UINT32 units, UINT16 timeout) {
    Sema *s = (Sema *)h;
    if (!s) return AE_BAD_PARAMETER;
    AbsoluteTime deadline = 0;
    if (timeout != ACPI_WAIT_FOREVER) clock_interval_to_deadline(timeout, kMillisecondScale, &deadline);
    IOLockLock(s->lock);
    while (s->units < units) {
        if (timeout == ACPI_WAIT_FOREVER) {
            IOLockSleep(s->lock, s, THREAD_UNINT);
        } else if (!timeout || IOLockSleepDeadline(s->lock, s, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
            IOLockUnlock(s->lock);
            return AE_TIME;
        }
    }
    s->units -= units;
    IOLockUnlock(s->lock);
    return AE_OK;
}
ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE h, UINT32 units) {
    Sema *s = (Sema *)h;
    if (!s) return AE_BAD_PARAMETER;
    IOLockLock(s->lock);
    s->units += units;
    IOLockWakeup(s->lock, s, false);
    IOLockUnlock(s->lock);
    return AE_OK;
}

ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK *out) {
    *out = IOSimpleLockAlloc();
    return *out ? AE_OK : AE_NO_MEMORY;
}
void AcpiOsDeleteLock(ACPI_SPINLOCK h) { if (h) IOSimpleLockFree((IOSimpleLock *)h); }
ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK h) {
    return (ACPI_CPU_FLAGS)IOSimpleLockLockDisableInterrupt((IOSimpleLock *)h);
}
void AcpiOsReleaseLock(ACPI_SPINLOCK h, ACPI_CPU_FLAGS flags) {
    IOSimpleLockUnlockEnableInterrupt((IOSimpleLock *)h, (IOInterruptState)flags);
}

ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS a, UINT32 *v, UINT32 width) {
    *v = width <= 8 ? in8(a) : width <= 16 ? in16(a) : in32(a);
    return AE_OK;
}
ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS a, UINT32 v, UINT32 width) {
    if (width <= 8) out8(a, v); else if (width <= 16) out16(a, v); else out32(a, v);
    return AE_OK;
}
ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS pa, UINT64 *v, UINT32 width) {
    volatile void *p = AcpiOsMapMemory(pa, width / 8);
    if (!p) return AE_NO_MEMORY;
    *v = width == 8 ? *(volatile uint8_t *)p : width == 16 ? *(volatile uint16_t *)p
       : width == 32 ? *(volatile uint32_t *)p : *(volatile uint64_t *)p;
    AcpiOsUnmapMemory((void *)p, width / 8);
    return AE_OK;
}
ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS pa, UINT64 v, UINT32 width) {
    volatile void *p = AcpiOsMapMemory(pa, width / 8);
    if (!p) return AE_NO_MEMORY;
    if (width == 8) *(volatile uint8_t *)p = v;
    else if (width == 16) *(volatile uint16_t *)p = v;
    else if (width == 32) *(volatile uint32_t *)p = v;
    else *(volatile uint64_t *)p = v;
    AcpiOsUnmapMemory((void *)p, width / 8);
    return AE_OK;
}
// AML only touches segment 0 on the machines we target: configuration mechanism 1.
ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID *id, UINT32 reg, UINT64 *v, UINT32 width) {
    *v = anacpiConfigRead(id->Bus, id->Device, id->Function, reg, width);
    return AE_OK;
}
ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID *id, UINT32 reg, UINT64 v, UINT32 width) {
    anacpiConfigWrite(id->Bus, id->Device, id->Function, reg, v, width);
    return AE_OK;
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    AcpiOsVprintf(fmt, ap);
    va_end(ap);
}
void AcpiOsVprintf(const char *fmt, va_list ap) {
    char buf[256];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    kprintf("%s", buf);
}
void AcpiOsRedirectOutput(void *) {}
ACPI_STATUS AcpiOsGetLine(char *, UINT32, UINT32 *) { return AE_NOT_IMPLEMENTED; }
ACPI_STATUS AcpiOsSignal(UINT32, void *) { return AE_OK; }
ACPI_STATUS AcpiOsEnterSleep(UINT8 state, UINT32 pm1a, UINT32 pm1b) {
    if (state == ACPI_STATE_S3) anacpiEnterLow(pm1a, pm1b);
    return AE_OK;       // another state: ACPICA writes the registers itself
}

} // extern "C"
