// The ACPI platform expert: tables, CPUs, interrupt routing, device nubs, clock and power. Copyright Anathema.
#include "device_power.h"
#include "anacpi.h"
#include "identity.h"
#include "irq.h"
#include "vectors.h"
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
#include "gpu_name.h"
void kprintf(const char *, ...);
}

#define super IOACPIPlatformExpert
OSDefineMetaClassAndStructors(AnathemaPlatform, IOACPIPlatformExpert);

static inline void out8(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint8_t in8(uint16_t p) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }

// ---- start up ----

static uint64_t findRSDP() {
    static const uint8_t acpi20[16] = { 0x71,0xe8,0x68,0x88,0xf1,0xe4,0xd3,0x11,0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81 };
    static const uint8_t acpi10[16] = { 0x30,0x2d,0x9d,0xeb,0x88,0x2d,0xd3,0x11,0x9a,0x16,0x00,0x90,0x27,0x3f,0xc1,0x4d };
    IORegistryEntry *cfg = IORegistryEntry::fromPath("/efi/configuration-table", gIODTPlane);
    if (!cfg) return 0;
    uint64_t v20 = 0, v10 = 0;
    if (OSIterator *it = cfg->getChildIterator(gIODTPlane)) {
        while (IORegistryEntry *e = (IORegistryEntry *)it->getNextObject()) {
            OSData *guid = OSDynamicCast(OSData, e->getProperty("guid"));
            OSData *table = OSDynamicCast(OSData, e->getProperty("table"));
            if (!guid || !table || guid->getLength() < 16 || table->getLength() < 4) continue;
            uint64_t pa = 0;
            memcpy(&pa, table->getBytesNoCopy(), IOMin(table->getLength(), 8u));
            if (!memcmp(guid->getBytesNoCopy(), acpi20, 16)) v20 = pa;
            if (!memcmp(guid->getBytesNoCopy(), acpi10, 16)) v10 = pa;
        }
        it->release();
    }
    cfg->release();
    return v20 ? v20 : v10;
}

bool AnathemaPlatform::initACPI() {
    uint64_t rsdp = findRSDP();
    if (!rsdp) { IOLog("AnathemaACPI: no RSDP in /efi/configuration-table\n"); return false; }
    anacpiSetRsdp(rsdp);
    anacpiFindS3Block();
    // As Linux and FreeBSD: take a method without a Return for one that returns its last result. AMD's ALIB needs it, and
    // on laptops that call it from _PSR nobody learns otherwise whether the adapter is plugged in.
    AcpiGbl_EnableInterpreterSlack = TRUE;
    const char *step = "AcpiInitializeSubsystem";
    ACPI_STATUS s = AcpiInitializeSubsystem();
    if (ACPI_SUCCESS(s)) { step = "AcpiInitializeTables"; s = AcpiInitializeTables(NULL, 32, FALSE); }
    if (ACPI_SUCCESS(s)) {
        // AcpiInitializeTables says yes also without the DSDT (no memory to map it), and AcpiLoadTables then reads
        // the table with the number 0xffffffff
        ACPI_TABLE_HEADER *dsdt;
        step = "the DSDT"; s = AcpiGetTable((char *)ACPI_SIG_DSDT, 1, &dsdt);
        if (ACPI_SUCCESS(s)) AcpiPutTable(dsdt);
    }
    if (ACPI_SUCCESS(s)) { step = "AcpiLoadTables"; s = AcpiLoadTables(); }
    if (ACPI_SUCCESS(s)) { step = "AcpiEnableSubsystem"; s = AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION); }
    if (ACPI_SUCCESS(s)) {
        // tell the firmware we route interrupts through the I/O APIC, before any _INI or _PRT runs
        ACPI_OBJECT arg = { ACPI_TYPE_INTEGER };
        arg.Integer.Value = 1;
        ACPI_OBJECT_LIST args = { 1, &arg };
        AcpiEvaluateObject(NULL, (char *)"\\_PIC", &args, NULL);
        step = "AcpiInitializeObjects"; s = AcpiInitializeObjects(ACPI_FULL_INITIALIZATION);
    }
    if (ACPI_FAILURE(s)) { IOLog("AnathemaACPI: %s: %s\n", step, AcpiFormatException(s)); return false; }
    return true;
}

// Whatever of the PC is missing because there was no memory for it is said in the log: nothing else would show why.
static void noMemory(const char *what, const char *whose = "") { IOLog("AnathemaACPI: no memory for %s%s\n", what, whose); }

bool AnathemaPlatform::publishTables() {
    tables = OSDictionary::withCapacity(24);
    OSDictionary *visible = OSDictionary::withCapacity(24);
    if (!tables || !visible) { OSSafeReleaseNULL(tables); OSSafeReleaseNULL(visible); noMemory("the list of ACPI tables"); return false; }
    ACPI_TABLE_HEADER *h;
    ACPI_STATUS got;
    for (UINT32 i = 0; (got = AcpiGetTableByIndex(i, &h)) != AE_BAD_PARAMETER; i++) {      // that is the end of the list
        if (ACPI_FAILURE(got)) { IOLog("AnathemaACPI: ACPI table %u: %s\n", (unsigned)i, AcpiFormatException(got)); continue; }
        char key[12];
        char sig[5] = { 0 };
        memcpy(sig, h->Signature, 4);
        strlcpy(key, sig, sizeof(key));
        for (int n = 1; tables->getObject(key); n++) snprintf(key, sizeof(key), "%s-%d", sig, n);
        if (OSData *d = OSData::withBytes(h, h->Length)) {
            // IOPCIFamily turns VT-d on when it sees DMAR; there is no interrupt remapping support here
            if (!tables->setObject(key, d) || (strcmp(sig, "DMAR") && !visible->setObject(key, d))) noMemory("ACPI table ", key);
            d->release();
        } else noMemory("ACPI table ", key);
        if (!strcmp(sig, "MCFG") && h->Length >= 60) {
            const uint8_t *e = (const uint8_t *)h + 44;
            uint64_t base; uint16_t segment;
            memcpy(&base, e, 8); memcpy(&segment, e + 8, 2);
            if (!segment) anacpiSetEcam(base, e[10], e[11]);
        }
    }
    if (!setProperty("ACPI Tables", visible)) noMemory("the list of ACPI tables");
    visible->release();
    return true;
}

