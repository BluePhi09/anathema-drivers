// AnathemaACPIPlatform: shared declarations. Copyright Anathema.
#pragma once
#include <IOKit/IOService.h>
// RootDomain.h in this SDK uses these without declaring them
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOInterrupts.h>
#include <IOKit/IOInterruptController.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pci/IOPCIBridge.h>
#include <IOKit/acpi/IOACPIPlatformExpert.h>
#include <mach/machine.h>
#include <kern/thread_call.h>
#include "storm.h"

void     anacpiSetRsdp(uint64_t pa);
uint32_t anacpiConfigRead(unsigned bus, unsigned dev, unsigned fn, unsigned reg, unsigned width);
void     anacpiConfigWrite(unsigned bus, unsigned dev, unsigned fn, unsigned reg, uint64_t value, unsigned width);
void     anacpiSetEcam(uint64_t base, unsigned startBus, unsigned endBus);
bool     anacpiPCIReady(void);

// the CMOS clock and its alarm (platform.cpp), for sleep.cpp
long     anacpiSeconds(long year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second);
bool     anacpiSetAlarm(long at, long now, uint8_t dayRegister, uint8_t monthRegister);
bool     anacpiClearAlarm(void);      // true if it has gone off
void     anacpiMaskPIC(void);
void     anacpiUsesLink(void *handle); // a PCI interrupt link device whose routing sleep has to keep
bool     anacpiCanSleep(void);
bool     anacpiGPERuns(struct acpi_device_info *info);     // events.cpp: its wake GPE is used while the machine runs too

// sleep_low.cpp: firmware memory the kernel was loaded over, and S3 with it put back
void     anacpiFindS3Block(void);
bool     anacpiHasS3Block(void);       // without one there is no sleep
uint64_t anacpiFirmwareMemory(uint64_t pa, uint64_t len);
uint64_t anacpiWakeVector(void);
bool anacpiNeverSlept(void);
void     anacpiEnterLow(uint32_t pm1a, uint32_t pm1b);

// ---- classes the SDK headers do not declare ----

// Layout and virtual order taken from the vtables of the 27.3 x86_64 kernel and IOPCIFamily.
typedef void *processor_t_opaque;
extern "C" kern_return_t ml_processor_register(void *cpu_id, uint32_t lapic_id, processor_t_opaque *processor_out,
                                               boolean_t boot_cpu, boolean_t start);
extern "C" void lapic_end_of_interrupt(void);

enum { kAnCPUStateUnregistered = 0, kAnCPUStateUninitalized = 1, kAnCPUStateStopped = 2, kAnCPUStateRunning = 3 };

class IOCPU : public IOService {
    OSDeclareAbstractStructors(IOCPU);
protected:
    uint8_t             _pad0[0xa0 - sizeof(IOService)];
    processor_t_opaque  machProcessor;      // 0xa0
    uint8_t             _pad1[0xb8 - 0xa8];
public:
    using IOService::setProperty;
    using IOService::getProperty;
    virtual bool       setProperty(const OSSymbol *key, OSObject *object) APPLE_KEXT_OVERRIDE;
    virtual OSObject * getProperty(const OSSymbol *key) const APPLE_KEXT_OVERRIDE;
    virtual bool       serializeProperties(OSSerialize *s) const APPLE_KEXT_OVERRIDE;
    virtual IOReturn   setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
    virtual bool       start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void       detach(IOService *provider) APPLE_KEXT_OVERRIDE;
protected:
    virtual void       setCPUNumber(UInt32 number);
    virtual void       setCPUState(UInt32 state);
public:
    virtual void           initCPU(bool boot) = 0;
    virtual void           quiesceCPU(void) = 0;
    virtual kern_return_t  startCPU(vm_offset_t start, vm_offset_t arg) = 0;
    virtual void           haltCPU(void) = 0;
    virtual void           signalCPU(IOCPU *target);
    virtual void           signalCPUDeferred(IOCPU *target);
    virtual void           signalCPUCancel(IOCPU *target);
    virtual void           enableCPUTimeBase(bool enable);
    virtual UInt32         getCPUNumber(void);
    virtual UInt32         getCPUState(void);
    virtual OSSymbol *     getCPUGroup(void);
    virtual UInt32         getCPUGroupSize(void);
    virtual processor_t_opaque getMachProcessor(void);
    virtual const OSSymbol *getCPUName(void) = 0;

