/* AnathemaACPIPlatform without memory (fault case 8): platform.cpp, osl.cpp and events.cpp themselves on ACPICA itself, a
 * PC of two processors with a few devices in its DSDT, everything asked for refused in turn. Two parts:
 *  - the start, a process for each place (ACPICA starts once). It may refuse, and it may stop with a panic where there
 *    are no processors without the memory. If it says yes and something of the PC is missing, the log has to tell.
 *  - the calls drivers make while macOS runs: an error or the right answer, nothing left behind, and right the next time. */
#include <sanitizer/lsan_interface.h>
#include "../test_nomem.h"
#include <algorithm>
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>

// ---------------------------------------------------------------- what this driver uses of IOKit beyond test_iokit.h
typedef int32_t SInt32; typedef uint16_t UInt16; typedef unsigned long long UInt64; typedef int boolean_t, kern_return_t;
typedef uintptr_t vm_offset_t, IOVirtualAddress; typedef size_t IOByteCount; typedef void *task_t, *vm_map_t; typedef uint64_t AbsoluteTime;
typedef unsigned long IOInterruptState; typedef void *thread_call_param_t; typedef void (*thread_call_func_t)(void *, void *);
struct mach_timespec_t { unsigned tv_sec; int tv_nsec; };
#define TRUE 1
#define FALSE 0
#define KERN_SUCCESS 0
#define APPLE_KEXT_OVERRIDE
#define OSDeclareAbstractStructors(T)
#define OSMetaClassDeclareReservedUnused(T, n)
#define IOMin(a, b) std::min(a, b)
#define IOLog said
#define kprintf said
static int tells;                               // lines that say something is missing
static void said(const char *f, ...) {
    va_list v; va_start(v, f); vsnprintf(lastLog, sizeof(lastLog), f, v); va_end(v); logLines++;
    for (const char *w : { "no memory", "AE_NO_MEMORY", "did not register", "is left out", "no ACPI events", "setup failed", "no device tree root" }) if (strstr(lastLog, w)) { tells++; break; }
    if (loud) printf("    log: %s\n", lastLog);
}
struct Panic {};
extern "C" void __sanitizer_print_stack_trace();
[[noreturn]] static void panic(const char *f, ...) { said("panic: %s", f); if (loud) __sanitizer_print_stack_trace(); throw Panic(); }
enum { kIOReturnNotFound = 100, kIOReturnNoResources, kIOReturnError, kIOReturnTimeout, kIOReturnNotReady, IOPMNoErr = 0, kIOMemoryMapperNone = 0,
       kIODirectionOutIn = 3, kPERestartCPU = 1, kPEHaltCPU, kPEUPSDelayHaltCPU, kIOPCIConfigVendorID = 0, kIOPCIConfigRevisionID = 8,
       kIOPCIPCIExpressCapability = 0x10, kIOACPIMessageDeviceNotification = 7, THREAD_UNINT = 0, THREAD_TIMED_OUT = 1, kMillisecondScale = 1000000 };
#define kIOPlatformSerialNumberKey "IOPlatformSerialNumber"
#define kIOPCITunnelledKey "IOPCITunnelled"
static const char *const gIOACPIHardwareIDKey = "hid", *const gIOACPIUniqueIDKey = "uid";
static IORegistryPlane devicePlane, acpiPlane, powerPlane, *gIODTPlane = &devicePlane, *gIOACPIPlane = &acpiPlane, *gIOPowerPlane = &powerPlane;