void AnathemaPlatform::parseMADT(UInt32 *lapics, UInt32 *ncpus) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    bootLapic = b >> 24;
    lapics[0] = bootLapic;
    *ncpus = 1;
    for (int i = 0; i < 16; i++) { overrideGSI[i] = i; overrideFlags[i] = 0; }
    overridden = 0;

    ACPI_TABLE_HEADER *h;
    if (ACPI_FAILURE(AcpiGetTable((char *)"APIC", 1, &h))) return;
    ioapic = new AnathemaIOAPIC;
    if (ioapic && !ioapic->init()) OSSafeReleaseNULL(ioapic);
    const uint8_t *p = (const uint8_t *)h + 44, *end = (const uint8_t *)h + h->Length;
    for (; p + 2 <= end && p[1] >= 2; p += p[1]) {
        uint32_t v, w; uint16_t f;
        if (p[0] == 0) {                        // local APIC
            memcpy(&v, p + 4, 4);
            if ((v & 1) && p[3] != bootLapic && *ncpus < kAnMaxCPUs) lapics[(*ncpus)++] = p[3];
        } else if (p[0] == 9) {                 // local x2APIC
            memcpy(&v, p + 4, 4); memcpy(&w, p + 8, 4);
            if ((w & 1) && v < 255 && v != bootLapic && *ncpus < kAnMaxCPUs) lapics[(*ncpus)++] = v;
        } else if (p[0] == 1 && ioapic) {       // I/O APIC
            memcpy(&v, p + 4, 4); memcpy(&w, p + 8, 4);
            ioapic->addChip(v, w);
        } else if (p[0] == 2 && p[3] < 16) {    // ISA interrupt override
            memcpy(&v, p + 4, 4); memcpy(&f, p + 8, 2);
            overrideGSI[p[3]] = v;
            overrideFlags[p[3]] = anOverrideFlags(f);
            overridden |= 1 << p[3];
        }
    }
}

void AnathemaPlatform::startCPUs() {
    UInt32 lapics[kAnMaxCPUs], ncpus;
    parseMADT(lapics, &ncpus);

    if (ioapic) {
        for (int i = 0; i < 16; i++) if (overrideGSI[i] < kAnIOAPICMaxGSI) ioapic->flags[overrideGSI[i]] = overrideFlags[i];
        if (!ioapic->setUp(this, ioapicName, bootLapic)) IOLog("AnathemaACPI: I/O APIC setup failed\n");
    }

    // Tell the kernel about every processor before initCPUInterruptController: that calls ml_set_max_cpus, which
    // wakes commpage_populate, and it copies machine_info.logical_cpu_max (counted up by ml_processor_register)
    // into the commpage once. Registered afterwards, the commpage said 1 logical CPU with -smp 2, so libdispatch
    // gave every process a one-CPU magazine heap and it faulted past its end on CPU 1 (kernelmanagerd in
    // _dispatch_alloc_continuation_from_heap, at heap base + 8 MiB).
    for (UInt32 i = 0; i < ncpus; i++) {
        processor_t_opaque ignored;
        ml_processor_register(NULL, lapics[i], &ignored, i == 0, FALSE);
    }
    kprintf("AnathemaACPI: registered %u CPUs before ml_set_max_cpus\n", (unsigned)ncpus);

    cpuIC = new AnathemaCPUInterruptController;
    if (!cpuIC || !cpuIC->init() || cpuIC->initCPUInterruptController(ncpus) != kIOReturnSuccess || !cpuIC->attach(this))
        panic("AnathemaACPI: no CPU interrupt controller");
    cpuIC->table = dispatch;
    cpuIC->registerCPUInterruptController();

    // then start them one at a time, boot CPU first
    for (UInt32 i = 0; i < ncpus; i++) {
        IOPlatformDevice *nub = OSTypeAlloc(IOPlatformDevice);  // its constructor is in no KPI set
        AnathemaCPU *cpu = new AnathemaCPU;
        if (!nub || !nub->init() || !cpu || !cpu->init()) panic("AnathemaACPI: no memory for CPUs");
        nub->setName("cpu");
        nub->setProperty("processor-lapic", lapics[i], 32);
        if (!nub->attach(this) || !cpu->attach(nub) || !cpu->start(nub)) panic("AnathemaACPI: CPU %u did not start", (unsigned)i);
        cpu->platform = this;
        cpu->bringUp(cpuIC, lapics[i], i);
    }
    IOLog("AnathemaACPI: %u CPUs, %u I/O APIC inputs\n", (unsigned)ncpus, ioapic ? (unsigned)ioapic->count : 0);
}

extern "C" void anathema_sse_start(void);        // ssealign/trap.c

// The serial number, only when the loader was given a generated identity: the kernel publishes the platform's
// serial from IOPlatformSerialNumber (IOPlatformExpert::publishPlatformUUIDAndSerial), and the x86 base class has no
// parser for the device tree's "serial-number", so it is set here, before NVRAM registration publishes it.
static void publishSerial(IOService *dev) {
    OSData *d = OSDynamicCast(OSData, dev->getProperty("serial-number"));
    char serial[33];
    if (!d || dev->getProperty(kIOPlatformSerialNumberKey)) return;
    if (!anTextFromData((const uint8_t *)d->getBytesNoCopy(), d->getLength(), serial)) {
        IOLog("AnathemaACPI: the device tree's serial-number is malformed; no serial\n");
        return;
    }
    OSString *s = OSString::withCString(serial);
    if (s && dev->setProperty(kIOPlatformSerialNumberKey, s)) IOLog("AnathemaACPI: generated identity: serial number published\n");
    else noMemory("the serial number");
    OSSafeReleaseNULL(s);
}

bool AnathemaPlatform::start(IOService *provider) {
    publishSerial(provider);
    ioapicName = OSSymbol::withCString("io-apic");
    vectorsLock = IOLockAlloc();
    vectorsBeyond = kAnVectors;
    if (!vectorsLock || !ioapicName || !anacpiPCIReady()) {
        if (vectorsLock) { IOLockFree(vectorsLock); vectorsLock = NULL; }
        OSSafeReleaseNULL(ioapicName);
        noMemory("the platform driver");
        return false;
    }
    if (!initACPI()) return false;
    if (!publishTables()) return false;
    if (!super::start(provider)) return false;      // calls configure()
    publishResource("ACPI", this);
    publishResource("IORTC", this);
    startNVRAM();
    startSleep();
    anathema_sse_start();
    return true;
}

// Exported by IOPCIFamily for the platform driver to call: it creates the MSI/MSI-X interrupt controller (and VT-d
// when a DMAR table is published). Without it every PCI device is left on legacy INTx and some do not work at all.
extern bool IOPCIPlatformInitialize(void);

bool AnathemaPlatform::configure(IOService *) {
    startCPUs();
    IOPCIPlatformInitialize();      // before any PCI nub exists
    publishNamespace();
    startEvents();
    return true;
}
const char *AnathemaPlatform::deleteList(void) { return "()"; }
const char *AnathemaPlatform::excludeList(void) { return "()"; }
// On x86 the kernel asks these two for hw.machine (uname -m) and hw.model (hw.product too). Homebrew, configure scripts
// and installers take the architecture from hw.machine, so it has to be the architecture, as on an Intel Mac. Both
// have to be here: IODTPlatformExpert takes the machine name from the device tree's "model" and the model name from its
// "compatible", and ours is "ACPI" (this driver matches on it).
bool AnathemaPlatform::getMachineName(char *name, int max) { strlcpy(name, "x86_64", max); return true; }
// The device tree's "model" is Anathema1,1, or the model of a generated identity (\anathema\xmacid).
bool AnathemaPlatform::getModelName(char *name, int max) {
    IOService *dev = getProvider();
    OSData *m = dev ? OSDynamicCast(OSData, dev->getProperty("model")) : NULL;
    char model[33];
    if (!m || !anTextFromData((const uint8_t *)m->getBytesNoCopy(), m->getLength(), model)) strlcpy(model, "Anathema1,1", sizeof(model));
    strlcpy(name, model, max);
    return true;
}

