// PCI configuration access and the PCI root bridge. Copyright Anathema.
#include "anacpi.h"
#include "ranges.h"
#include "capabilities.h"
#include "ports.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/pci/IOPCIDevice.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
void kprintf(const char *, ...);
}

// ---- configuration space: ECAM when the firmware describes it, else ports 0xCF8/0xCFC ----
static volatile uint8_t *gEcam;
static unsigned gEcamStart, gEcamEnd;
static IOSimpleLock *gConfigLock;

static inline void out32(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint32_t in32(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void out16(uint16_t p, uint16_t v) { __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint16_t in16(uint16_t p) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void out8(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint8_t in8(uint16_t p) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }

void anacpiSetEcam(uint64_t base, unsigned startBus, unsigned endBus) {
    uint64_t len = (uint64_t)(endBus - startBus + 1) << 20;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(base + ((uint64_t)startBus << 20), len,
                                                                    kIODirectionOutIn | kIOMemoryMapperNone, NULL);
    if (!md) return;
    IOMemoryMap *map = md->map(kIOMapInhibitCache);      // kept for the life of the system
    md->release();
    if (!map) return;
    gEcamStart = startBus; gEcamEnd = endBus;
    gEcam = (volatile uint8_t *)map->getVirtualAddress();
}

static volatile uint8_t *ecamAddress(unsigned bus, unsigned dev, unsigned fn, unsigned reg) {
    if (!gEcam || bus < gEcamStart || bus > gEcamEnd) return NULL;
    return gEcam + ((uint64_t)(bus - gEcamStart) << 20) + (dev << 15) + (fn << 12) + (reg & 0xfff);
}

uint32_t anacpiConfigRead(unsigned bus, unsigned dev, unsigned fn, unsigned reg, unsigned width) {
    volatile uint8_t *p = ecamAddress(bus, dev, fn, reg);
    if (p) return width == 8 ? *p : width == 16 ? *(volatile uint16_t *)p : *(volatile uint32_t *)p;
    if (reg >= 0x100) return 0xffffffffu >> (32 - width);
    if (!gConfigLock) gConfigLock = IOSimpleLockAlloc();
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(gConfigLock);
    out32(0xcf8, 0x80000000u | bus << 16 | dev << 11 | fn << 8 | (reg & 0xfc));
    uint32_t v = width == 8 ? in8(0xcfc + (reg & 3)) : width == 16 ? in16(0xcfc + (reg & 2)) : in32(0xcfc);
    IOSimpleLockUnlockEnableInterrupt(gConfigLock, s);
    return v;
}

void anacpiConfigWrite(unsigned bus, unsigned dev, unsigned fn, unsigned reg, uint64_t value, unsigned width) {
    volatile uint8_t *p = ecamAddress(bus, dev, fn, reg);
    if (p) {
        if (width == 8) *p = value; else if (width == 16) *(volatile uint16_t *)p = value; else *(volatile uint32_t *)p = value;
        return;
    }
    if (reg >= 0x100) return;
    if (!gConfigLock) gConfigLock = IOSimpleLockAlloc();
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(gConfigLock);
    out32(0xcf8, 0x80000000u | bus << 16 | dev << 11 | fn << 8 | (reg & 0xfc));
    if (width == 8) out8(0xcfc + (reg & 3), value); else if (width == 16) out16(0xcfc + (reg & 2), value); else out32(0xcfc, value);
    IOSimpleLockUnlockEnableInterrupt(gConfigLock, s);
}

// ---- root bridge ----
#define super IOPCIHostBridge
// ---- I/O port space ----
// IOPCIDevice::ioRead*/ioWrite*(offset, map) use offset + map->getVirtualAddress() as the port, so the map of an I/O
// BAR has to report its first port as its address. A physical range (IODeviceMemory::withRange(0, 0x10000), what
// this was) gives no such map: mapping a sub-range of it failed, mapDeviceMemoryWithRegister returned NULL for every
// I/O BAR, and Apple16X50Serial never started on QEMU's pci-serial (I/O BAR 0). Here the map of ports [P, P+len)
// is that of a kernel-task virtual range at P mapped into the kernel task, which xnu hands back as a static map at P
// without touching the VM: only the address is used, as a port number.
OSDefineMetaClassAndStructors(AnathemaIOSpace, IOGeneralMemoryDescriptor);

// kernel-private (xnu's kIOMap64Bit): createMappingInTask sets it and passes its new IOMemoryMap as atAddress
// (0x8000000 in 27.3's IOMemoryDescriptor::createMappingInTask)
static const IOOptionBits kAnaIOMap64Bit = 0x08000000;

// The SDK's headers spell vm_map_t as ipc_port *, the kernel as _vm_map *: the inherited doMap in our vtable would
// name a symbol the kernel does not have, so it is forwarded to the kernel's by its real name.
extern "C" IOReturn anaGMDDoMap(IOGeneralMemoryDescriptor *self, vm_map_t addressMap, IOVirtualAddress *atAddress,
                                IOOptionBits options, IOByteCount sourceOffset, IOByteCount length)
    __asm("__ZN25IOGeneralMemoryDescriptor5doMapEP7_vm_mapPyjyy");
IOReturn AnathemaIOSpace::doMap(vm_map_t addressMap, IOVirtualAddress *atAddress, IOOptionBits options,
                                IOByteCount sourceOffset, IOByteCount length) {
    return anaGMDDoMap(this, addressMap, atAddress, options, sourceOffset, length);
}

extern "C" IOReturn anaGMDDoUnmap(IOGeneralMemoryDescriptor *self, vm_map_t addressMap, IOVirtualAddress logical,
                                  IOByteCount length) __asm("__ZN25IOGeneralMemoryDescriptor7doUnmapEP7_vm_mapyy");
IOReturn AnathemaIOSpace::doUnmap(vm_map_t addressMap, IOVirtualAddress logical, IOByteCount length) {
    return anaGMDDoUnmap(this, addressMap, logical, length);
}

AnathemaIOSpace *AnathemaIOSpace::create(void) {
    AnathemaIOSpace *m = OSTypeAlloc(AnathemaIOSpace);
    IOAddressRange r = { 0, 0x10000 };
    if (m && !m->initWithOptions(&r, 1, 0, NULL, kIOMemoryTypePhysical64 | kIODirectionNone | kIOMemoryMapperNone, NULL)) {
        m->release();
        m = NULL;
    }
    return m;
}

IOMemoryMap *AnathemaIOSpace::makeMapping(IOMemoryDescriptor *owner, task_t intoTask, IOVirtualAddress atAddress,
                                          IOOptionBits options, IOByteCount offset, IOByteCount length) {
    // the whole space from port 0 (IOPCIDevice's default I/O map) cannot be a map at address 0: left as it was
    if (!offset) return IOGeneralMemoryDescriptor::makeMapping(owner, intoTask, atAddress, options, offset, length);
    // with kIOMap64Bit, atAddress is the IOMemoryMap that createMappingInTask made for the result; it is ours to
    // release, and its length is the one asked for
    IOMemoryMap *pre = (options & kAnaIOMap64Bit) ? (IOMemoryMap *)atAddress : NULL;
    if (pre) { length = pre->getLength(); pre->release(); }
    if (intoTask != kernel_task || !length || offset + length > 0x10000) {
        kprintf("AnathemaIOSpace: no map for ports 0x%llx+0x%llx\n", (unsigned long long)offset, (unsigned long long)length);
        return NULL;
    }
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(offset, length, kIODirectionOutIn, kernel_task);
    if (!md) return NULL;
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    md->release();
    if (!map || map->getVirtualAddress() != offset) {
        kprintf("AnathemaIOSpace: ports 0x%llx+0x%llx mapped at 0x%llx\n", (unsigned long long)offset,
                (unsigned long long)length, map ? (unsigned long long)map->getVirtualAddress() : 0ULL);
        if (map) map->release();
        return NULL;
    }
    return map;
}

OSDefineMetaClassAndStructors(AnathemaPCIRoot, IOPCIHostBridge);

IOService *AnathemaPCIRoot::probe(IOService *provider, SInt32 *score) {
    if (!OSDynamicCast(IOACPIPlatformDevice, provider)) return NULL;
    return super::probe(provider, score);
}

bool AnathemaPCIRoot::start(IOService *provider) {
    IOACPIPlatformDevice *nub = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!nub) return false;
    UInt32 bbn = 0;
    if (nub->evaluateInteger("_BBN", &bbn) != kIOReturnSuccess) bbn = 0;
    firstBus = bbn; lastBus = 0xff;
    ioSpace = (IODeviceMemory *)AnathemaIOSpace::create();
    if (!ioSpace) return false;
    if (!super::start(provider)) { kprintf("AnathemaPCIRoot: start failed\n"); return false; }
    registerService();
    return true;
}

void AnathemaPCIRoot::addWindow(UInt32 type, bool prefetchable, uint64_t base, uint64_t length) {
    if (type == ACPI_IO_RANGE) addBridgeIORange(base, length);
    else if (prefetchable) addBridgePrefetchableMemoryRange((addr64_t)base, (addr64_t)length);
    else addBridgeMemoryRange(base, length, true);
}

// The firmware offers its whole window for PCI, chipset registers included, and lists those as "motherboard resources"
// (PNP0C01, PNP0C02). IOPCIFamily knows nothing of them and would put a BAR there: on a 400 series board a card with
// 4 MB more than usual landed on the registers of the GPIO, the interrupt routing and the clocks at 0xFD000000.
// Some firmware lists addresses there that a PCI device has: a chipset function with a fixed BAR among the registers,
// or a plain mistake. So what the firmware gave to a function or a bridge on this root bus stays available, exactly
// that and no more. IOPCIFamily leaves everything where the firmware put it as long as it fits there. If something does
// not, it places all anew, and then another device may get such a range: it is PCI's, whoever has it.

struct Window { AnRange r; bool io, prefetchable; };
struct Bar { uint64_t base; uint8_t dev, fn, reg; bool io, is64, sized; };
enum { kAnTaken = 256, kAnWindows = 64, kAnPieces = 64, kAnBars = 32 * 8 * 6, kAnAssigned = kAnBars + 32 * 8 * 2 };
struct Board {
    UInt8 first, last;                  // buses
    AnRange taken[2][kAnTaken];         // [0] memory, [1] I/O: what the board lists
    AnRange assigned[2][kAnAssigned];   // what PCI functions on the root bus have there
    Window windows[kAnWindows];
    Bar bars[kAnBars];
    unsigned ntaken[2], nassigned[2], nwindows, nbars;
    bool full;
};

static ACPI_STATUS eachTaken(ACPI_RESOURCE *res, void *context) {
    Board *b = (Board *)context;
    bool io = false;
    uint64_t base = 0, len = 0;
    ACPI_RESOURCE_ADDRESS64 a;
    switch (res->Type) {
    case ACPI_RESOURCE_TYPE_FIXED_MEMORY32: base = res->Data.FixedMemory32.Address; len = res->Data.FixedMemory32.AddressLength; break;
    case ACPI_RESOURCE_TYPE_MEMORY32:       base = res->Data.Memory32.Minimum; len = res->Data.Memory32.AddressLength; break;
    case ACPI_RESOURCE_TYPE_MEMORY24:       base = (uint64_t)res->Data.Memory24.Minimum << 8; len = (uint64_t)res->Data.Memory24.AddressLength << 8; break;
    case ACPI_RESOURCE_TYPE_IO:             io = true; base = res->Data.Io.Minimum; len = res->Data.Io.AddressLength; break;
    case ACPI_RESOURCE_TYPE_FIXED_IO:       io = true; base = res->Data.FixedIo.Address; len = res->Data.FixedIo.AddressLength; break;
    default:
        if (ACPI_FAILURE(AcpiResourceToAddress64(res, &a)) || a.ResourceType == ACPI_BUS_NUMBER_RANGE) return AE_OK;
        io = a.ResourceType == ACPI_IO_RANGE; base = a.Address.Minimum; len = a.Address.AddressLength;
    }
    if (!len || base + len - 1 < base) return AE_OK;
    if (b->ntaken[io] == kAnTaken) { b->full = true; return AE_OK; }
    b->taken[io][b->ntaken[io]++] = { base, base + len - 1 };
    return AE_OK;
}

static ACPI_STATUS eachBoardDevice(ACPI_HANDLE device, UINT32, void *context, void **) {
    AcpiWalkResources(device, (char *)"_CRS", eachTaken, context);
    return AE_OK;
}

static ACPI_STATUS eachWindow(ACPI_RESOURCE *res, void *context) {
    Board *b = (Board *)context;
    ACPI_RESOURCE_ADDRESS64 a;
    if (ACPI_FAILURE(AcpiResourceToAddress64(res, &a)) || !a.Address.AddressLength) return AE_OK;
    uint64_t base = a.Address.Minimum + a.Address.TranslationOffset, len = a.Address.AddressLength;
    if (a.ResourceType == ACPI_BUS_NUMBER_RANGE) {
        b->first = a.Address.Minimum; b->last = a.Address.Minimum + len - 1;
        return AE_OK;
    }
    if (b->nwindows == kAnWindows) { b->full = true; return AE_OK; }
    Window *w = &b->windows[b->nwindows++];
    w->r = { base, base + len - 1 };
    w->io = a.ResourceType == ACPI_IO_RANGE;
    w->prefetchable = a.ResourceType == ACPI_MEMORY_RANGE && a.Info.Mem.Caching == ACPI_PREFETCHABLE_MEMORY;
    return AE_OK;
}

static void addAssigned(Board *b, bool io, uint64_t start, uint64_t end) {
    // a window from 0 is one that nobody set, as in IOPCIFamily
    if (start && end > start && b->nassigned[io] < kAnAssigned) b->assigned[io][b->nassigned[io]++] = { start, end };
}

// The windows of the bridges on the root bus (all that is behind one lies in them) and the BARs of its functions. Only
// reads; the size of a BAR is asked for later, and only if it matters.
static void findAssigned(Board *b) {
    for (unsigned dev = 0; dev < 32; dev++) {
        for (unsigned fn = 0; fn < 8; fn++) {
            auto rd = [=](unsigned reg) { return anacpiConfigRead(b->first, dev, fn, reg, 32); };
            uint32_t id = rd(0);
            if (id == 0xffffffff || !id) { if (fn) continue; break; }
            uint8_t header = rd(0x0c) >> 16;
            unsigned kind = header & 0x7f, nbars = kind == 0 ? 6 : kind == 1 ? 2 : 1;
            if (kind == 1) {
                uint32_t mem = rd(0x20), pref = rd(0x24), io = rd(0x1c), ioUpper = rd(0x30);
                addAssigned(b, false, (uint64_t)(mem & 0xfff0) << 16, mem | 0xfffff);
                uint64_t start = (uint64_t)(pref & 0xfff0) << 16, end = pref | 0xfffff;
                if ((pref & 0xf) == 1) { start |= (uint64_t)rd(0x28) << 32; end |= (uint64_t)rd(0x2c) << 32; }
                addAssigned(b, false, start, end);
                start = (io & 0xf0) << 8; end = (io & 0xf000) | 0xfff;
                if ((io & 0xf) == 1) { start |= (uint64_t)(ioUpper & 0xffff) << 16; end |= ioUpper & 0xffff0000; }
                addAssigned(b, true, start, end);
            }
            for (unsigned i = 0; i < nbars; i++) {
                Bar bar = { 0, (uint8_t)dev, (uint8_t)fn, (uint8_t)(0x10 + 4 * i), false, false, false };
                uint32_t v = rd(bar.reg);
                bar.io = v & 1;
                bar.is64 = !bar.io && (v & 6) == 4 && i + 1 < nbars;
                bar.base = v & (bar.io ? ~3u : ~15u);
                if (bar.is64) { bar.base |= (uint64_t)rd(bar.reg + 4) << 32; i++; }
                // its decode may be off: firmware leaves it so for what it has no use for itself (OVMF for a network
                // card it did not start from), and the address is no less the device's. A BAR nobody set reads 0.
                if (bar.base && b->nbars < kAnBars) b->bars[b->nbars++] = bar;
            }
            if (!fn && !(header & 0x80)) break;
        }
    }
}

// Writes all ones to a BAR and reads back which bits it takes, with its decode off and everything put back. IOPCIFamily
// does the same to every BAR of every device a moment later. Nothing is logged in between: the display can be the
// device, and it answers to nobody then.
static uint64_t sizeBar(unsigned bus, const Bar *bar) {
    IOSimpleLock *lock = IOSimpleLockAlloc();       // only to keep interrupts off
    if (!lock) return 0;
    auto rd = [=](unsigned reg, unsigned width) { return anacpiConfigRead(bus, bar->dev, bar->fn, reg, width); };
    auto wr = [=](unsigned reg, uint32_t v, unsigned width) { anacpiConfigWrite(bus, bar->dev, bar->fn, reg, v, width); };
    // a host bridge can have the memory's decode on the same bit
    bool hostBridge = rd(0x08, 32) >> 16 == 0x0600;
    uint32_t upper = 0, gotUpper = 0;
    IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    uint16_t command = rd(0x04, 16);
    if (!hostBridge) wr(0x04, command & ~3, 16);
    uint32_t lower = rd(bar->reg, 32);
    if (bar->is64) upper = rd(bar->reg + 4, 32);
    wr(bar->reg, 0xffffffff, 32);
    uint32_t got = rd(bar->reg, 32);
    wr(bar->reg, lower, 32);
    if (bar->is64) {
        wr(bar->reg + 4, 0xffffffff, 32);
        gotUpper = rd(bar->reg + 4, 32);
        wr(bar->reg + 4, upper, 32);
    }
    if (!hostBridge) wr(0x04, command, 16);
    uint32_t after = rd(bar->reg, 32), afterUpper = bar->is64 ? rd(bar->reg + 4, 32) : 0;
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    IOSimpleLockFree(lock);
    if (after != lower || afterUpper != upper)
        kprintf("AnathemaPCIRoot: %02x:%02x.%x bar 0x%x was 0x%x%08x, is 0x%x%08x after its size was read\n", bus, bar->dev, bar->fn,
                bar->reg, upper, lower, afterUpper, after);
    return anBarSize(bar->base, (uint64_t)gotUpper << 32 | got, bar->io, bar->is64);
}

// Where IOPCIFamily looks for room: from 1 MB up, and with npci=0x3000 not above 4 GB. Windows that end below these
// (the VGA memory, the legacy ports) are given out as they are.
static const uint64_t kLowest[2] = { 1 << 20, 0x1000 }, kHighest[2] = { 0xffffffff, 0xffff }, kMinGap[2] = { 16 << 20, 0x1000 };

static void addWindows(AnathemaPCIRoot *root, Board *b) {
    AnRange pieces[kAnPieces + 1];
    auto freeIn = [&](const Window &w) {
        unsigned n = anFreeRanges(w.r, b->taken[w.io], b->ntaken[w.io], kMinGap[w.io], pieces, kAnPieces);
        return n > kAnPieces ? (unsigned)kAnPieces : n;
    };
    bool useList[2] = { false, false };
    for (unsigned i = 0; i < b->nwindows; i++)
        if (anListLeavesRoom(pieces, freeIn(b->windows[i]), kLowest[b->windows[i].io], kHighest[b->windows[i].io]))
            useList[b->windows[i].io] = true;
    for (unsigned io = 0; io < 2; io++)
        if (!useList[io] && b->ntaken[io])
            kprintf("AnathemaPCIRoot: the board's list leaves no room for %s, not used\n", io ? "i/o" : "memory");

    for (unsigned i = 0; i < b->nwindows; i++) {
        const Window &w = b->windows[i];
        bool cut = useList[w.io] && w.r.end >= kLowest[w.io];
        unsigned n = cut ? freeIn(w) : 0;
        for (unsigned k = 0; cut && k < b->nbars; k++) {
            Bar *bar = &b->bars[k];
            if (bar->sized || bar->io != w.io || bar->base < w.r.start || bar->base > w.r.end) continue;
            // as far as it can reach it is in free room: its size does not matter
            uint64_t furthest = anFurthestEnd(bar->base);
            if (anInside({ bar->base, furthest < w.r.end ? furthest : w.r.end }, pieces, n)) continue;
            bar->sized = true;
            uint64_t size = sizeBar(b->first, bar);
            if (size) addAssigned(b, bar->io, bar->base, bar->base + size - 1);
            kprintf("AnathemaPCIRoot: %02x:%02x.%x bar 0x%x at 0x%llx, size 0x%llx: %s\n", b->first, bar->dev, bar->fn, bar->reg,
                    (unsigned long long)bar->base, (unsigned long long)size, size ? "stays available" : "cannot tell its size, left out");
        }
        n = anUsableRanges(w.r, cut, b->taken[w.io], b->ntaken[w.io], kMinGap[w.io], b->assigned[w.io], b->nassigned[w.io],
                           pieces, kAnPieces);
        for (unsigned k = 0; k < n; k++) {
            root->addWindow(w.io ? ACPI_IO_RANGE : ACPI_MEMORY_RANGE, w.prefetchable, pieces[k].start, pieces[k].end - pieces[k].start + 1);
            if (n != 1 || pieces[k].start != w.r.start || pieces[k].end != w.r.end)
                kprintf("AnathemaPCIRoot: %s window 0x%llx-0x%llx: using 0x%llx-0x%llx, the rest is the board's\n", w.io ? "i/o" : "memory",
                        (unsigned long long)w.r.start, (unsigned long long)w.r.end,
                        (unsigned long long)pieces[k].start, (unsigned long long)pieces[k].end);
        }
    }
}

bool AnathemaPCIRoot::configure(IOService *provider) {
    IOACPIPlatformDevice *nub = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!nub) return false;
    Board *b = IONew(Board, 1);
    if (!b) return false;
    bzero(b, sizeof(*b));
    b->first = firstBus; b->last = lastBus;
    // AcpiGetDevices leaves out what _STA calls absent
    AcpiGetDevices((char *)"PNP0C02", eachBoardDevice, b, NULL);
    AcpiGetDevices((char *)"PNP0C01", eachBoardDevice, b, NULL);
    AcpiWalkResources((ACPI_HANDLE)nub->getDeviceHandle(), (char *)"_CRS", eachWindow, b);
    firstBus = b->first; lastBus = b->last;
    if (b->full) kprintf("AnathemaPCIRoot: more board resources or windows than there is room for, the rest is not used\n");
    findAssigned(b);
    addWindows(this, b);
    IODelete(b, Board, 1);
    return super::configure(provider);
}

IOReturn AnathemaPCIRoot::setLinkSpeed(tIOPCILinkSpeed, bool) { return kIOReturnUnsupported; }
IOReturn AnathemaPCIRoot::getLinkSpeed(tIOPCILinkSpeed *) { return kIOReturnUnsupported; }

IODeviceMemory *AnathemaPCIRoot::ioDeviceMemory(void) { return ioSpace; }
UInt8 AnathemaPCIRoot::firstBusNum(void) { return firstBus; }
UInt8 AnathemaPCIRoot::lastBusNum(void) { return lastBus; }
IOPCIAddressSpace AnathemaPCIRoot::getBridgeSpace(void) {
    IOPCIAddressSpace space = { 0 };
    space.es.busNum = firstBus;
    return space;
}

#define ADDR(s, off) (s).es.busNum, (s).es.deviceNum, (s).es.functionNum, ((s).es.registerNumExtended << 8 | (off))

// Which functions are virtio devices and which are QEMU's ports, one bit each, learnt from the reads of the vendor ID that
// IOPCIFamily makes before anything else: a PC without such a device has no register read more often than before.
static volatile uint32_t gVirtio[0x10000 / 32], gQemuPorts[0x10000 / 32];

static void learn(volatile uint32_t *known, unsigned id, bool is) {
    volatile uint32_t *word = &known[id / 32];
    uint32_t bit = 1u << (id & 31);
    if (is) __sync_fetch_and_or(word, bit);
    else if (*word & bit) __sync_fetch_and_and(word, ~bit);
}
static bool knownAs(volatile uint32_t *known, unsigned id) { return known[id / 32] >> (id & 31) & 1; }

// Whether a card answers behind one of QEMU's ports, now
static bool cardBehind(unsigned bus, unsigned dev, unsigned fn) {
    unsigned behind = anBusBehind(bus, [=](unsigned r) { return anacpiConfigRead(bus, dev, fn, r, 8); });
    if (!behind || (anacpiConfigRead(behind, 0, 0, 0, 16) & 0xffff) == 0xffff) return false;
    static volatile uint32_t said;
    if (!__sync_fetch_and_or(&said, 1))
        kprintf("AnathemaPCIRoot: QEMU's port %02x:%02x.%x says it has no card, but one answers on bus %02x: such ports are "
                "reported with their card (said once)\n", bus, dev, fn, behind);
    return true;
}

static uint32_t rootRead(unsigned bus, unsigned dev, unsigned fn, unsigned reg, unsigned width) {
    uint32_t v = anacpiConfigRead(bus, dev, fn, reg, width);
    unsigned id = bus << 8 | dev << 3 | fn;
    // all ones is a device that doesn't answer now, not another one in its place
    if (reg == 0 && width >= 16 && (v & 0xffff) != 0xffff) {
        unsigned vendor = v & 0xffff;
        learn(gVirtio, id, vendor == kAnVirtioVendor);
        learn(gQemuPorts, id, vendor == (kAnQemuPort & 0xffff) && anacpiConfigRead(bus, dev, fn, 0, 32) == kAnQemuPort);
    }
    auto read8 = [=](unsigned r) { return anacpiConfigRead(bus, dev, fn, r, 8); };
    if (knownAs(gVirtio, id)) return anOrderedCapabilities(reg, width, v, read8);
    if (knownAs(gQemuPorts, id)) return anPortStatus(reg, width, v, read8, [=] { return cardBehind(bus, dev, fn); });
    return v;
}
UInt32 AnathemaPCIRoot::configRead32(IOPCIAddressSpace s, UInt8 o) { return rootRead(ADDR(s, o & 0xfc), 32); }
UInt16 AnathemaPCIRoot::configRead16(IOPCIAddressSpace s, UInt8 o) { return rootRead(ADDR(s, o & 0xfe), 16); }
UInt8  AnathemaPCIRoot::configRead8(IOPCIAddressSpace s, UInt8 o)  { return rootRead(ADDR(s, o), 8); }
void AnathemaPCIRoot::configWrite32(IOPCIAddressSpace s, UInt8 o, UInt32 d) { anacpiConfigWrite(ADDR(s, o & 0xfc), d, 32); }
void AnathemaPCIRoot::configWrite16(IOPCIAddressSpace s, UInt8 o, UInt16 d) { anacpiConfigWrite(ADDR(s, o & 0xfe), d, 16); }
void AnathemaPCIRoot::configWrite8(IOPCIAddressSpace s, UInt8 o, UInt8 d)   { anacpiConfigWrite(ADDR(s, o), d, 8); }
