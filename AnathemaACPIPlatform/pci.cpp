// PCI configuration access and the PCI root bridge. Copyright Anathema.
#include "anacpi.h"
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

struct Windows { AnathemaPCIRoot *root; UInt8 *first, *last; };

void AnathemaPCIRoot::addWindow(UInt32 type, bool prefetchable, uint64_t base, uint64_t length) {
    if (type == ACPI_IO_RANGE) addBridgeIORange(base, length);
    else if (prefetchable) addBridgePrefetchableMemoryRange((addr64_t)base, (addr64_t)length);
    else addBridgeMemoryRange(base, length, true);
}

static ACPI_STATUS eachWindow(ACPI_RESOURCE *res, void *context) {
    Windows *w = (Windows *)context;
    ACPI_RESOURCE_ADDRESS64 a;
    if (ACPI_FAILURE(AcpiResourceToAddress64(res, &a)) || !a.Address.AddressLength) return AE_OK;
    uint64_t base = a.Address.Minimum + a.Address.TranslationOffset, len = a.Address.AddressLength;
    if (a.ResourceType == ACPI_BUS_NUMBER_RANGE) {
        *w->first = a.Address.Minimum; *w->last = a.Address.Minimum + len - 1;
    } else {
        w->root->addWindow(a.ResourceType, a.ResourceType == ACPI_MEMORY_RANGE &&
                           a.Info.Mem.Caching == ACPI_PREFETCHABLE_MEMORY, base, len);
    }
    return AE_OK;
}

bool AnathemaPCIRoot::configure(IOService *provider) {
    IOACPIPlatformDevice *nub = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!nub) return false;
    Windows w = { this, &firstBus, &lastBus };
    AcpiWalkResources((ACPI_HANDLE)nub->getDeviceHandle(), (char *)"_CRS", eachWindow, &w);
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
UInt32 AnathemaPCIRoot::configRead32(IOPCIAddressSpace s, UInt8 o) { return anacpiConfigRead(ADDR(s, o & 0xfc), 32); }
UInt16 AnathemaPCIRoot::configRead16(IOPCIAddressSpace s, UInt8 o) { return anacpiConfigRead(ADDR(s, o & 0xfe), 16); }
UInt8  AnathemaPCIRoot::configRead8(IOPCIAddressSpace s, UInt8 o)  { return anacpiConfigRead(ADDR(s, o), 8); }
void AnathemaPCIRoot::configWrite32(IOPCIAddressSpace s, UInt8 o, UInt32 d) { anacpiConfigWrite(ADDR(s, o & 0xfc), d, 32); }
void AnathemaPCIRoot::configWrite16(IOPCIAddressSpace s, UInt8 o, UInt16 d) { anacpiConfigWrite(ADDR(s, o & 0xfe), d, 16); }
void AnathemaPCIRoot::configWrite8(IOPCIAddressSpace s, UInt8 o, UInt8 d)   { anacpiConfigWrite(ADDR(s, o), d, 8); }