// ---- the drive macOS starts from ----

// Apple's NVMe driver calls a drive external unless its PCI device has "built-in". The loader's /anathema-start-drive
// says which drive is macOS's own and inside the PC, if one is: pci-path is the number of the root bus, then device and
// function of each bridge on the way and of the drive (crates/anathema-xboot/src/builtin.rs).
static bool isVMD(IOPCIDevice *device) {
    return device->configRead16(kIOPCIConfigVendorID) == 0x8086 && device->configRead32(kIOPCIConfigRevisionID) >> 16 == 0x0104;
}
// A PCI Express port with a slot for plugging while the PC runs (surprise or hot-plug), as port() in builtin.rs tells it.
static bool canBePlugged(IOPCIDevice *bridge) {
    IOByteCount at = 0;
    if (!bridge->extendedFindPCICapability(kIOPCIPCIExpressCapability, &at) || !at) return false;
    return (bridge->configRead16(at + 2) & 0x100) && (bridge->configRead32(at + 0x14) & 0x60);
}
static bool isStartDrive(IOPCIDevice *device) {
    IORegistryEntry *node = IORegistryEntry::fromPath("/anathema-start-drive", gIODTPlane);
    if (!node) return false;
    OSObject *value = node->copyProperty("pci-path");
    node->release();
    OSData *data = OSDynamicCast(OSData, value);
    unsigned at = data ? data->getLength() : 0;
    const uint8_t *path = at ? (const uint8_t *)data->getBytesNoCopy() : NULL;
    bool same = at >= 3 && at % 2;
    bool behindVMD = false, plugged = false;
    while (same && at > 1) {
        at -= 2;
        same = device && device->getDeviceNumber() == path[at] && device->getFunctionNumber() == path[at + 1] &&
               (at > 1 || device->getBusNumber() == path[0]);
        IOService *bus = device ? device->getProvider() : NULL;
        IOService *above = bus ? bus->getProvider() : NULL;
        device = OSDynamicCast(IOPCIDevice, above);
        // the bus behind Intel VMD: its host bridge is on a nub of AnathemaVMD, which is on the VMD's PCI device. Its ports
        // were not looked at by the loader if the firmware keeps them to itself, so it is done here
        for (int i = 0; above && !device && i < 2; i++) {
            above = above->getProvider();
            device = OSDynamicCast(IOPCIDevice, above);
        }
        behindVMD = behindVMD || (device && device != (bus ? bus->getProvider() : NULL));
        if (at > 1 && device && !isVMD(device)) plugged = plugged || canBePlugged(device);
    }
    OSSafeReleaseNULL(value);
    return same && !device && !(behindVMD && plugged);     // the last one was on the root bus
}

// The PC's own network ports: IONetworkInterface takes IOBuiltin from "built-in" on the controller's provider, and only
// a built-in port can be the primary interface, as on an Intel Mac.
static void markBuiltinNetwork(IOPCIDevice *device) {
    if (device->getProperty("built-in")) return;
    uint32_t code = device->configRead32(kIOPCIConfigRevisionID) >> 8;
    if (!anBuiltinNetwork(code, device->getProperty(kIOPCITunnelledKey) != NULL)) return;
    uint8_t one = 1;
    if (OSData *d = OSData::withBytes(&one, 1)) { device->setProperty("built-in", d); d->release(); }
    kprintf("AnathemaACPI: %s (class %06x) is a built-in network port\n", device->getName(), code);
}

// What System Information and About This Mac call a graphics card: "model" on its PCI device. No Apple driver matches
// on it, and one that names its card (AMD's does) writes over it.
static void nameGraphics(IOPCIDevice *device) {
    uint32_t id = device->configRead32(kIOPCIConfigVendorID), rev = device->configRead32(kIOPCIConfigRevisionID);
    if (rev >> 24 != 0x03 || device->getProperty("model")) return;      // display controllers only
    char name[96];
    anGPUName(id, id >> 16, rev, name, sizeof(name));
    if (OSData *d = OSData::withBytes(name, strlen(name) + 1)) { device->setProperty("model", d); d->release(); }
    kprintf("AnathemaACPI: %s is %s\n", device->getName(), name);
}

// the kernel asks for every service just before it looks for a driver
bool AnathemaPlatform::platformAdjustService(IOService *service) {
    IOPCIDevice *device = OSDynamicCast(IOPCIDevice, service);
    if (device) markBuiltinNetwork(device);
    if (device) nameGraphics(device);
    if (device && device->configRead32(kIOPCIConfigRevisionID) >> 8 == 0x010802 && isStartDrive(device)) {
        uint8_t one = 1;
        if (OSData *d = OSData::withBytes(&one, 1)) { device->setProperty("built-in", d); d->release(); }
        kprintf("AnathemaACPI: %s is the drive macOS starts from, built-in\n", device->getName());
    }
    return super::platformAdjustService(service);
}

// ---- device nubs ----

static bool addInterrupt(OSArray *controllers, OSArray *specifiers, const OSSymbol *name, uint32_t gsi, uint32_t flags) {
    uint32_t spec[2] = { gsi, flags };
    OSData *d = OSData::withBytes(spec, sizeof(spec));
    bool done = d && specifiers->setObject(d) && controllers->setObject(name);
    OSSafeReleaseNULL(d);
    return done;        // if not, the two lists no longer fit together: the caller drops them
}

struct Resources { AnathemaPlatform *platform; OSArray *memory, *controllers, *specifiers; bool shortOf; };

// Apple's ACPI platform tags a range of I/O ports with kIOACPIIOSpace (1; memory is kIOACPIMemorySpace, 0), and its
// drivers check that tag before they treat the address as a port: ApplePVPanicISA::start (27.3 KDK) refuses its
// device unless getTag() & 1, so QEMU's pvpanic (QEMU0001, port 0x505) found no driver without it.
enum { kAnaACPIMemorySpace = 0, kAnaACPIIOSpace = 1 };

static void addRange(Resources *r, uint64_t base, uint64_t len, bool io = false) {
    if (!len) return;
    IODeviceMemory *m = IODeviceMemory::withRange(base, len);
    if (m) m->setTag(io ? kAnaACPIIOSpace : kAnaACPIMemorySpace);
    if (!m || !r->memory->setObject(m)) r->shortOf = true;      // drivers take their ranges by number: one may not be left out
    OSSafeReleaseNULL(m);
}

static void addIRQ(Resources *r, uint32_t irq, bool isa, uint32_t flags) {
    uint32_t gsi = irq;
    if (isa) {
        AnathemaPlatform *p = r->platform;
        AnInterrupt i = anISAInterrupt(irq, (uint8_t)flags, p->overridden, p->overrideGSI, p->overrideFlags);
        gsi = i.gsi;
        flags = i.flags;
    }
    if (!r->platform->ioapic || gsi >= kAnIOAPICMaxGSI) return;
    r->platform->ioapic->flags[gsi] = flags;
    if (!addInterrupt(r->controllers, r->specifiers, r->platform->ioapicName, gsi, flags)) r->shortOf = true;
}