    OSMetaClassDeclareReservedUnused(IOCPU, 0);
    OSMetaClassDeclareReservedUnused(IOCPU, 1);
    OSMetaClassDeclareReservedUnused(IOCPU, 2);
    OSMetaClassDeclareReservedUnused(IOCPU, 3);
    OSMetaClassDeclareReservedUnused(IOCPU, 4);
    OSMetaClassDeclareReservedUnused(IOCPU, 5);
    OSMetaClassDeclareReservedUnused(IOCPU, 6);
    OSMetaClassDeclareReservedUnused(IOCPU, 7);
};

class IOCPUInterruptController : public IOInterruptController {
    OSDeclareDefaultStructors(IOCPUInterruptController);
protected:
    uint8_t _pad[0xb8 - sizeof(IOInterruptController)];
public:
    virtual IOReturn registerInterrupt(IOService *nub, int source, void *target, IOInterruptHandler handler, void *refCon) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getInterruptType(IOService *nub, int source, int *type) APPLE_KEXT_OVERRIDE;
    virtual IOReturn enableInterrupt(IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual IOReturn disableInterrupt(IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual IOReturn causeInterrupt(IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual IOReturn handleInterrupt(void *refCon, IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual void     setCPUInterruptProperties(IOService *service) APPLE_KEXT_OVERRIDE;
    virtual IOReturn initCPUInterruptController(int sources);
    virtual void     registerCPUInterruptController(void);
    virtual void     enableCPUInterrupt(IOCPU *cpu);
    virtual IOReturn initCPUInterruptController(int sources, int cpus);

    OSMetaClassDeclareReservedUnused(IOCPUInterruptController, 1);
    OSMetaClassDeclareReservedUnused(IOCPUInterruptController, 2);
    OSMetaClassDeclareReservedUnused(IOCPUInterruptController, 3);
    OSMetaClassDeclareReservedUnused(IOCPUInterruptController, 4);
    OSMetaClassDeclareReservedUnused(IOCPUInterruptController, 5);
};

// IOPCIFamily's root bridge class: no new virtual slots, 0x18 bytes of its own state.
class IOPCIHostBridge : public IOPCIBridge {
    OSDeclareDefaultStructors(IOPCIHostBridge);
protected:
    uint8_t _pad[0xb8 - sizeof(IOPCIBridge)];
public:
    virtual void        free(void) APPLE_KEXT_OVERRIDE;
    virtual IOService * probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool        start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual bool        configure(IOService *provider) APPLE_KEXT_OVERRIDE;
};

static_assert(sizeof(IOCPU) == 0xb8, "IOCPU size");
static_assert(sizeof(IOCPUInterruptController) == 0xb8, "IOCPUInterruptController size");
static_assert(sizeof(IOPCIHostBridge) == 0xb8, "IOPCIHostBridge size");

// ---- our classes ----

#define kAnMaxCPUs       64
#define kAnVectors       0x200
#define kAnIOAPICBase    0x40      // IDT vector of GSI 0
#define kAnIOAPICMaxPins 240       // of one I/O APIC
#define kAnIOAPICMaxGSI  0x30      // vectors 0x40..0x6f; message interrupts start at 0x70 (vectors.h)

class AnathemaCPUInterruptController : public IOCPUInterruptController {
    OSDeclareDefaultStructors(AnathemaCPUInterruptController);
public:
    IOInterruptController **table;     // the platform's dispatch table, by IDT vector
    virtual IOReturn handleInterrupt(void *refCon, IOService *nub, int source) APPLE_KEXT_OVERRIDE;
};

class AnathemaPlatform;
class AnathemaCPU : public IOCPU {
    OSDeclareDefaultStructors(AnathemaCPU);
public:
    AnathemaPlatform *platform;
    AnathemaCPUInterruptController *controller;
    UInt32 lapic, index;
    bool bringUp(AnathemaCPUInterruptController *ic, UInt32 lapicId, UInt32 cpuIndex);
    virtual void           initCPU(bool boot) APPLE_KEXT_OVERRIDE;
    virtual void           quiesceCPU(void) APPLE_KEXT_OVERRIDE;
    virtual kern_return_t  startCPU(vm_offset_t start, vm_offset_t arg) APPLE_KEXT_OVERRIDE;
    virtual void           haltCPU(void) APPLE_KEXT_OVERRIDE;
    virtual const OSSymbol *getCPUName(void) APPLE_KEXT_OVERRIDE;
};

class AnathemaIOAPIC : public IOInterruptController {
    OSDeclareDefaultStructors(AnathemaIOAPIC);
public:
    struct Chip { volatile uint32_t *regs; IOMemoryMap *map; UInt32 gsiBase, pins; } chips[8];
    UInt32 nchips, count, destination;
    uint8_t flags[kAnIOAPICMaxGSI];    // bit 0 level, bit 1 active low
    uint64_t saved[8][kAnIOAPICMaxPins];
    // An I/O APIC's register is chosen and then accessed, in two steps, and a pin's mask has to agree with the kernel's notes
    // about it. The lock covers both. It is taken at interrupt level and inside a shared interrupt's own lock: nothing
    // may be called with it held.
    IOSimpleLock *lock;
    volatile bool open[kAnIOAPICMaxGSI];    // the pin is not masked
    bool missed[kAnIOAPICMaxGSI];           // an edge came while its client had it disabled; with the lock held
    AnStorm storms[kAnIOAPICMaxGSI];
    volatile bool hushed[kAnIOAPICMaxGSI];  // masked for a while, whatever `open` says: storm.h
    bool told[kAnIOAPICMaxGSI];
    thread_call_t again;                    // ends the pauses
    void hush(UInt32 gsi, uint32_t ms);
    static void reopen(thread_call_param_t me, thread_call_param_t);
    bool addChip(uint64_t pa, UInt32 gsiBase);
    bool setUp(IOService *platform, const OSSymbol *name, UInt32 lapicId);
    void route(UInt32 gsi, bool masked);        // with the lock held
    void lockedRoute(UInt32 gsi, bool masked);
    void save(void);                   // around S3, with interrupts off
    void restore(void);
    virtual int      getVectorType(IOInterruptVectorNumber n, IOInterruptVector *v) APPLE_KEXT_OVERRIDE;
    virtual bool     vectorCanBeShared(IOInterruptVectorNumber n, IOInterruptVector *v) APPLE_KEXT_OVERRIDE;
    virtual void     initVector(IOInterruptVectorNumber n, IOInterruptVector *v) APPLE_KEXT_OVERRIDE;
    virtual void     disableVectorHard(IOInterruptVectorNumber n, IOInterruptVector *v) APPLE_KEXT_OVERRIDE;
    virtual void     enableVector(IOInterruptVectorNumber n, IOInterruptVector *v) APPLE_KEXT_OVERRIDE;
    virtual void     causeVector(IOInterruptVectorNumber n, IOInterruptVector *v) APPLE_KEXT_OVERRIDE;
    virtual IOReturn enableInterrupt(IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual IOReturn disableInterrupt(IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual IOReturn handleInterrupt(void *refCon, IOService *nub, int source) APPLE_KEXT_OVERRIDE;
    virtual IOInterruptAction getInterruptHandlerAddress(void) APPLE_KEXT_OVERRIDE;
};

class AnathemaPlatform : public IOACPIPlatformExpert {
    OSDeclareDefaultStructors(AnathemaPlatform);
public:
    void startNVRAM(void);        // nvram.cpp
    void startSleep(void);        // sleep.cpp
    void sleepMachine(void);      // S3 and back, on the boot CPU
    AnathemaCPUInterruptController *cpuIC;
    AnathemaIOAPIC *ioapic;
    const OSSymbol *ioapicName;
    UInt32 bootLapic;
    IOLock *vectorsLock;          // for dispatch and vectorsBeyond
    uint32_t vectorsBeyond;       // vectors.h
    UInt32 overrideGSI[16];
    uint8_t overrideFlags[16];
    uint16_t overridden;          // which of the 16 have an entry in the MADT
    OSDictionary *tables;
    IOInterruptController *dispatch[kAnVectors];

    void startEvents(void);       // events.cpp
    static void prepareEvents(void *handle, IOACPIPlatformDevice *nub);

    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual bool terminate(IOOptionBits) APPLE_KEXT_OVERRIDE { return false; }     // kextunload: every device hangs on this
    virtual bool configure(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual const char *deleteList(void) APPLE_KEXT_OVERRIDE;
    virtual const char *excludeList(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn registerInterruptController(OSSymbol *name, IOInterruptController *ic) APPLE_KEXT_OVERRIDE;
    virtual IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) APPLE_KEXT_OVERRIDE;
    virtual bool     platformAdjustService(IOService *service) APPLE_KEXT_OVERRIDE;
    virtual int      haltRestart(unsigned int type) APPLE_KEXT_OVERRIDE;
    virtual long     getGMTTimeOfDay(void) APPLE_KEXT_OVERRIDE;
    virtual void     setGMTTimeOfDay(long secs) APPLE_KEXT_OVERRIDE;
    virtual bool     getMachineName(char *name, int max) APPLE_KEXT_OVERRIDE;
    virtual bool     getModelName(char *name, int max) APPLE_KEXT_OVERRIDE;

    // IOACPIPlatformExpert
    virtual SInt32   installDeviceInterruptForFixedEvent(IOService *device, UInt32 event) APPLE_KEXT_OVERRIDE;
    virtual SInt32   installDeviceInterruptForGPE(IOService *device, UInt32 gpe, void *block, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual IOReturn acquireGlobalLock(IOService *client, UInt32 *token, const mach_timespec_t *timeout) APPLE_KEXT_OVERRIDE;
    virtual void     releaseGlobalLock(IOService *client, UInt32 token) APPLE_KEXT_OVERRIDE;
    virtual IOReturn validateObject(IOACPIPlatformDevice *device, const OSSymbol *name) APPLE_KEXT_OVERRIDE;
    virtual IOReturn validateObject(IOACPIPlatformDevice *device, const char *name) APPLE_KEXT_OVERRIDE;
    virtual IOReturn evaluateObject(IOACPIPlatformDevice *device, const OSSymbol *name, OSObject **result,
                                    OSObject *params[], IOItemCount nparams, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual IOReturn evaluateObject(IOACPIPlatformDevice *device, const char *name, OSObject **result,
                                    OSObject *params[], IOItemCount nparams, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual const OSData *getACPITableData(const char *name, UInt32 instance) APPLE_KEXT_OVERRIDE;
    virtual IOReturn registerAddressSpaceHandler(IOACPIPlatformDevice *device, IOACPIAddressSpaceID space,
                                                 IOACPIAddressSpaceHandler handler, void *context, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual void     unregisterAddressSpaceHandler(IOACPIPlatformDevice *device, IOACPIAddressSpaceID space,
                                                   IOACPIAddressSpaceHandler handler, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual IOReturn readAddressSpace(UInt64 *value, IOACPIAddressSpaceID space, IOACPIAddress address,
                                      UInt32 width, UInt32 offset, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual IOReturn writeAddressSpace(UInt64 value, IOACPIAddressSpaceID space, IOACPIAddress address,
                                       UInt32 width, UInt32 offset, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual void PMRegisterDevice(IOService *nub, IOService *device) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setDevicePowerState(IOACPIPlatformDevice *device, UInt32 state) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getDevicePowerState(IOACPIPlatformDevice *device, UInt32 *state) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setDeviceWakeEnable(IOACPIPlatformDevice *device, bool enable) APPLE_KEXT_OVERRIDE;

private:
    bool     initACPI();
    bool     publishTables();
    void     parseMADT(UInt32 *lapics, UInt32 *ncpus);
    void     startCPUs();
    void     publishNamespace();
    IOReturn resolvePCIInterrupt(IOService *provider, UInt32 device, UInt32 pin, UInt32 *vector);
    IOReturn routePCIInterrupt(void *bus, UInt32 device, UInt32 pin, UInt32 *vector);
};

// The PCI I/O port space, as AnathemaPCIRoot::ioDeviceMemory gives it to IOPCIFamily (see pci.cpp).
class AnathemaIOSpace : public IOGeneralMemoryDescriptor {
    OSDeclareDefaultStructors(AnathemaIOSpace);
public:
    static AnathemaIOSpace *create(void);
    virtual IOMemoryMap *makeMapping(IOMemoryDescriptor *owner, task_t intoTask, IOVirtualAddress atAddress,
                                     IOOptionBits options, IOByteCount offset, IOByteCount length) APPLE_KEXT_OVERRIDE;
    virtual IOReturn doMap(vm_map_t addressMap, IOVirtualAddress *atAddress, IOOptionBits options,
                           IOByteCount sourceOffset = 0, IOByteCount length = 0) APPLE_KEXT_OVERRIDE;
    virtual IOReturn doUnmap(vm_map_t addressMap, IOVirtualAddress logical, IOByteCount length) APPLE_KEXT_OVERRIDE;
};

class AnathemaPCIRoot : public IOPCIHostBridge {
    OSDeclareDefaultStructors(AnathemaPCIRoot);
    IODeviceMemory *ioSpace;
    UInt8 firstBus, lastBus;
public:
    virtual IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool       start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual bool       configure(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IODeviceMemory *ioDeviceMemory(void) APPLE_KEXT_OVERRIDE;
    virtual UInt8      firstBusNum(void) APPLE_KEXT_OVERRIDE;
    virtual UInt8      lastBusNum(void) APPLE_KEXT_OVERRIDE;
    virtual IOPCIAddressSpace getBridgeSpace(void) APPLE_KEXT_OVERRIDE;
    virtual UInt32     configRead32(IOPCIAddressSpace space, UInt8 offset) APPLE_KEXT_OVERRIDE;
    virtual void       configWrite32(IOPCIAddressSpace space, UInt8 offset, UInt32 data) APPLE_KEXT_OVERRIDE;
    virtual UInt16     configRead16(IOPCIAddressSpace space, UInt8 offset) APPLE_KEXT_OVERRIDE;
    virtual void       configWrite16(IOPCIAddressSpace space, UInt8 offset, UInt16 data) APPLE_KEXT_OVERRIDE;
    virtual UInt8      configRead8(IOPCIAddressSpace space, UInt8 offset) APPLE_KEXT_OVERRIDE;
    virtual void       configWrite8(IOPCIAddressSpace space, UInt8 offset, UInt8 data) APPLE_KEXT_OVERRIDE;
    void addWindow(UInt32 type, bool prefetchable, uint64_t base, uint64_t length);
protected:
    // IOPCIHostBridge has these, but does not export them
    virtual IOReturn   setLinkSpeed(tIOPCILinkSpeed speed, bool retrain) APPLE_KEXT_OVERRIDE;
    virtual IOReturn   getLinkSpeed(tIOPCILinkSpeed *speed) APPLE_KEXT_OVERRIDE;
};