struct Dict : OSObject {
    std::map<std::string, OSObject *> m;
    static Dict *withCapacity(unsigned) { return refused() ? nullptr : new Dict; }
    OSObject *getObject(const char *k) const { auto i = m.find(k); return i == m.end() ? nullptr : i->second; }
    bool setObject(const char *k, OSObject *o) { if (refused()) return false; o->retain(); if (m.count(k)) m[k]->release(); m[k] = o; return true; }
    void free() override { for (auto &p : m) p.second->release(); OSObject::free(); }
};
#define OSDictionary Dict
// TABLES=FOLDER: a real PC's tables (below); its memory, ports and PCI registers read as FILL (0, 255, or -1 for any value)
static int fill; static bool realTables;
static uint32_t filler() { return fill < 0 ? (uint32_t)random() * 3 : fill * 0x01010101u; }
static uint64_t itsMemory(uint64_t pa, uint64_t len) {
    if (!realTables || (pa >= 0x500000000000ull && pa < 0x800000000000ull)) return pa;     // the tables themselves lie in this process
    const uint64_t base = 0x200000000000ull; pa &= (1ull << 40) - 1;
    for (uint64_t p = pa & ~4095ull; p < pa + (len ? len : 1) && p < pa + (1 << 24); p += 4096) {
        auto *m = (uint32_t *)mmap((void *)(base + p), 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (m != MAP_FAILED) for (int i = 0; i < 1024; i++) m[i] = filler();
    }
    return base + pa;
}
struct Map : OSObject { uintptr_t at; uintptr_t getVirtualAddress() { return at; } };
struct Memory : OSObject {
    uint64_t at; int tag;
    static Memory *withAddressRange(uint64_t pa, uint64_t len, unsigned, task_t) { if (refused()) return nullptr; auto *m = new Memory; m->at = itsMemory(pa, len); return m; }
    Map *map(int = 0) { if (refused()) return nullptr; auto *m = new Map; m->at = at; return m; }        // an address here is one in this process
    void setTag(int t) { tag = t; }
};
struct DeviceMemory : Memory { static DeviceMemory *withRange(uint64_t pa, uint64_t) { if (refused()) return nullptr; auto *m = new DeviceMemory; m->at = pa; return m; } };
struct IOGeneralMemoryDescriptor : Memory {};
#define IOMemoryDescriptor Memory
#define IOMemoryMap Map
#define IODeviceMemory DeviceMemory

struct IOInterruptVector; typedef int IOInterruptVectorNumber; typedef void (*IOInterruptHandler)(void *, void *, void *, int); typedef IOInterruptHandler IOInterruptAction;
struct IOInterruptController : IOService {};
struct IOPlatformDevice : IOService { void setName(const char *) {} };
struct IOPCIBridge : IOService {};
struct IOPCIAddressSpace { uint32_t bits; }; typedef int tIOPCILinkSpeed;
typedef int IOACPIAddressSpaceID; struct IOACPIPCI { unsigned bus, device, function, offset; };
struct IOACPIAddress { union { uint64_t addr64; IOACPIPCI pci; }; };
enum { kIOACPIAddressSpaceIDSystemMemory, kIOACPIAddressSpaceIDSystemIO, kIOACPIAddressSpaceIDPCIConfiguration, kIOACPIAddressSpaceOpRead = 0, kIOACPIAddressSpaceOpWrite = 1 };
typedef IOReturn (*IOACPIAddressSpaceHandler)(uint32_t, IOACPIAddress, UInt64 *, UInt32, UInt32, void *);
struct IOACPIPlatformExpert;
struct Nub : IOService {
    void *handle; std::string name, place; OSArray *memory;
    bool init(IOACPIPlatformExpert *, void *h, Dict *) { handle = h; return !refused(); }
    void *getDeviceHandle() { return handle; }
    void setName(const char *n) { name = n; } const char *getName() { return name.c_str(); } void setLocation(const char *l) { place = l; }
    void setDeviceMemory(OSArray *a) { a->retain(); memory = a; }
    bool attachToParent(IORegistryEntry *p, IORegistryPlane *w);
    IOReturn evaluateInteger(const char *, UInt32 *) { return kIOReturnNotFound; }
    void messageClients(int, void *, size_t) {}
};
#define IOACPIPlatformDevice Nub
struct Card : IOService {
    int dev, fn;
    uint16_t configRead16(int) { return 0; } uint32_t configRead32(int) { return 0; } bool extendedFindPCICapability(int, IOByteCount *) { return false; }
    int getBusNumber() { return 0; } int getDeviceNumber() { return dev; } int getFunctionNumber() { return fn; }
};
#define IOPCIDevice Card
static std::vector<Nub *> nubs;                 // as they were made, with a reference
bool Nub::attachToParent(IORegistryEntry *, IORegistryPlane *w) { if (w == gIOACPIPlane) { retain(); nubs.push_back(this); } return !refused(); }
struct IOACPIPlatformExpert : IOService {
    virtual bool configure(IOService *) { return true; }
    bool start(IOService *p) override { under = p; return !refused() && configure(p); }
    void publishResource(const char *, OSObject *) {}
    bool platformAdjustService(IOService *) { return true; } void PMRegisterDevice(IOService *, IOService *) {}
    IOReturn registerInterruptController(OSSymbol *, IOInterruptController *) { return 0; }
    IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
};
static const char *PE_boot_args() { return ""; }
static bool IOPCIPlatformInitialize() { return true; }

#define IONew(T, n) ((T *)IOMallocData(sizeof(T) * (n)))
#define IODelete(p, T, n) IOFreeData(p, sizeof(T) * (n))
struct IOSimpleLock {};
static IOSimpleLock *IOSimpleLockAlloc() { if (refused()) return nullptr; locks++; return new IOSimpleLock; }
static void IOSimpleLockFree(IOSimpleLock *l) { locks--; delete l; }
static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { if (!l) panic("a lock that isn't there"); return 0; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *, IOInterruptState) {}
static int IOLockSleep(IOLock *, void *, int) { panic("waits for what never comes"); }
static int IOLockSleepDeadline(IOLock *, void *, uint64_t, int) { return THREAD_TIMED_OUT; }
static void IOLockWakeup(IOLock *, void *, bool) {}
static void clock_interval_to_deadline(unsigned, unsigned, uint64_t *d) { *d = 0; }
static uintptr_t thread = 1; static void *IOThreadSelf() { return (void *)thread; }
struct thread_call { thread_call_func_t f; void *p; }; typedef thread_call *thread_call_t;
static thread_call_t thread_call_allocate(thread_call_func_t f, void *p) { return refused() ? nullptr : new thread_call{f, p}; }
static std::vector<thread_call_t> calls;        // run by later(), as another thread would
static void thread_call_enter(thread_call_t c) { calls.push_back(c); }
static void later() { while (!calls.empty()) { auto c = calls.front(); calls.erase(calls.begin()); c->f(c->p, nullptr); } }
static bool OSCompareAndSwapPtr(void *a, void *b, void *volatile *p) { if (*p != a) return false; *p = b; return true; }
static bool OSCompareAndSwap(uint32_t a, uint32_t b, volatile uint32_t *p) { if (*p != a) return false; *p = b; return true; }
static int OSIncrementAtomic(volatile int32_t *p) { const int was = *p; *p = was + 1; return was; } static void OSDecrementAtomic(volatile int32_t *p) { *p = *p - 1; }

// the ports: the fixed registers of the FADT below, ACPI mode already on; everything else reads as nothing
enum { kPM1Event = 0x600, kPM1Control = 0x604, kPMTimer = 0x608, kGPE = 0x620 };
static uint32_t in32(uint16_t p) { return p == kPM1Control ? 1 : realTables && (p < kPM1Event || p >= kGPE + 8) ? filler() : 0; } static uint16_t in16(uint16_t p) { return in32(p); } static uint8_t in8(uint16_t p) { return in32(p); }
static void out8(uint16_t, uint8_t) {} static void out16(uint16_t, uint16_t) {} static void out32(uint16_t, uint32_t) {}

#undef __linux__
#define _APPLE
#define isdigit an_isdigit
#define isspace an_isspace
#define isupper an_isupper
#define islower an_islower
#define isalpha an_isalpha
#define isxdigit an_isxdigit
#define isprint an_isprint
#define toupper an_toupper
#define tolower an_tolower
#undef NULL
#define NULL 0
#define PE_parse_boot_argn(name, to, size) (*(to) = 1, true)       // anacpi_events=1
#include "driver.inc"
#undef super

// ---------------------------------------------------------------- the rest of the driver, played
extern "C" kern_return_t ml_processor_register(void *, uint32_t, processor_t_opaque *, boolean_t, boolean_t) { return 0; }
extern "C" void anathema_sse_start(void) {}
void anacpiFindS3Block(void) {} uint64_t anacpiFirmwareMemory(uint64_t pa, uint64_t) { return pa; } void anacpiEnterLow(uint32_t, uint32_t) {}
void anacpiUsesLink(void *) {} bool anacpiCanSleep(void) { return true; } void anacpiSetEcam(uint64_t, unsigned, unsigned) {}
#ifdef HAS_PCI_READY
bool anacpiPCIReady(void) { return !refused(); }
#endif
uint32_t anacpiConfigRead(unsigned, unsigned, unsigned, unsigned, unsigned width) { return realTables ? filler() & (width < 32 ? (1u << width) - 1 : ~0u) : ~0u; }
void anacpiConfigWrite(unsigned, unsigned, unsigned, unsigned, uint64_t, unsigned) {}
void AnathemaPlatform::startNVRAM(void) {} void AnathemaPlatform::startSleep(void) {} void AnathemaPlatform::sleepMachine(void) {}
IOReturn AnathemaPlatform::setDeviceWakeEnable(Nub *, bool) { return 0; }
bool IOCPU::setProperty(const OSSymbol *, OSObject *) { return true; } OSObject *IOCPU::getProperty(const OSSymbol *) const { return nullptr; }
bool IOCPU::serializeProperties(OSSerialize *) const { return true; } IOReturn IOCPU::setProperties(OSObject *) { return 0; }
bool IOCPU::start(IOService *) { return !refused(); } void IOCPU::detach(IOService *) {} void IOCPU::setCPUNumber(UInt32) {} void IOCPU::setCPUState(UInt32) {}
void IOCPU::signalCPU(IOCPU *) {} void IOCPU::signalCPUDeferred(IOCPU *) {} void IOCPU::signalCPUCancel(IOCPU *) {} void IOCPU::enableCPUTimeBase(bool) {}
UInt32 IOCPU::getCPUNumber() { return 0; } UInt32 IOCPU::getCPUState() { return 0; } OSSymbol *IOCPU::getCPUGroup() { return nullptr; } UInt32 IOCPU::getCPUGroupSize() { return 1; }
processor_t_opaque IOCPU::getMachProcessor() { return nullptr; }
static unsigned cpus;
bool AnathemaCPU::bringUp(AnathemaCPUInterruptController *, UInt32, UInt32) { cpus++; return true; }
void AnathemaCPU::initCPU(bool) {} void AnathemaCPU::quiesceCPU() {} kern_return_t AnathemaCPU::startCPU(vm_offset_t, vm_offset_t) { return 0; }
void AnathemaCPU::haltCPU() {} const OSSymbol *AnathemaCPU::getCPUName() { return nullptr; }
typedef IOCPUInterruptController CI;
IOReturn CI::registerInterrupt(IOService *, int, void *, IOInterruptHandler, void *) { return 0; } IOReturn CI::getInterruptType(IOService *, int, int *) { return 0; }
IOReturn CI::enableInterrupt(IOService *, int) { return 0; } IOReturn CI::disableInterrupt(IOService *, int) { return 0; } IOReturn CI::causeInterrupt(IOService *, int) { return 0; }
IOReturn CI::handleInterrupt(void *, IOService *, int) { return 0; } void CI::setCPUInterruptProperties(IOService *) {} void CI::registerCPUInterruptController() {}
IOReturn CI::initCPUInterruptController(int) { return refused() ? kIOReturnNoMemory : 0; } void CI::enableCPUInterrupt(IOCPU *) {} IOReturn CI::initCPUInterruptController(int, int) { return 0; }
IOReturn AnathemaCPUInterruptController::handleInterrupt(void *, IOService *, int) { return 0; }
typedef AnathemaIOAPIC IA;
bool IA::addChip(uint64_t, UInt32 base) { if (refused()) return false; nchips++; count = base + 24; return true; }
bool IA::setUp(IOService *, const OSSymbol *name, UInt32) { return name && count && !refused(); }
int IA::getVectorType(int, IOInterruptVector *) { return 0; } bool IA::vectorCanBeShared(int, IOInterruptVector *) { return true; } void IA::initVector(int, IOInterruptVector *) {}
void IA::disableVectorHard(int, IOInterruptVector *) {} void IA::enableVector(int, IOInterruptVector *) {} void IA::causeVector(int, IOInterruptVector *) {}
IOReturn IA::enableInterrupt(IOService *, int) { return 0; } IOReturn IA::disableInterrupt(IOService *, int) { return 0; } IOReturn IA::handleInterrupt(void *, IOService *, int) { return 0; }
IOInterruptAction IA::getInterruptHandlerAddress() { return nullptr; }

// ---------------------------------------------------------------- the firmware's tables
typedef std::string Aml;
static Aml bytes(std::initializer_list<int> l) { Aml s; for (int b : l) s += (char)b; return s; }
static Aml sized(const Aml &body) { const size_t n = body.size() + 2; return bytes({0x40 | (int)(n & 15), (int)(n >> 4)}) + body; }      // PkgLength of 2 bytes
static Aml word(unsigned v) { return bytes({0x0b, (int)(v & 255), (int)(v >> 8)}); }
static Aml dword(uint32_t v) { return bytes({0x0c, (int)(v & 255), (int)(v >> 8 & 255), (int)(v >> 16 & 255), (int)(v >> 24)}); }
static Aml text(const char *s) { return bytes({0x0d}) + s + bytes({0}); }
static Aml name(const char *n, const Aml &v) { return bytes({0x08}) + n + v; }
static Aml buffer(const Aml &b) { return bytes({0x11}) + sized(word(b.size()) + b); }
static Aml package(int n, const Aml &b) { return bytes({0x12}) + sized(bytes({n}) + b); }
static Aml device(const char *n, const Aml &b) { return bytes({0x5b, 0x82}) + sized(n + b); }
static Aml method(const char *n, int args, const Aml &b) { return bytes({0x14}) + sized(n + bytes({args}) + b); }
static const Aml endTag = bytes({0x79, 0});
static Aml table(const char *sig, const Aml &body) {
    ACPI_TABLE_HEADER h = {}; memcpy(h.Signature, sig, 4); h.Length = sizeof(h) + body.size(); h.Revision = 2; memcpy(h.OemId, "MADEUP", 6); memcpy(h.OemTableId, "NOMEMORY", 8);
    Aml t((char *)&h, sizeof(h)); t += body; uint8_t sum = 0; for (char c : t) sum += c; t[9] = -sum; return t;
}
static Aml tables[6]; static std::vector<Aml> itsTables;
static uint64_t at(const Aml &t) { return (uint64_t)(uintptr_t)t.data(); }
static uint64_t firmware() {
    const Aml nested = package(4, bytes({1}) + package(2, bytes({1}) + text("in")) + buffer(bytes({7, 8})) + text("two"));
    const Aml link = bytes({0x23, 0x20, 0, 0x18}) + endTag;                                                  // IRQ 5, level, active low
    const Aml resources = bytes({0x47, 1, 0x60, 0, 0x60, 0, 1, 8}) + bytes({0x22, 0x02, 0}) +                // ports 0x60 to 0x67, IRQ 1
                          bytes({0x86, 9, 0, 1, 0, 0, 0xd0, 0xfe, 0, 0x10, 0, 0}) + endTag;                    // memory at 0xfed00000
    const Aml routes = package(2, package(4, dword(0x1ffff) + bytes({0}) + "LNKA" + bytes({0})) + package(4, dword(0x2ffff) + bytes({0, 0, 0x0a, 16})));
    const Aml sb = bytes({0x10}) + sized("_SB_" +
        device("LNKA", name("_HID", dword(0x0f0cd041)) + name("_UID", bytes({1})) + name("_CRS", buffer(link))) +
        device("PCI0", name("_HID", dword(0x030ad041)) + name("_CID", dword(0x080ad041)) + name("_ADR", bytes({0})) + name("_UID", text("ROOT")) + name("_PRT", routes) +
            device("BRG0", name("_ADR", dword(0x10000)))) +
        device("TST0", name("_HID", text("ABCD0001")) + name("_UID", text("7")) + name("_CRS", buffer(resources)) + name("_PRW", package(2, bytes({0x0a, 0x10, 0x0a, 3}))) +
            name("STR0", text("words")) + name("PKG0", package(4, bytes({1}) + text("two") + buffer(bytes({3, 4})) + package(2, bytes({0x0a, 5, 0x0a, 6})))) +
            method("ADD1", 1, bytes({0xa4, 0x72, 0x68, 1, 0})) +                                            // Return (Arg0 + 1)
            method("PICK", 1, bytes({0xa4, 0x83, 0x88, 0x68, 1, 0})) +                                      // Return (DerefOf (Arg0 [1]))
            method("SERI", 9, bytes({0xa4, 0x72, 0x68, 1, 0})) +                                            // the same, one caller at a time
            method("OUTR", 9, bytes({0xa4}) + "SERI" + bytes({0x68})) +                                     // Return (SERI (Arg0))
            method("BAD_", 0, bytes({0x7b, 0x79, 1, 0x0a, 4, 0, 0, 0x60}) + bytes({0xa4, 0x83, 0x60})) +        // Return (DerefOf (a number)): fails, always
            method("OUTB", 0, bytes({0xa4, 0x72, 1}) + "BAD_" + bytes({0})) +                               // Return (1 + BAD_ ())
            method("NONE", 0, bytes({0xa3})) + method("OUTN", 8, bytes({}) + "NONE" + bytes({0xa4, 1})) +   // NONE (); Return (1)
            method("NOTE", 0, bytes({0x86}) + "TST0" + bytes({0x0a, 0x80})) +                                // Notify (TST0, 0x80)
            // wrong() changes the methods up to here; its seeds stay the same if new ones come below
            method("STMB", 0, buffer(bytes({7})) + bytes({0xa4, 1})) +                                      // Buffer () {7}; Return (1)
            method("STMP", 0, package(2, bytes({1}) + text("two")) + bytes({0xa4, 1})) +                    // Package () {1, "two"}; Return (1)
            method("ENDB", 0, buffer(bytes({7}))) + method("ENDP", 0, package(2, bytes({1}) + text("two"))) +
            method("CALB", 0, bytes({}) + "ENDB" + bytes({0xa4, 1})) + method("CALP", 0, bytes({}) + "ENDP" + bytes({0xa4, 1})) +    // ENDB (); Return (1)
            method("RETP", 0, bytes({0xa4}) + nested) +     // Return (Package () {1, Package () {1, "in"}, Buffer () {7, 8}, "two"})
            method("CALM", 0, bytes({}) + "STMB" + bytes({0xa4, 1})) + method("CALR", 0, bytes({0xa4}) + "RETP") +           // STMB (); Return (1)   Return (RETP ())
            method("NAMP", 0, name("XPKG", nested) + bytes({0xa4}) + "XPKG") +
            method("NAMB", 0, name("XBUF", buffer(bytes({7, 8}))) + bytes({0xa4}) + "XBUF") +                // Name (XBUF, Buffer () {7, 8}); Return (XBUF)
            method("NAMR", 0, name("XREF", "PKG0") + bytes({0xa4, 1}))));                                   // Name (XREF, PKG0); Return (1)
    tables[0] = table("DSDT", sb);
    if (const char *dir = getenv("TABLES")) {
        realTables = true; fill = atoi(getenv("FILL") ?: "0");
        auto file = [&](const std::string &n) { Aml s; if (FILE *f = fopen((std::string(dir) + "/" + n).c_str(), "rb")) { char b[4096]; for (size_t k; (k = fread(b, 1, sizeof(b), f)); ) s.append(b, k); fclose(f); } return s; };
        tables[0] = file("DSDT"); if (tables[0].size() < 36) { printf("no DSDT in %s\n", dir); exit(1); }
        for (const char *from : { "SSDT", "dynamic/SSDT" }) for (int i = 0; i < 64; i++) { Aml s = file(from + std::to_string(i)); if (s.size() >= 36) itsTables.push_back(s); }
    }
    tables[1] = Aml(64, 0); memcpy(&tables[1][0], "FACS", 4); tables[1][4] = 64;
    ACPI_TABLE_FADT f = {}; f.Facs = 0; f.XFacs = at(tables[1]); f.XDsdt = at(tables[0]); f.SciInterrupt = 9;
    f.Pm1aEventBlock = kPM1Event; f.Pm1EventLength = 4; f.Pm1aControlBlock = kPM1Control; f.Pm1ControlLength = 2; f.PmTimerBlock = kPMTimer; f.PmTimerLength = 4;
    f.Gpe0Block = kGPE; f.Gpe0BlockLength = 8;
    tables[2] = table("FACP", Aml((char *)&f + sizeof(f.Header), sizeof(f) - sizeof(f.Header))); tables[2][8] = 5; { uint8_t s = 0; tables[2][9] = 0; for (char c : tables[2]) s += c; tables[2][9] = -s; }
    tables[3] = table("APIC", bytes({0, 0, 0xe0, 0xfe, 1, 0, 0, 0,  0, 8, 0, 0, 1, 0, 0, 0,  0, 8, 1, 1, 1, 0, 0, 0,  1, 12, 0, 0, 0, 0, 0xc0, 0xfe, 0, 0, 0, 0,  2, 10, 0, 9, 9, 0, 0, 0, 13, 0}));
    std::vector<uint64_t> entries = { at(tables[2]), at(tables[3]) }; for (auto &s : itsTables) entries.push_back(at(s));
    tables[4] = table("XSDT", Aml((char *)entries.data(), entries.size() * 8));
    ACPI_TABLE_RSDP r = {}; memcpy(r.Signature, "RSD PTR ", 8); memcpy(r.OemId, "MADEUP", 6); r.Revision = 2; r.Length = sizeof(r); r.XsdtPhysicalAddress = at(tables[4]);
    { uint8_t s = 0; for (int i = 0; i < 20; i++) s += ((uint8_t *)&r)[i]; r.Checksum = -s; s = 0; for (unsigned i = 0; i < sizeof(r); i++) s += ((uint8_t *)&r)[i]; r.ExtendedChecksum = -s; }
    tables[5] = Aml((char *)&r, sizeof(r));
    return at(tables[5]);
}
// the device tree as the loader makes it
static IOService *deviceTree(uint64_t rsdp) {
    static const uint8_t acpi20[16] = { 0x71,0xe8,0x68,0x88,0xf1,0xe4,0xd3,0x11,0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81 };
    auto *cfg = new IORegistryEntry, *e = new IORegistryEntry; auto *root = new IOService;
    e->setProperty("guid", OSData::withBytes(acpi20, 16)); e->setProperty("table", OSData::withBytes(&rsdp, 8)); cfg->children.push_back(e);
    IORegistryEntry::paths["/efi/configuration-table"] = cfg; IORegistryEntry::paths["/"] = root;
    root->setProperty("serial-number", OSData::withBytes("C02MADEUP0", 11));
    return root;
}

// ---------------------------------------------------------------- the start
static AnathemaPlatform *platform; static IOService *root;
static std::string show(OSObject *o) {
    if (auto *n = dynamic_cast<OSNumber *>(o)) return std::to_string(n->v);
    if (auto *s = dynamic_cast<OSString *>(o)) return s->s;
    if (auto *d = dynamic_cast<OSData *>(o)) { std::string s; char b[4]; for (uint8_t c : d->b) { snprintf(b, 4, c > ' ' && c < 127 ? "%c" : "%02x", c); s += b; } return "<" + s + ">"; }
    if (auto *a = dynamic_cast<OSArray *>(o)) { std::string s = "("; for (auto *x : a->a) s += show(x) + ","; return s + ")"; }
    if (auto *d = dynamic_cast<Dict *>(o)) { std::string s = "{"; for (auto &p : d->m) s += p.first + ","; return s + "}"; }
    return o ? "?" : "nothing";
}
static std::string whole() {                    // all there is to see of the PC
    std::string s = std::to_string(cpus) + " processors";
    auto add = [&](IOService *e) { for (auto &p : e->properties) s += " " + p.first + "=" + show(p.second); };
    add(root); add(platform);
    for (Nub *n : nubs) { s += "\n" + n->name + "@" + n->place + (n->registered ? "" : " kept back") + (n->memory ? " memory " + std::to_string(n->memory->getCount()) : ""); add(n); }
    return s;
}
static bool startIt() { platform = new AnathemaPlatform; return platform->start(root); }
static Nub *nub(const char *n) { for (Nub *x : nubs) if (x->name == n) return x; return nullptr; }
static IOReturn ask(const char *what, OSObject **r, std::initializer_list<OSObject *> l = {}) { std::vector<OSObject *> p(l); return platform->evaluateObject(nub("TST0"), what, r, p.data(), p.size(), 0); }

static void limit() { signal(SIGALRM, [](int) { __sanitizer_print_stack_trace(); _exit(99); }); alarm(5); }       // a start takes 0.01 s
struct Result { int asked, bad; char whole[8192]; };
static void startRound(Result *r, const Result *good) {        // in a process of its own
    bool yes = false, stopped = false;
    try { yes = startIt(); } catch (Panic) { stopped = true; }
    r->asked = asked; const int n = failAt; failAt = 0;
    if (stopped) CHECK(strstr(lastLog, "no memory for CPUs") || strstr(lastLog, "no CPU interrupt controller") || strstr(lastLog, "did not start"), "a panic");
    else if (!yes) CHECK(good && logLines, "refused%s", good ? " without a word" : " with all the memory");
    else {
        const std::string w = whole(); snprintf(r->whole, sizeof(r->whole), "%s", w.c_str());
        if (good && w != good->whole) CHECK(tells, "part of the PC is missing and nobody says so:\n%s\nfor\n%s", w.c_str(), good->whole);
        // whatever is there has to work with the memory back
        for (Nub *x : nubs) for (UInt32 v, s = 0; s < 4; s++) { platform->setDevicePowerState(x, s); platform->getDevicePowerState(x, &v); }
        OSObject *o = nullptr;
        if (nub("TST0")) { CHECK(!ask("STR0", &o) && show(o) == "words", "STR0 is %s afterwards", show(o).c_str()); }
        platform->getACPITableData("APIC", 0);
    }
    later();
    failAt = n; r->bad = bad; fflush(stdout); _exit(0);
}
static void starts() {
    auto *shared = (Result *)mmap(nullptr, 2 * sizeof(Result), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    auto one = [&](Result *r, const Result *good) {
        r->bad = bad; fflush(stdout); const pid_t p = fork();
        if (!p) { limit(); if (!loud) freopen("/dev/null", "w", stderr); startRound(r, good); }
        int st = 0; waitpid(p, &st, 0); bad = r->bad; asked = r->asked;
        CHECK(WIFEXITED(st) && !WEXITSTATUS(st), WIFEXITED(st) && WEXITSTATUS(st) == 99 ? "it never ends" : "the kernel would have crashed");
        if (!WIFEXITED(st) || WEXITSTATUS(st)) asked = 1 << 20;
    };
    one(&shared[0], nullptr);
    if (loud) printf("%s\n", shared[0].whole);
    CHECK(shared[0].asked && strstr(shared[0].whole, "TST0@7 memory 2") && strstr(shared[0].whole, "AnathemaACPIEvents"), "with all the memory the PC is\n%s", shared[0].whole);
    everyPlace("start", [&](bool) { one(&shared[1], &shared[0]); });
}

// ---------------------------------------------------------------- macOS runs
static IOReturn space(uint32_t, IOACPIAddress, UInt64 *, UInt32, UInt32, void *) { return 0; }
template <class F> static void call(const char *what, F f) {    // f(short of memory): what it did is undone by itself
    f(false); later(); AcpiPurgeCachedObjects();         // what is made at the first call only
    if (const char *n = getenv("PLACE")) onRefusal = atoi(n) == 0 ? nullptr : +[] { if (!failOn && place == atoi(getenv("PLACE"))) __sanitizer_print_stack_trace(); };
    everyPlace(what, [&](bool shortOf) {
        try { f(shortOf); later(); } catch (Panic) { CHECK(false, "a panic"); }
        const int a = asked, n = failAt; failAt = 0; thread++;     // another thread: it hangs on what is still held
        try { f(false); later(); } catch (Panic) { CHECK(false, "a panic with the memory back"); }
        AcpiPurgeCachedObjects(); asked = a; failAt = n;
    });
}
static void answers(const char *what, const char *want, std::initializer_list<OSObject *> l = {}) {
    std::vector<OSObject *> p(l);
    call(what, [&](bool shortOf) {
        OSObject *o = nullptr; const IOReturn r = platform->evaluateObject(nub("TST0"), what, &o, p.data(), p.size(), 0);
        if (r) CHECK(shortOf && !o, "%s: error 0x%x, answer %s", what, r, show(o).c_str());
        else CHECK(show(o) == want, "%s says yes and its answer is %s", what, show(o).c_str());
        if (o) o->release();
    });
}

// WRONG=N: no memory test. N times a few bytes of the methods are something else, and each is called twice: a PC's firmware has
// faults too, and the way out of a method that fails is the same one as without memory. LIST=1 names every seed that isn't ok.
static int wrong(int n, int from1, bool quiet) {
    std::string &t = tables[0]; const size_t from = t.find("ADD1"), size = t.find("TST0", t.find("NOTE")) + 7 - from;
    int crashed = 0, hung = 0, lost = 0, ok = 0, first[3] = {-1, -1, -1};
    for (int seed = from1, end = seed + n; seed < end; seed++) {
        const pid_t p = fork();
        if (!p) {
            limit(); alarm(2); if (!loud) freopen("/dev/null", "w", stderr);
            const std::string was = t; srandom(seed); for (int k = 1 + random() % 3; k; k--) t[from + random() % size] = random() % 3 ? "\x60\x68\x70\x72\x83\x88\x12\x11\xa0\xa2\xa4\xa5\x5b\x80\x08\x10\x14\x01\x00\x0a\xa3"[random() % 21] : random();
            if (loud) for (size_t i = from, m = 0; i < from + size; i++) {
                if (t[i] == 0x14 && t[i + 1] == was[i + 1] && isupper(was[i + 3])) m = i;
                if (t[i] != was[i]) fprintf(stderr, "seed %d: byte %zu of %.4s is 0x%02x, was 0x%02x\n", seed, i - m, m ? &was[m + 3] : "?", (uint8_t)t[i], (uint8_t)was[i]);
            }
            auto *two = OSNumber::withNumber(2, 64); int now = 0;
            for (int round = 0; round < 3; round++) {
                for (const char *m : { "ADD1", "SERI", "OUTR", "BAD_", "OUTB", "NONE", "OUTN", "PICK", "NOTE" }) {
                    OSObject *o = nullptr; thread++;
                    try { ask(m, &o, { two }); later(); } catch (Panic) { _exit(98); }
                    if (o) o->release();
                }
                AcpiPurgeCachedObjects(); if (round == 0) now = blocks;
            }
            if (loud && blocks != now) __lsan_do_recoverable_leak_check();       // what was lost, with ASAN_OPTIONS=detect_leaks=1
            _exit(blocks == now ? 0 : 97);
        }
        // the time limit's own report can stand still in the allocator's lock: then it is ended from here
        int st = 0, ms = 0; while (!waitpid(p, &st, WNOHANG)) { usleep(2000); if ((ms += 2) == 10000) kill(p, SIGKILL); }
        const int c = ms >= 10000 ? 99 : WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        if (c && getenv("LIST")) printf("seed %d %s\n", seed, c == 97 ? "lost" : c == 98 ? "panic" : c == 99 ? "hung" : "crashed");
        if (!c) ok++; else if (c == 97) { if (!lost++) first[2] = seed; } else if (c == 98 || c == 99) { if (!hung++) first[1] = seed; } else if (!crashed++) first[0] = seed;
    }
    if (!quiet) printf("%d wrong methods: %d ok, %d crashed (first %d), %d hung (first %d), %d lost memory (first %d)\n", n, ok, crashed, first[0], hung, first[1], lost, first[2]);
    return crashed + hung;
}

// TABLES=FOLDER with DSDT, SSDTn and dynamic/SSDTn (as in Linux' /sys/firmware/acpi/tables): the driver starts on them, which runs
// their _INI, _STA, _REG, _PRT and _CRS; then each method is called, in a process of its own. Only crashes count: the
// memory behind the tables isn't the PC's. Such tables belong to the PC's maker: never into the repository.
static int realOne() {
    signal(SIGALRM, [](int) { __sanitizer_print_stack_trace(); _exit(99); }); alarm(120);
    const bool yes = startIt(); alarm(0);
    static std::vector<std::pair<std::string, int>> methods; static int objects;
    AcpiWalkNamespace(ACPI_TYPE_ANY, ACPI_ROOT_OBJECT, 64, [](ACPI_HANDLE h, UINT32, void *, void **) -> ACPI_STATUS {
        char b[512]; ACPI_BUFFER n = { sizeof(b), b }; ACPI_DEVICE_INFO *i; objects++;
        if (ACPI_SUCCESS(AcpiGetObjectInfo(h, &i))) { if (i->Type == ACPI_TYPE_METHOD && ACPI_SUCCESS(AcpiGetName(h, ACPI_FULL_PATHNAME, &n))) methods.push_back({ b, i->ParamCount }); AcpiOsFree(i); }
        return AE_OK; }, nullptr, nullptr, nullptr);
    printf("%s: start %s, %zu devices, %d objects\n", getenv("TABLES"), yes ? "ok" : "refused", nubs.size(), objects);
    int crashed = 0, hung = 0, failed = 0, waits = 0;
    for (auto &m : methods) {
        if (const char *only = getenv("ONLY")) if (m.first != only) continue;
        fflush(stdout); const pid_t p = fork();
        if (!p) {
            limit(); alarm(20); if (!loud) freopen("/dev/null", "w", stderr); srandom(1);
            ACPI_OBJECT a[7]; for (auto &x : a) { x.Type = ACPI_TYPE_INTEGER; x.Integer.Value = 1; } ACPI_OBJECT_LIST l = { (UINT32)m.second, a };
            int bad = 0;
            for (int i = 0; i < 3; i++) { ACPI_BUFFER r = { ACPI_ALLOCATE_BUFFER, nullptr }; try { bad = ACPI_FAILURE(AcpiEvaluateObject(nullptr, (char *)m.first.c_str(), &l, &r)); later(); } catch (Panic) { _exit(strstr(lastLog, "waits for what never comes") ? 95 : 98); } if (r.Pointer) AcpiOsFree(r.Pointer); AcpiPurgeCachedObjects(); }     // what is freed is freed: ASan sees who still uses it
            _exit(bad ? 96 : 0);
        }
        int st = 0, ms = 0; while (!waitpid(p, &st, WNOHANG)) { usleep(500); if ((ms += 1) == 60000) kill(p, SIGKILL); }
        const int c = ms >= 60000 ? 99 : WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        if (c == 96) failed++; else if (c == 95) waits++; else if (c == 99) { hung++; printf("no end within 20 s: %s\n", m.first.c_str()); } else if (c) { crashed++; printf("CRASHED: %s (%d)\n", m.first.c_str(), c); }
    }
    printf("%zu methods called 3 times each: %d crashed, %d without an end, %d wait for an event, %d answered with an error\n", methods.size(), crashed, hung, waits, failed);
    return !yes || crashed;
}

int main(int argc, char **) {
    loud = getenv("LOUD") != nullptr; setvbuf(stdout, nullptr, _IOLBF, 0);
    root = deviceTree(firmware());
    if (realTables) return realOne();
    if (const char *n = getenv("START")) {      // one place of the start (negative: and all later ones), here: for a debugger
        limit(); asked = 0; if (failOn = atoi(n) < 0; !failOn) onRefusal = __sanitizer_print_stack_trace;
        failOn = atoi(n) < 0; failAt = place = abs(atoi(n)); static Result r, good; startRound(&r, &good);
    }
    if (!getenv("NO_STARTS")) starts();

    asked = failAt = 0; failOn = false;
    if (!startIt()) { printf("no start at all: %s\n", lastLog); return 1; }
    auto *h = (OSString *)nub("TST0")->getProperty("hid");
    CHECK(h && h->refs == 1, "a device's hardware id has %d owners, 1 is right", h ? (int)h->refs : 0);
    AcpiPurgeCachedObjects();
    if (const char *n = getenv("WRONG")) { return wrong(atoi(n), atoi(getenv("SEED") ?: "0"), false) != 0; }

    auto *two = OSNumber::withNumber(2, 64); auto *str = OSString::withCString("chosen"); const OSObject *l[] = { two, str }; auto *list = OSArray::withObjects(l, 2);
    answers("STR0", "words");
    answers("PKG0", show([] { OSObject *o = nullptr; ask("PKG0", &o); return o; }()).c_str());
    answers("ADD1", "3", { two });
    answers("SERI", "3", { two });
    answers("OUTR", "3", { two });
    { const int o = blocks; OSObject *x = nullptr; const IOReturn r = ask("OUTB", &x); AcpiPurgeCachedObjects(); CHECK(r && !x && blocks == o, "a method that calls a wrong one: 0x%x, %d blocks lost", r, blocks - o); }
    answers("OUTN", "1");
    answers("PICK", "chosen", { list });
    {
        const std::string good = show([] { OSObject *o = nullptr; ask("RETP", &o); return o; }()); CHECK(good.find("in") != std::string::npos && good.find("two") != std::string::npos, "RETP: %s", good.c_str());
        answers("RETP", good.c_str()); answers("CALR", good.c_str()); answers("NAMP", good.c_str());
        answers("NAMB", show([] { OSObject *o = nullptr; ask("NAMB", &o); return o; }()).c_str());
    }
    answers("STMB", "1"); answers("STMP", "1");
        answers("CALB", "1"); answers("CALP", "1"); answers("CALM", "1");         // in a method that another one calls it has no parent: read address 0xa
    {   // each run took one off PKG0's count: gone after the first, and the next run used it
        const std::string was = show([] { OSObject *o = nullptr; ask("PKG0", &o); return o; }());
        answers("NAMR", "1"); OSObject *o = nullptr; const IOReturn r = ask("PKG0", &o); CHECK(!r && show(o) == was, "PKG0 after NAMR: 0x%x, %s", r, show(o).c_str());
    }
    // Wrong methods that crashed ACPICA, by cause: a region without a name (evrgnini.c), Buffer or Package as the last byte
    // (dswexec.c), SizeOf or ObjectType as the last byte (exresolv.c), Name () of another object (dsobject.c), a name that is none (dsutils.c)
    for (int s : { 73, 523, 681, 1729, 2329, 2572, 2664, 3059, 3891, 6662, 8507, 8839,  759, 2044, 3537, 4696, 4960, 5439, 6031, 6516, 6573,
                   805, 4449,  815, 830, 1284, 2476, 2920, 3439, 3541, 4187, 5026, 6965, 8597,  1487, 1908, 5455 }) CHECK(!wrong(1, s, true), "wrong method %d crashes", s);
    call("NOTE", [&](bool shortOf) { const IOReturn r = ask("NOTE", nullptr); CHECK(shortOf || !r, "Notify: 0x%x", r); });

    auto *resolve = OSSymbol::withCString("ResolvePCIInterrupt"), *set = OSSymbol::withCString("SetDeviceInterrupts");
    for (int dev = 1; dev < 3; dev++) call(dev == 1 ? "a PCI interrupt through a link" : "a PCI interrupt", [&](bool shortOf) {
        UInt32 v = 77; const IOReturn r = platform->callPlatformFunction(resolve, false, nub("PCI0"), (void *)(uintptr_t)dev, nullptr, &v);
        CHECK(r ? shortOf && v == 77 : v == (dev == 1 ? 5u : 16u), "0x%x, interrupt %u", r, v);
    });
    call("a device's interrupts", [&](bool shortOf) {
        auto *card = new Card; UInt32 v[2] = { 16, 17 };
        const IOReturn r = platform->callPlatformFunction(set, false, card, v, (void *)2, nullptr);
        auto *c = (OSArray *)card->getProperty(gIOInterruptControllersKey), *s = (OSArray *)card->getProperty(gIOInterruptSpecifiersKey);
        if (r) CHECK(shortOf && !c && !s, "0x%x, and the card has %s and %s", r, show(c).c_str(), show(s).c_str());
        else CHECK(c && s && c->getCount() == 2 && s->getCount() == 2, "yes, and the card has %s and %s", show(c).c_str(), show(s).c_str());
        card->release();
    });
    call("an address space handler", [&](bool shortOf) {
        const IOReturn r = platform->registerAddressSpaceHandler(nub("TST0"), 0x81, space, nullptr, 0);
        CHECK(shortOf || !r, "0x%x", r);
        if (!r) platform->unregisterAddressSpaceHandler(nub("TST0"), 0x81, space, 0);
    });
    call("firmware memory", [&](bool shortOf) {
        static uint32_t there = 0x12345678; IOACPIAddress a; a.addr64 = (uintptr_t)&there; UInt64 v = 0;
        const IOReturn r = platform->readAddressSpace(&v, kIOACPIAddressSpaceIDSystemMemory, a, 32, 0, 0);
        CHECK(r ? shortOf : v == 0x12345678, "0x%x, read 0x%llx", r, v);
    });
    printf(bad ? "acpiplatform: %d FAILED\n" : "acpiplatform: ok\n", bad);
    return bad != 0;
}