static ACPI_STATUS addResource(ACPI_RESOURCE *res, void *context) {
    Resources *r = (Resources *)context;
    ACPI_RESOURCE_ADDRESS64 a;
    switch (res->Type) {
    case ACPI_RESOURCE_TYPE_IO:           addRange(r, res->Data.Io.Minimum, res->Data.Io.AddressLength, true); break;
    case ACPI_RESOURCE_TYPE_FIXED_IO:     addRange(r, res->Data.FixedIo.Address, res->Data.FixedIo.AddressLength, true); break;
    case ACPI_RESOURCE_TYPE_MEMORY32:     addRange(r, res->Data.Memory32.Minimum, res->Data.Memory32.AddressLength); break;
    case ACPI_RESOURCE_TYPE_FIXED_MEMORY32:
        addRange(r, res->Data.FixedMemory32.Address, res->Data.FixedMemory32.AddressLength); break;
    case ACPI_RESOURCE_TYPE_IRQ:
        for (int i = 0; i < res->Data.Irq.InterruptCount; i++)
            addIRQ(r, res->Data.Irq.Interrupts[i], true, (res->Data.Irq.Triggering == ACPI_LEVEL_SENSITIVE ? 1 : 0) |
                                                          (res->Data.Irq.Polarity == ACPI_ACTIVE_LOW ? 2 : 0));
        break;
    case ACPI_RESOURCE_TYPE_EXTENDED_IRQ:
        for (int i = 0; i < res->Data.ExtendedIrq.InterruptCount; i++)
            addIRQ(r, res->Data.ExtendedIrq.Interrupts[i], false,
                   (res->Data.ExtendedIrq.Triggering == ACPI_LEVEL_SENSITIVE ? 1 : 0) |
                   (res->Data.ExtendedIrq.Polarity == ACPI_ACTIVE_LOW ? 2 : 0));
        break;
    case ACPI_RESOURCE_TYPE_ADDRESS16: case ACPI_RESOURCE_TYPE_ADDRESS32: case ACPI_RESOURCE_TYPE_ADDRESS64:
        if (ACPI_SUCCESS(AcpiResourceToAddress64(res, &a)) && a.ResourceType != ACPI_BUS_NUMBER_RANGE &&
            a.ProducerConsumer == ACPI_CONSUMER)
            addRange(r, a.Address.Minimum, a.Address.AddressLength, a.ResourceType == ACPI_IO_RANGE);
        break;
    default: break;
    }
    return AE_OK;
}

// A device is published whole or not at all: without its name no driver finds it, and with half of its ranges a driver
// would take the wrong one.
static IOACPIPlatformDevice *makeNub(AnathemaPlatform *platform, ACPI_HANDLE handle) {
    ACPI_DEVICE_INFO *info;
    ACPI_STATUS got = AcpiGetObjectInfo(handle, &info);
    if (ACPI_FAILURE(got)) { IOLog("AnathemaACPI: a device is left out: %s\n", AcpiFormatException(got)); return NULL; }
    char name[5] = { 0 };
    memcpy(name, &info->Name, 4);
    for (int i = 3; i > 0 && name[i] == '_'; i--) name[i] = 0;

    IOACPIPlatformDevice *nub = new IOACPIPlatformDevice;
    OSDictionary *props = OSDictionary::withCapacity(8);
    if (!nub || !props || !nub->init(platform, handle, props)) { OSSafeReleaseNULL(nub); OSSafeReleaseNULL(props); ACPI_FREE(info); noMemory("the ACPI device ", name); return NULL; }
    props->release();
    bool whole = true;
    nub->setName(name);

    const char *hid = (info->Valid & ACPI_VALID_HID) ? info->HardwareId.String : NULL;
    const char *primary = hid ? hid : name;
    if (OSData *d = OSData::withBytes(primary, strlen(primary) + 1)) { whole = nub->setProperty("name", d) && whole; d->release(); } else whole = false;
    if (OSData *d = OSData::withCapacity(32)) {
        if (hid) whole = d->appendBytes(hid, strlen(hid) + 1) && whole;
        if (info->Valid & ACPI_VALID_CID)
            for (UINT32 i = 0; i < info->CompatibleIdList.Count; i++)
                whole = d->appendBytes(info->CompatibleIdList.Ids[i].String, strlen(info->CompatibleIdList.Ids[i].String) + 1) && whole;
        if (d->getLength()) whole = nub->setProperty("compatible", d) && whole;
        d->release();
    } else whole = false;
    if (hid) {
        OSString *s = OSString::withCString(hid);
        whole = s && nub->setProperty(gIOACPIHardwareIDKey, s) && whole;
        OSSafeReleaseNULL(s);
    }
    char location[24] = { 0 };
    if (info->Valid & ACPI_VALID_ADR) {
        whole = nub->setProperty("_ADR", info->Address, 64) && whole;
        snprintf(location, sizeof(location), "%llx", (unsigned long long)info->Address);
    }
    if (info->Valid & ACPI_VALID_UID) {
        OSString *s = OSString::withCString(info->UniqueId.String);
        whole = s && nub->setProperty(gIOACPIUniqueIDKey, s) && whole;
        OSSafeReleaseNULL(s);
        if (!location[0]) strlcpy(location, info->UniqueId.String, sizeof(location));
    }
    if (location[0]) nub->setLocation(location);
    ACPI_FREE(info);

    Resources r = { platform, OSArray::withCapacity(4), OSArray::withCapacity(2), OSArray::withCapacity(2), false };
    whole = whole && r.memory && r.controllers && r.specifiers &&
            AcpiWalkResources(handle, (char *)"_CRS", addResource, &r) != AE_NO_MEMORY && !r.shortOf;
    // the PCI root's windows are the bridge's business, not device registers
    if (whole && r.memory->getCount()) nub->setDeviceMemory(r.memory);
    if (whole && r.controllers->getCount())
        whole = nub->setProperty(gIOInterruptControllersKey, r.controllers) && nub->setProperty(gIOInterruptSpecifiersKey, r.specifiers);
    OSSafeReleaseNULL(r.memory); OSSafeReleaseNULL(r.controllers); OSSafeReleaseNULL(r.specifiers);
    if (!whole) { noMemory("the ACPI device ", name); nub->release(); return NULL; }
    return nub;
}

static void walk(AnathemaPlatform *platform, ACPI_HANDLE parent, IORegistryEntry *parentEntry, IORegistryEntry *dtParent, unsigned depth) {
    ACPI_HANDLE child = NULL;
    while (depth < 16 && ACPI_SUCCESS(AcpiGetNextObject(ACPI_TYPE_ANY, parent, child, &child))) {
        ACPI_OBJECT_TYPE type;
        if (ACPI_FAILURE(AcpiGetType(child, &type))) continue;
        if (type != ACPI_TYPE_DEVICE) { walk(platform, child, parentEntry, dtParent, depth + 1); continue; }   // e.g. \_SB scope
        UInt64 status = 0x0f;
        ACPI_OBJECT value;
        ACPI_BUFFER buffer = { sizeof(value), &value };
        ACPI_STATUS asked = AcpiEvaluateObjectTyped(child, (char *)"_STA", NULL, &buffer, ACPI_TYPE_INTEGER);
        if (ACPI_SUCCESS(asked)) status = value.Integer.Value;
        else if (asked == AE_NO_MEMORY) { noMemory("asking whether an ACPI device is there"); continue; }
        if (!(status & (ACPI_STA_DEVICE_PRESENT | ACPI_STA_DEVICE_FUNCTIONING))) continue;
        if (!(status & ACPI_STA_DEVICE_PRESENT)) { walk(platform, child, parentEntry, dtParent, depth + 1); continue; }
        IOACPIPlatformDevice *nub = makeNub(platform, child);
        if (!nub) continue;
        bool placed = nub->attachToParent(parentEntry, gIOACPIPlane);
        AnathemaPlatform::prepareEvents(child, nub);
        // also in the device tree plane, as Apple's ACPI platform does (with \_SB left out, so PCI0@0 sits under the
        // root): IOPCIFamily hangs the PCI devices under the root bridge's node in that plane, and without a parent
        // there no IODeviceTree path resolves. diskarbitrationd builds every disk's bus path that way and refused
        // to create any disk ("unable to create disk"), so diskutil and the Finder saw none and nothing mounted.
        bool scope = !strcmp(nub->getName(), "_SB");
        if (!scope && dtParent) placed = nub->attachToParent(dtParent, gIODTPlane) && placed;
        if (nub->attach(platform)) nub->registerService(); else placed = false;
        if (!placed) noMemory("the registry entry of ", nub->getName());
        walk(platform, child, nub, scope ? dtParent : nub, depth + 1);
        nub->release();
    }
}

void AnathemaPlatform::publishNamespace() {
    IORegistryEntry *dtRoot = IORegistryEntry::fromPath("/", gIODTPlane);
    if (!dtRoot) IOLog("AnathemaACPI: no device tree root, ACPI devices stay out of the IODeviceTree plane\n");
    walk(this, ACPI_ROOT_OBJECT, IORegistryEntry::getRegistryRoot(), dtRoot, 0);
    OSSafeReleaseNULL(dtRoot);
}

// ---- interrupts ----

IOReturn AnathemaPlatform::registerInterruptController(OSSymbol *name, IOInterruptController *ic) {
    OSNumber *base = OSDynamicCast(OSNumber, ic->getProperty("Base Vector Number"));
    OSNumber *count = OSDynamicCast(OSNumber, ic->getProperty("Vector Count"));
    UInt32 first = base ? base->unsigned32BitValue() : 0, n = count ? count->unsigned32BitValue() : 0;
    UInt32 asked = first;
    IOLockLock(vectorsLock);
    AnVectorVerdict verdict = anClaimVectors(dispatch, (uint32_t)kAnVectors, &vectorsBeyond, ic, &first, n);
    IOLockUnlock(vectorsLock);
    if (verdict == kAnVectorsRefused) {
        IOLog("AnathemaACPI: interrupt controller %s refused: it wants numbers 0x%x to 0x%x, and others have some of them\n",
              name->getCStringNoCopy(), (unsigned)asked, (unsigned)(asked + n - 1));
        return kIOReturnNoResources;
    }
    if (verdict != kAnVectorsGiven)
        IOLog("AnathemaACPI: interrupt controller %s has numbers 0x%x to 0x%x, %s\n", name->getCStringNoCopy(),
              (unsigned)first, (unsigned)(first + n - 1), verdict == kAnVectorsMoved ?
              "after the processors' own, which are taken" : "which were given out before (no processor has them)");
    if (first != asked) ic->setProperty("Base Vector Number", first, 32);     // it reads its numbers there
    return super::registerInterruptController(name, ic);
}

// `bus`: the namespace node whose _PRT is asked, a host bridge or a PCI-to-PCI bridge
IOReturn AnathemaPlatform::routePCIInterrupt(void *bus, UInt32 device, UInt32 pin, UInt32 *vector) {
    ACPI_BUFFER prt = { ACPI_ALLOCATE_BUFFER, NULL };
    ACPI_STATUS got = AcpiGetIrqRoutingTable(bus, &prt);
    if (ACPI_FAILURE(got)) return got == AE_NO_MEMORY ? kIOReturnNoMemory : kIOReturnNotFound;
    IOReturn result = kIOReturnNotFound;
    for (ACPI_PCI_ROUTING_TABLE *e = (ACPI_PCI_ROUTING_TABLE *)prt.Pointer; e->Length;
         e = (ACPI_PCI_ROUTING_TABLE *)((uint8_t *)e + e->Length)) {
        if ((e->Address >> 16) != device || e->Pin != pin) continue;
        uint32_t gsi = e->SourceIndex, flags = 3;      // PCI: level, active low
        if (e->Source[0]) {                             // routed through a link device
            ACPI_HANDLE link;
            ACPI_BUFFER crs = { ACPI_ALLOCATE_BUFFER, NULL };
            if (ACPI_FAILURE(got = AcpiGetHandle(bus, e->Source, &link)) ||
                ACPI_FAILURE(got = AcpiGetCurrentResources(link, &crs))) {
                if (got == AE_NO_MEMORY) result = kIOReturnNoMemory;
                break;
            }
            anacpiUsesLink(link);
            ACPI_RESOURCE *r = (ACPI_RESOURCE *)crs.Pointer;
            gsi = 0xffffffff;
            if (r->Type == ACPI_RESOURCE_TYPE_IRQ && r->Data.Irq.InterruptCount) {
                gsi = r->Data.Irq.Interrupts[0];
                flags = (r->Data.Irq.Triggering == ACPI_LEVEL_SENSITIVE) | (r->Data.Irq.Polarity == ACPI_ACTIVE_LOW) << 1;
            } else if (r->Type == ACPI_RESOURCE_TYPE_EXTENDED_IRQ && r->Data.ExtendedIrq.InterruptCount) {
                gsi = r->Data.ExtendedIrq.Interrupts[0];
                flags = (r->Data.ExtendedIrq.Triggering == ACPI_LEVEL_SENSITIVE) | (r->Data.ExtendedIrq.Polarity == ACPI_ACTIVE_LOW) << 1;
            }
            AcpiOsFree(crs.Pointer);
        }
        if (gsi < kAnIOAPICMaxGSI) {
            ioapic->flags[gsi] = flags;
            *vector = gsi;
            result = kIOReturnSuccess;
        }
        break;
    }
    AcpiOsFree(prt.Pointer);
    return result;
}

// The namespace node of a PCI device: the child with its _ADR, below the node of the bridge above it, or of the root.
// Without memory to look (*shortOf) nobody knows whether it has one.
static ACPI_HANDLE pciNode(IOService *service, bool *shortOf) {
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, service);
    if (!pci) {
        IOACPIPlatformDevice *root = OSDynamicCast(IOACPIPlatformDevice, service);
        return root ? (ACPI_HANDLE)root->getDeviceHandle() : NULL;
    }
    ACPI_HANDLE parent = pciNode(pci->getProvider() ? pci->getProvider()->getProvider() : NULL, shortOf), child = NULL;
    UInt64 address = (UInt64)pci->getDeviceNumber() << 16 | pci->getFunctionNumber();
    while (parent && ACPI_SUCCESS(AcpiGetNextObject(ACPI_TYPE_DEVICE, parent, child, &child))) {
        ACPI_DEVICE_INFO *info;
        ACPI_STATUS got = AcpiGetObjectInfo(child, &info);
        if (got == AE_NO_MEMORY) *shortOf = true;
        if (ACPI_FAILURE(got)) continue;
        bool found = (info->Valid & ACPI_VALID_ADR) && info->Address == address;
        ACPI_FREE(info);
        if (found) return child;
    }
    return NULL;
}

// The bridge's own _PRT comes first, as the PCI Firmware Specification says and AMD's firmware needs: there the pins of
// what sits behind a bridge do not follow the usual swizzle. Only without an entry does the search go up to the next bus.
IOReturn AnathemaPlatform::resolvePCIInterrupt(IOService *provider, UInt32 device, UInt32 pin, UInt32 *vector) {
    if (!ioapic) return kIOReturnUnsupported;
    while (provider) {
        bool shortOf = false;
        ACPI_HANDLE bus = pciNode(provider, &shortOf);
        if (!bus && shortOf) return kIOReturnNoMemory;      // the bus above would answer, with another device's interrupt
        IOReturn result = bus ? routePCIInterrupt(bus, device, pin, vector) : kIOReturnNotFound;
        IOPCIDevice *bridge = OSDynamicCast(IOPCIDevice, provider);
        if (result == kIOReturnSuccess || result == kIOReturnNoMemory || !bridge) return result;
        pin = (pin + device) & 3;
        device = bridge->getDeviceNumber();
        provider = bridge->getProvider() ? bridge->getProvider()->getProvider() : NULL;
    }
    return kIOReturnUnsupported;
}

IOReturn AnathemaPlatform::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) {
    if (name->isEqualTo("ResolvePCIInterrupt"))
        return resolvePCIInterrupt((IOService *)p1, (UInt32)(uintptr_t)p2, (UInt32)(uintptr_t)p3, (UInt32 *)p4);
    if (name->isEqualTo("SetDeviceInterrupts")) {
        IOService *device = (IOService *)p1;
        UInt32 *vectors = (UInt32 *)p2, n = (UInt32)(uintptr_t)p3;
        OSArray *controllers = OSArray::withCapacity(n), *specifiers = OSArray::withCapacity(n);
        bool done = controllers && specifiers;
        for (UInt32 i = 0; done && i < n; i++)
            if (vectors[i] < kAnIOAPICMaxGSI) done = addInterrupt(controllers, specifiers, ioapicName, vectors[i], ioapic->flags[vectors[i]]);
        if (done && !(device->setProperty(gIOInterruptControllersKey, controllers) && device->setProperty(gIOInterruptSpecifiersKey, specifiers))) {
            device->removeProperty(gIOInterruptControllersKey);     // both or neither
            device->removeProperty(gIOInterruptSpecifiersKey);
            done = false;
        }
        OSSafeReleaseNULL(controllers); OSSafeReleaseNULL(specifiers);
        if (!done) noMemory("the interrupts of ", device->getName());
        return done ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    if (name->isEqualTo("GetMessagedInterruptAddress")) {
        UInt32 vector = (UInt32)(uintptr_t)p3, *out = (UInt32 *)p4;
        if (vector > 0xff) return kIOReturnNoResources;     // one destination CPU, so one page of vectors
        out[0] = 0xfee00000 | bootLapic << 12;
        out[1] = 0;
        out[2] = vector | 0x4000;
        return kIOReturnSuccess;
    }
    // the root domain asks before its first sleep; an error keeps the machine awake
    if (name->isEqualTo("IOPMSetSleepSupported")) return anacpiCanSleep() ? kIOReturnSuccess : kIOReturnNotReady;
    return super::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

SInt32 AnathemaPlatform::installDeviceInterruptForFixedEvent(IOService *, UInt32) { return -1; }
SInt32 AnathemaPlatform::installDeviceInterruptForGPE(IOService *, UInt32, void *, IOOptionBits) { return -1; }

// ---- methods and tables ----

// NULL for what has no counterpart (a reference), and with *shortOf when there was no memory.
static OSObject *toOS(const ACPI_OBJECT *o, bool *shortOf) {
    OSObject *made = NULL;
    switch (o->Type) {
    case ACPI_TYPE_INTEGER: made = OSNumber::withNumber(o->Integer.Value, 64); break;
    case ACPI_TYPE_STRING:  made = OSString::withCString(o->String.Pointer); break;
    case ACPI_TYPE_BUFFER:  made = OSData::withBytes(o->Buffer.Pointer, o->Buffer.Length); break;
    case ACPI_TYPE_PACKAGE: {
        OSArray *a = OSArray::withCapacity(o->Package.Count ? o->Package.Count : 1);
        for (UINT32 i = 0; a && i < o->Package.Count; i++) {
            OSObject *e = toOS(&o->Package.Elements[i], shortOf);
            if (!e && !*shortOf) e = OSNumber::withNumber(0ULL, 64);        // keep the indices of the package
            if (!e || !a->setObject(e)) { OSSafeReleaseNULL(e); a->release(); a = NULL; break; }
            e->release();
        }
        made = a;
        break;
    }
    default: return NULL;
    }
    if (!made) *shortOf = true;
    return made;
}

IOReturn AnathemaPlatform::validateObject(IOACPIPlatformDevice *device, const char *name) {
    ACPI_HANDLE h;
    return ACPI_SUCCESS(AcpiGetHandle((ACPI_HANDLE)device->getDeviceHandle(), (char *)name, &h)) ? kIOReturnSuccess : kIOReturnNotFound;
}
IOReturn AnathemaPlatform::validateObject(IOACPIPlatformDevice *device, const OSSymbol *name) {
    return validateObject(device, name->getCStringNoCopy());
}

// `elements` is the storage for packages (OSArray), of which `left` remain. A _DSM's last argument is one, mostly empty.
static bool fromOS(OSObject *param, ACPI_OBJECT *o, ACPI_OBJECT *&elements, unsigned &left) {
    if (OSNumber *n = OSDynamicCast(OSNumber, param)) {
        o->Type = ACPI_TYPE_INTEGER; o->Integer.Value = n->unsigned64BitValue();
    } else if (OSString *s = OSDynamicCast(OSString, param)) {
        o->Type = ACPI_TYPE_STRING; o->String.Length = s->getLength(); o->String.Pointer = (char *)s->getCStringNoCopy();
    } else if (OSData *d = OSDynamicCast(OSData, param)) {
        o->Type = ACPI_TYPE_BUFFER; o->Buffer.Length = d->getLength(); o->Buffer.Pointer = (UINT8 *)d->getBytesNoCopy();
    } else if (OSArray *a = OSDynamicCast(OSArray, param)) {
        unsigned count = a->getCount();
        if (count > left) return false;
        o->Type = ACPI_TYPE_PACKAGE; o->Package.Count = count; o->Package.Elements = elements;
        ACPI_OBJECT *mine = elements;
        elements += count; left -= count;
        for (unsigned i = 0; i < count; i++)
            if (!fromOS(a->getObject(i), &mine[i], elements, left)) return false;
    } else {
        return false;
    }
    return true;
}

IOReturn AnathemaPlatform::evaluateObject(IOACPIPlatformDevice *device, const char *name, OSObject **result,
                                          OSObject *params[], IOItemCount nparams, IOOptionBits) {
    ACPI_OBJECT in[7], elements[16], *next = elements;
    unsigned left = 16;
    if (nparams > 7) return kIOReturnBadArgument;
    for (IOItemCount i = 0; i < nparams; i++)
        if (!fromOS(params[i], &in[i], next, left)) return kIOReturnBadArgument;
    ACPI_OBJECT_LIST args = { nparams, in };
    ACPI_BUFFER out = { ACPI_ALLOCATE_BUFFER, NULL };
    ACPI_STATUS s = AcpiEvaluateObject((ACPI_HANDLE)device->getDeviceHandle(), (char *)name, &args, &out);
    if (result) *result = NULL;
    if (ACPI_FAILURE(s)) return s == AE_NOT_FOUND ? kIOReturnNotFound : s == AE_NO_MEMORY ? kIOReturnNoMemory : kIOReturnError;
    bool shortOf = false;
    if (result && out.Pointer) *result = toOS((ACPI_OBJECT *)out.Pointer, &shortOf);
    if (out.Pointer) AcpiOsFree(out.Pointer);
    return shortOf ? kIOReturnNoMemory : kIOReturnSuccess;     // not "yes" without an answer
}
IOReturn AnathemaPlatform::evaluateObject(IOACPIPlatformDevice *device, const OSSymbol *name, OSObject **result,
                                          OSObject *params[], IOItemCount nparams, IOOptionBits options) {
    return evaluateObject(device, name->getCStringNoCopy(), result, params, nparams, options);
}

const OSData *AnathemaPlatform::getACPITableData(const char *name, UInt32 instance) {
    char key[12];
    if (instance) snprintf(key, sizeof(key), "%.4s-%u", name, (unsigned)instance);
    else strlcpy(key, name, 5);
    return tables ? OSDynamicCast(OSData, tables->getObject(key)) : NULL;
}

IOReturn AnathemaPlatform::acquireGlobalLock(IOService *, UInt32 *token, const mach_timespec_t *timeout) {
    UINT16 ms = timeout ? timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000 : ACPI_WAIT_FOREVER;
    UINT32 handle;
    if (ACPI_FAILURE(AcpiAcquireGlobalLock(ms, &handle))) return kIOReturnTimeout;
    *token = handle;
    return kIOReturnSuccess;
}
void AnathemaPlatform::releaseGlobalLock(IOService *, UInt32 token) { AcpiReleaseGlobalLock(token); }

// ---- address spaces ----

// never freed, a call may still be under way when its owner takes it back; used again for the next owner
struct SpaceHandler { IOACPIAddressSpaceHandler handler; void *context; ACPI_HANDLE node; IOACPIAddressSpaceID space; volatile UInt32 busy; SpaceHandler *next; };
static SpaceHandler *gSpaces;

static ACPI_STATUS spaceTrampoline(UINT32 function, ACPI_PHYSICAL_ADDRESS address, UINT32 width, UINT64 *value,
                                   void *context, void *) {
    SpaceHandler *h = (SpaceHandler *)context;
    IOACPIAddress a;
    a.addr64 = address;
    IOReturn r = h->handler(function == ACPI_WRITE ? kIOACPIAddressSpaceOpWrite : kIOACPIAddressSpaceOpRead,
                            a, value, width, 0, h->context);
    return r == kIOReturnSuccess ? AE_OK : AE_ERROR;
}

IOReturn AnathemaPlatform::registerAddressSpaceHandler(IOACPIPlatformDevice *device, IOACPIAddressSpaceID space,
                                                       IOACPIAddressSpaceHandler handler, void *context, IOOptionBits) {
    SpaceHandler *h = gSpaces;
    while (h && !OSCompareAndSwap(0, 1, &h->busy)) h = h->next;
    if (!h) {
        if (!(h = IONew(SpaceHandler, 1))) return kIOReturnNoMemory;
        h->busy = 1;
        do h->next = gSpaces; while (!OSCompareAndSwapPtr(h->next, h, (void *volatile *)&gSpaces));
    }
    ACPI_HANDLE node = device ? (ACPI_HANDLE)device->getDeviceHandle() : ACPI_ROOT_OBJECT;
    h->handler = handler; h->context = context; h->node = node; h->space = space;
    const ACPI_STATUS s = AcpiInstallAddressSpaceHandler(node, space, spaceTrampoline, NULL, h);
    if (ACPI_FAILURE(s)) {
        h->busy = 0;
        return s == AE_NO_MEMORY ? kIOReturnNoMemory : kIOReturnError;
    }
    return kIOReturnSuccess;
}
void AnathemaPlatform::unregisterAddressSpaceHandler(IOACPIPlatformDevice *device, IOACPIAddressSpaceID space,
                                                     IOACPIAddressSpaceHandler, IOOptionBits) {
    ACPI_HANDLE node = device ? (ACPI_HANDLE)device->getDeviceHandle() : ACPI_ROOT_OBJECT;
    if (ACPI_FAILURE(AcpiRemoveAddressSpaceHandler(node, space, spaceTrampoline))) return;
    for (SpaceHandler *h = gSpaces; h; h = h->next)
        if (h->busy && h->node == node && h->space == space) { h->busy = 0; break; }
}

IOReturn AnathemaPlatform::readAddressSpace(UInt64 *value, IOACPIAddressSpaceID space, IOACPIAddress address,
                                            UInt32 width, UInt32, IOOptionBits) {
    UINT32 v32;
    switch (space) {
    case kIOACPIAddressSpaceIDSystemMemory:
        return ACPI_SUCCESS(AcpiOsReadMemory(address.addr64, value, width)) ? kIOReturnSuccess : kIOReturnError;
    case kIOACPIAddressSpaceIDSystemIO:
        AcpiOsReadPort(address.addr64, &v32, width); *value = v32; return kIOReturnSuccess;
    case kIOACPIAddressSpaceIDPCIConfiguration:
        *value = anacpiConfigRead(address.pci.bus, address.pci.device, address.pci.function, address.pci.offset, width);
        return kIOReturnSuccess;
    default: return kIOReturnUnsupported;
    }
}
IOReturn AnathemaPlatform::writeAddressSpace(UInt64 value, IOACPIAddressSpaceID space, IOACPIAddress address,
                                             UInt32 width, UInt32, IOOptionBits) {
    switch (space) {
    case kIOACPIAddressSpaceIDSystemMemory:
        return ACPI_SUCCESS(AcpiOsWriteMemory(address.addr64, value, width)) ? kIOReturnSuccess : kIOReturnError;
    case kIOACPIAddressSpaceIDSystemIO:
        AcpiOsWritePort(address.addr64, value, width); return kIOReturnSuccess;
    case kIOACPIAddressSpaceIDPCIConfiguration:
        anacpiConfigWrite(address.pci.bus, address.pci.device, address.pci.function, address.pci.offset, value, width);
        return kIOReturnSuccess;
    default: return kIOReturnUnsupported;
    }
}

// ---- power ----

// The power tree has to follow the device tree. The base class makes every driver a child of the root domain, so a
// controller never hears from its own ports and stays off (USB found no devices).
void AnathemaPlatform::PMRegisterDevice(IOService *nub, IOService *device) {
    for (IOService *parent = nub; parent; parent = parent->getProvider())
        if (parent != device && parent->inPlane(gIOPowerPlane) && parent->addPowerChild(device) == IOPMNoErr) return;
    super::PMRegisterDevice(nub, device);
}

IOReturn AnathemaPlatform::setDevicePowerState(IOACPIPlatformDevice *device, UInt32 state) {
    static const char *method[] = { "_PS0", "_PS1", "_PS2", "_PS3" };
    ACPI_HANDLE handle = (ACPI_HANDLE)device->getDeviceHandle(), found;
    ACPI_STATUS status = AE_OK;
    // looked up first: a method that uses a name nobody has fails with AE_NOT_FOUND too
    switch (devicePower(state, [&](unsigned s) { return ACPI_SUCCESS(AcpiGetHandle(handle, (char *)method[s], &found)); },
                        [&](unsigned s) { status = AcpiEvaluateObject(handle, (char *)method[s], NULL, NULL); return ACPI_SUCCESS(status); })) {
        case kPowerDone: return kIOReturnSuccess;
        case kPowerNoSuchState: return kIOReturnBadArgument;
        case kPowerUnsupported: return kIOReturnUnsupported;
        case kPowerFailed: break;
    }
    IOLog("AnathemaACPI: %s of %s failed: %s\n", method[state], device->getName(), AcpiFormatException(status));
    return kIOReturnIOError;
}
IOReturn AnathemaPlatform::getDevicePowerState(IOACPIPlatformDevice *device, UInt32 *state) {
    UInt32 v = 0;
    *state = device->evaluateInteger("_PSC", &v) == kIOReturnSuccess ? v : 0;
    return kIOReturnSuccess;
}

int AnathemaPlatform::haltRestart(unsigned int type) {
    if (type == kPERestartCPU) {
        AcpiReset();
        out8(0xcf9, 0x06);
    } else if (type == kPEHaltCPU || type == kPEUPSDelayHaltCPU) {
        if (ACPI_SUCCESS(AcpiEnterSleepStatePrep(ACPI_STATE_S5))) {
            __asm__ volatile("cli");
            AcpiEnterSleepState(ACPI_STATE_S5);
        }
    }
    return -1;
}

// ---- real time clock (CMOS), UTC ----

static uint8_t cmos(uint8_t reg) { out8(0x70, reg); return in8(0x71); }
static void cmosWrite(uint8_t reg, uint8_t v) { out8(0x70, reg); out8(0x71, v); }

// days since 1970-01-01 of a proleptic Gregorian date
static long daysFromCivil(long y, unsigned m, unsigned d) {
    y -= m <= 2;
    long era = y / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

long AnathemaPlatform::getGMTTimeOfDay(void) {
    uint8_t t[6], again[6];
    static const uint8_t regs[6] = { 0, 2, 4, 7, 8, 9 };
    for (int tries = 0; tries < 5; tries++) {
        for (int n = 0; n < 100000 && (cmos(0x0a) & 0x80); n++) ;
        for (int i = 0; i < 6; i++) t[i] = cmos(regs[i]);
        for (int i = 0; i < 6; i++) again[i] = cmos(regs[i]);
        if (!memcmp(t, again, 6)) break;
    }
    uint8_t b = cmos(0x0b);
    bool pm = t[2] & 0x80;
    t[2] &= 0x7f;
    if (!(b & 4)) for (int i = 0; i < 6; i++) t[i] = (t[i] & 0x0f) + (t[i] >> 4) * 10;
    if (!(b & 2)) t[2] = (t[2] % 12) + (pm ? 12 : 0);
    return daysFromCivil(2000 + t[5], t[4], t[3]) * 86400 + t[2] * 3600 + t[1] * 60 + t[0];
}

void AnathemaPlatform::setGMTTimeOfDay(long secs) {
    long days = secs / 86400, rest = secs % 86400, z = days + 719468;
    long era = z / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9);
    long y = (long)yoe + era * 400 + (m <= 2);
    uint8_t b = cmos(0x0b);
    uint8_t v[6] = { (uint8_t)(rest % 60), (uint8_t)(rest / 60 % 60), (uint8_t)(rest / 3600), (uint8_t)d, (uint8_t)m, (uint8_t)(y % 100) };
    if (!(b & 4)) for (int i = 0; i < 6; i++) v[i] = ((v[i] / 10) << 4) | (v[i] % 10);
    static const uint8_t regs[6] = { 0, 2, 4, 7, 8, 9 };
    cmosWrite(0x0b, b | 0x80);
    for (int i = 0; i < 6; i++) cmosWrite(regs[i], v[i]);
    cmosWrite(0x0b, b | 0x02);      // 24 hour from now on
}

long anacpiSeconds(long year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second) {
    return daysFromCivil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second;
}

// The alarm compares the time of day, and the day of the month where the FADT names a register for it: without one it
// holds less than a day, with one less than 28 days (then the day of the month is unambiguous).
bool anacpiSetAlarm(long at, long now, uint8_t dayRegister, uint8_t monthRegister) {
    if (at <= now || at - now >= (dayRegister ? 28 : 1) * 86400L - 60) return false;
    long rest = at % 86400, era, z = at / 86400 + 719468;
    era = z / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint8_t b = cmos(0x0b);
    uint8_t v[5] = { (uint8_t)(rest % 60), (uint8_t)(rest / 60 % 60), (uint8_t)(rest / 3600),
                     (uint8_t)(doy - (153 * mp + 2) / 5 + 1), (uint8_t)(mp + (mp < 10 ? 3 : -9)) };
    bool pm = false;
    if (!(b & 2)) { pm = v[2] >= 12; v[2] = v[2] % 12 ? v[2] % 12 : 12; }      // a 12 hour clock
    if (!(b & 4)) for (int i = 0; i < 5; i++) v[i] = ((v[i] / 10) << 4) | (v[i] % 10);
    if (pm) v[2] |= 0x80;
    cmosWrite(0x0b, b & ~0x20);
    cmos(0x0c);                         // reading it drops an old alarm
    cmosWrite(1, v[0]); cmosWrite(3, v[1]); cmosWrite(5, v[2]);
    if (dayRegister) cmosWrite(dayRegister, v[3]);
    if (monthRegister) cmosWrite(monthRegister, v[4]);
    cmosWrite(0x0b, (b & ~0x50) | 0x20);
    return true;
}
bool anacpiClearAlarm(void) {
    cmosWrite(0x0b, cmos(0x0b) & ~0x20);
    return cmos(0x0c) & 0x20;
}

// The firmware's S3 resume may leave the old interrupt controllers open; interrupts come through the I/O APIC only.
void anacpiMaskPIC(void) { out8(0x21, 0xff); out8(0xa1, 0xff); }
