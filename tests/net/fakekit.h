// SPDX-License-Identifier: MIT
// The part of IOKit and the mbuf KPI our network drivers use, as a Linux program: enough to run a driver's own source
// file against a chip model in QEMU (harness.cpp). Every <IOKit/...> include ends up here (run.py makes the forwarders).
#pragma once
#define KERNEL 1   /* our own headers hide what needs the kernel behind it */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <errno.h>
#include <sys/types.h>
#include <endian.h>

#ifdef __cplusplus
extern "C" {
#endif
int fakeFail(void);   /* is this one refused? */
void IOSleep(unsigned ms);
void IODelay(unsigned us);
uint64_t mach_absolute_time(void); void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns);
void IOLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void *IOMalloc(size_t n);
void IOFree(void *p, size_t n);
size_t strlcpy(char *d, const char *s, size_t n);
typedef struct fake_mbuf *mbuf_t;
size_t mbuf_pkthdr_len(mbuf_t m);
int mbuf_copydata(mbuf_t m, size_t off, size_t len, void *out);
int mbuf_copyback(mbuf_t m, size_t off, size_t len, const void *in, int how);
int mbuf_allocpacket(int how, size_t len, unsigned *chunks, mbuf_t *m);   /* a chain of 4 KB pieces */
mbuf_t mbuf_next(mbuf_t m);
void *mbuf_data(mbuf_t m);
size_t mbuf_maxlen(mbuf_t m);
void mbuf_setlen(mbuf_t m, size_t n);
void mbuf_pkthdr_setlen(mbuf_t m, size_t n);
typedef uint32_t mbuf_tso_request_flags_t;
int mbuf_get_tso_requested(mbuf_t m, mbuf_tso_request_flags_t *request, u_int32_t *mss);
uint32_t fakeDemand(mbuf_t m); void fakeResult(mbuf_t m, uint32_t good);
int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
#ifdef __cplusplus
}
#endif
#define MBUF_DONTWAIT 1
#define MBUF_TSO_IPV4 0x100000
#define MBUF_TSO_IPV6 0x200000
enum { kIONetworkFeatureSoftwareVlan = 4, kIONetworkFeatureMultiPages = 8, kIONetworkFeatureTSOIPv4 = 0x10, kIONetworkFeatureTSOIPv6 = 0x20 };

typedef uint8_t UInt8; typedef uint16_t UInt16; typedef uint32_t UInt32; typedef uint64_t UInt64; typedef int32_t SInt32;
typedef int IOReturn; typedef UInt32 IOOptionBits; typedef uint64_t IOByteCount; typedef uint64_t IOPhysicalAddress;
typedef uint64_t IOVirtualAddress; typedef UInt32 IOItemCount; typedef UInt32 IOMediumType; typedef uint64_t mach_vm_address_t;
typedef unsigned long IOPMPowerFlags; typedef int errno_t; typedef uint64_t vm_size_t;
typedef int boolean_t;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#undef __unused
#define __unused __attribute__((unused))
#define EJUSTRETURN (-2)
#define panic(...) abort()
#define PAGE_SIZE 4096ul
#define PAGE_MASK 4095ul
#define ETHER_ADDR_LEN 6
#define ETHER_HDR_LEN 14
#define ETHER_CRC_LEN 4
#define IFM_ETHER 0x20
#define IFM_10G_CR1 0x10001
#define IFM_10G_KR 0x10002
#define IFM_10G_KX4 0x10003
#define IFM_1000_KX 0x10004
/* boot arguments: only anx_off is ever set (harness.cpp) */
#ifdef __cplusplus
extern "C"
#endif
int PE_parse_boot_argn(const char *name, void *value, int len);
static inline void read_random(void *p, unsigned n) { memset(p, 0x5a, n); }

#define OSReadLittleInt16(b, o) (*(volatile uint16_t *)((uintptr_t)(b) + (o)))
#define OSReadLittleInt32(b, o) (*(volatile uint32_t *)((uintptr_t)(b) + (o)))
#define OSReadLittleInt64(b, o) (*(volatile uint64_t *)((uintptr_t)(b) + (o)))
#define OSWriteLittleInt16(b, o, v) ((void)(*(volatile uint16_t *)((uintptr_t)(b) + (o)) = (uint16_t)(v)))
#define OSWriteLittleInt32(b, o, v) ((void)(*(volatile uint32_t *)((uintptr_t)(b) + (o)) = (uint32_t)(v)))
#define OSWriteLittleInt64(b, o, v) ((void)(*(volatile uint64_t *)((uintptr_t)(b) + (o)) = (uint64_t)(v)))
#define OSSwapLittleToHostInt16(x) ((uint16_t)(x))
#define OSSwapLittleToHostInt32(x) ((uint32_t)(x))
#define OSSwapLittleToHostInt64(x) ((uint64_t)(x))
#define OSSwapHostToLittleInt16(x) ((uint16_t)(x))
#define OSSwapHostToLittleInt32(x) ((uint32_t)(x))
#define OSSwapHostToLittleInt64(x) ((uint64_t)(x))
#define OSSwapHostToBigInt16(x) __builtin_bswap16(x)
#define OSSwapBigToHostInt16(x) __builtin_bswap16(x)
#define OSSwapHostToBigInt32(x) __builtin_bswap32(x)
#define OSSwapBigToHostInt32(x) __builtin_bswap32(x)
#define OSSwapInt16(x) __builtin_bswap16(x)
#define OSSwapInt32(x) __builtin_bswap32(x)
#define OSSynchronizeIO() __sync_synchronize()
static inline UInt32 OSBitOrAtomic(UInt32 m, volatile void *p) { return __sync_fetch_and_or((volatile UInt32 *)p, m); }
static inline UInt32 OSBitAndAtomic(UInt32 m, volatile void *p) { return __sync_fetch_and_and((volatile UInt32 *)p, m); }
static inline int OSCompareAndSwap(UInt32 a, UInt32 b, volatile void *p) { return __sync_bool_compare_and_swap((volatile UInt32 *)p, a, b); }

enum { kIOReturnSuccess = 0, kIOReturnError = 1, kIOReturnUnsupported, kIOReturnBusy, kIOReturnNoMemory, kIOReturnNoResources,
	kIOReturnNotReady, kIOReturnIOError, kIOReturnBadArgument, kIOReturnTimeout, kIOReturnNoDevice, kIOReturnOffline,
	kIOReturnOutputSuccess = 0, kIOReturnOutputStall = 101, kIOReturnOutputDropped = 102 };
enum { kIOMessageSystemWillPowerOff = 0x250, kIOMessageSystemWillRestart = 0x310 };
enum { kIOPMPowerStateVersion1 = 1, kIOPMDeviceUsable = 0x8000, kIOPMPowerOn = 2, kIOPMAckImplied = 0 };
#define IOPMAckImplied kIOPMAckImplied
enum { kPCIPMCD3Support = 0xc800, kPCIPMCSPowerStateD0 = 0, kPCIPMCSPowerStateD3 = 3 };
#ifdef __cplusplus
typedef class IOService IOPlatformExpert;
#endif
extern bool idleSleep;               // this PC sleeps without S3
enum { kIOInterruptTypePCIMessaged = 0x10000, kIOInterruptTypePCIMessagedX = 0x20000 };
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigCommand = 4, kIOPCIConfigStatus = 6,
	kIOPCIConfigRevisionID = 8, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigBaseAddress1 = 0x14,
	kIOPCIConfigBaseAddress2 = 0x18, kIOPCIConfigBaseAddress3 = 0x1c, kIOPCIConfigBaseAddress4 = 0x20,
	kIOPCIConfigBaseAddress5 = 0x24, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIConfigSubSystemID = 0x2e,
	kIOPCIConfigInterruptLine = 0x3c, kIOPCICommandBusLead = 4, kIOPCICommandMemorySpace = 2,
	kIOPCICommandInterruptDisable = 0x400, kIOPCICapabilityIDPowerManagement = 1,
	kIOPCICapabilityIDPCIExpress = 0x10, kIOPCIPCIExpressCapability = 0x10, kIOPCIMSICapability = 5, kIOPCIMSIXCapability = 0x11 };
enum { kIODirectionInOut = 3, kIODirectionIn = 1, kIODirectionOut = 2, kIOMemoryPhysicallyContiguous = 0x10, kIOMapInhibitCache = 0x100 };
enum { kIONetworkLinkValid = 1, kIONetworkLinkActive = 2 };
enum { kIOMediumEthernetAuto = 0x20, kIOMediumEthernetNone = 0x22, kIOMediumEthernet10BaseT, kIOMediumEthernet100BaseTX,
	kIOMediumEthernet1000BaseT, kIOMediumEthernet1000BaseSX, kIOMediumEthernet1000BaseLX, kIOMediumEthernet2500BaseT,
	kIOMediumEthernet5000BaseT, kIOMediumEthernet10GBaseT, kIOMediumEthernet10GBaseSR, kIOMediumEthernet10GBaseLR,
	kIOMediumEthernet10GBaseCX4, kIOMediumOptionFullDuplex = 0x100000, kIOMediumOptionHalfDuplex = 0x200000,
	kIOMediumOptionFlowControl = 0x400000, kIOMediumOptionEEE = 0x800000 };
#define kIONetworkStatsKey "IONetworkStatsKey"
#define kIOEthernetStatsKey "IOEthernetStatsKey"

#ifdef __cplusplus
struct OSObject {
	int refs = 1;
	static void *operator new(size_t n) { return calloc(1, n); }   // the kernel's comes zeroed too
	static void operator delete(void *p) { ::free(p); }
	virtual ~OSObject() {}
	virtual bool init() { return true; }
	virtual void free() { delete this; }
	void retain() { refs++; }
	void release() { if (--refs == 0) free(); }
};
#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = NULL; } } while (0)
#define OSDynamicCast(T, x) (dynamic_cast<T *>(x))
#define OSDeclareDefaultStructors(C) public: C() {} static C *fakeNew() { return new C; } private:
#define OSDefineMetaClassAndStructors(C, S) IOEthernetController *fakeDriver() { return C::fakeNew(); }
// a member function as a plain function, the Itanium ABI's non virtual case
template <class F, class M> F fakeCast(M m) { union { M m; void *p; } u; u.m = m; return (F)u.p; }
#define OSMemberFunctionCast(F, self, m) fakeCast<F>(m)

struct OSString : OSObject { char s[256]; static OSString *withCString(const char *c) { auto *o = new OSString; strlcpy(o->s, c, sizeof(o->s)); return o; } };
struct OSNumber : OSObject { static OSNumber *withNumber(uint64_t, unsigned) { return new OSNumber; } };
struct OSBoolean : OSObject {}; extern OSBoolean *const kOSBooleanTrue, *const kOSBooleanFalse;
struct OSDictionary : OSObject { static OSDictionary *withCapacity(unsigned) { if (fakeFail()) return NULL; return new OSDictionary; } bool setObject(const char *, const OSObject *) { return true; } };

struct IOWorkLoop;
struct IOService : OSObject {
	bool inactive = false; bool isInactive() const { return inactive; }
	virtual IOService *probe(IOService *, SInt32 *) { return this; }
	virtual bool start(IOService *) { return true; }
	virtual void stop(IOService *) {}
	virtual bool attach(IOService *) { return true; } virtual void detach(IOService *) {}
	IOService *getProvider() { return NULL; } void *getChildEntry(const void *) { return NULL; } UInt32 getPowerState() { return 0; } IOReturn getResources() { return 0; }   // shared/pci_again.h: its driver never is inactive here
	virtual bool didTerminate(IOService *, IOOptionBits, bool *) { return true; }
	virtual bool willTerminate(IOService *, IOOptionBits) { return true; }
	virtual void close(IOService *) {} virtual bool isOpen(IOService * = NULL) { return false; }
	virtual void systemWillShutdown(IOOptionBits) {}
	virtual IOReturn registerWithPolicyMaker(IOService *) { return kIOReturnUnsupported; }
	virtual IOReturn setPowerState(unsigned long, IOService *) { return IOPMAckImplied; }
	IOReturn registerPowerDriver(IOService *, void *, unsigned long) { return kIOReturnSuccess; }
	void PMinit() {} void PMstop() {} void joinPMtree(IOService *) {} void registerService(IOOptionBits = 0) {}
	bool setProperty(const char *, const char *) { return true; }
	bool setProperty(const char *, OSObject *) { return true; }
	bool setProperty(const char *, bool) { return true; }
	bool setProperty(const char *, unsigned long long, unsigned) { return true; }
	void removeProperty(const char *) {}
	OSObject *getProperty(const char *n) { return idleSleep && !strcmp(n, "AnathemaIdleSleep") ? kOSBooleanTrue : NULL; }
	static IOService *getPlatform() { static IOService p; return &p; }
	OSObject *copyProperty(const char *) { return NULL; }
	const char *getName() { return "fake"; }
};
struct IOPMPowerState { unsigned long version; IOPMPowerFlags capability, outputPower, inputPower; unsigned long rest[8]; };

struct IOMemoryDescriptor : OSObject { uint64_t pa = 0, len = 0; void *va = NULL;
	IOReturn prepare(int = 0) { if (fakeFail()) return kIOReturnNoMemory; return 0; } IOReturn complete(int = 0) { return 0; }
	void *getBytesNoCopy() { return va; } uint64_t getLength() { return len; } uint64_t getPhysicalAddress() { return pa; } void setLength(uint64_t) {} };
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	static IOBufferMemoryDescriptor *make(uint64_t n, uint64_t align);
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(void *, IOOptionBits, uint64_t n, uint64_t mask) { return make(n, ~mask + 1); }
	static IOBufferMemoryDescriptor *inTaskWithOptions(void *, IOOptionBits, uint64_t n, uint64_t align = 1) { return make(n, align); }
	static IOBufferMemoryDescriptor *withOptions(IOOptionBits, uint64_t n, uint64_t align = 1) { return make(n, align); }
	void free() override;
};
extern void *kernel_task;
struct IOMapper; struct IODMACommand;
typedef bool (*SegmentFunction)(IODMACommand *, void *, void *, UInt32);
enum { kIODMACommandOutputHost64 = 1 };
struct IODMACommand : OSObject {
	enum { kMapped = 0 }; struct Segment64 { uint64_t fIOVMAddr, fLength; };
	IOMemoryDescriptor *md = NULL;
	static IODMACommand *withSpecification(int, int, uint64_t, int, uint64_t, uint32_t) { if (fakeFail()) return NULL; return new IODMACommand; }
	IOReturn setMemoryDescriptor(IOMemoryDescriptor *m, bool = true) { if (fakeFail()) return kIOReturnNoMemory; md = m; return 0; }
	IOReturn clearMemoryDescriptor(bool = true) { md = NULL; return 0; }
	IOReturn prepare(uint64_t = 0, uint64_t = 0) { return 0; } IOReturn complete() { return 0; }
	template <class N> IOReturn gen64IOVMSegments(uint64_t *off, Segment64 *seg, N *n) { if (fakeFail()) return kIOReturnNoMemory; seg->fIOVMAddr = md->pa + *off; seg->fLength = md->len - *off; *n = 1; return 0; }
};
struct IOMemoryMap : OSObject { uint64_t va, len; uint64_t getVirtualAddress() { return va; } uint64_t getAddress() { return va; } uint64_t getLength() { return len; } };
struct IODeviceMemory : IOMemoryDescriptor {};

enum { kIOPCIDeviceOnState = 2 }; static const void *const gIOServicePlane = NULL;
struct IOPCIAddressSpace { UInt32 bits; };
struct IOPCIDevice : IOService {
	IOPCIAddressSpace space = {}; UInt16 configRead16(IOPCIAddressSpace, UInt8 o) { return cfg(o, 2); } void configWrite16(IOPCIAddressSpace, UInt8 o, UInt16 v) { cfgw(o, v, 2); }   // to the bridge, also once the device is ended
	uint32_t cfg(unsigned off, int size); void cfgw(unsigned off, uint32_t v, int size);
	uint32_t mine(unsigned o, int n) { return inactive ? ~0u : cfg(o, n); } void minew(unsigned o, uint32_t v, int n) { if (!inactive) cfgw(o, v, n); }   // IOPCIFamily, configAccess()
	UInt32 configRead32(int o) { return mine(o, 4); } UInt16 configRead16(int o) { return mine(o, 2); } UInt8 configRead8(int o) { return mine(o, 1); }
	void configWrite32(int o, UInt32 v) { minew(o, v, 4); } void configWrite16(int o, UInt16 v) { minew(o, v, 2); } void configWrite8(int o, UInt8 v) { minew(o, v, 1); }
	UInt32 extendedConfigRead32(uint64_t o) { return mine(o, 4); } void extendedConfigWrite32(uint64_t o, UInt32 v) { minew(o, v, 4); }
	bool setBusMasterEnable(bool on); bool setMemoryEnable(bool on); bool setIOEnable(bool on, bool exclusive = false);
	bool hasPCIPowerManagement(IOOptionBits = 0) { return true; } unsigned sleepState = 0; IOReturn enablePCIPowerManagement(IOOptionBits s) { sleepState = s; return 0; }   // what IOPCIFamily writes at sleep
	bool isopen = false; bool open(IOService *) { return isopen = true; } void close(IOService *) override { isopen = false; } bool isOpen(IOService * = NULL) override { return isopen; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int reg, IOOptionBits = 0); IODeviceMemory *getDeviceMemoryWithRegister(int reg);
	UInt32 findPCICapability(UInt8 id, UInt8 *off = NULL); UInt32 extendedFindPCICapability(UInt32, uint64_t *) { return 0; }
	IOReturn getInterruptType(int i, int *type) { if (i > 1) return kIOReturnNoResources; *type = i ? kIOInterruptTypePCIMessaged : 0; if (i && !findPCICapability(5)) return kIOReturnNoResources; return 0; }
	IOReturn configureInterrupts(int type, int, int, int = 0) { return type == kIOInterruptTypePCIMessagedX ? kIOReturnUnsupported : 0; }
	UInt8 getBusNumber() { return 0; } UInt8 getDeviceNumber() { return 4; } UInt8 getFunctionNumber() { return 0; }
};

void clock_get_uptime(uint64_t *t); uint64_t mach_absolute_time(void); void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns);
struct IOEventSource : OSObject { IOService *owner = NULL; bool enabled = true, added = false; virtual void enable() { enabled = true; } virtual void disable() { enabled = false; } };
struct IOTimerEventSource : IOEventSource {
	typedef void (*Action)(OSObject *, IOTimerEventSource *); Action act; uint64_t due = 0;
	static IOTimerEventSource *timerEventSource(OSObject *o, Action a) { if (fakeFail()) return NULL; auto *t = new IOTimerEventSource; t->owner = (IOService *)o; t->act = a; return t; }
	IOReturn setTimeoutMS(UInt32 ms); IOReturn setTimeoutUS(UInt32 us); void cancelTimeout() { due = 0; }
};
void macosRegistersInterrupt(IOService *provider);   // as 27.3 does: a message interrupt switches the card's bus mastering on
struct IOInterruptEventSource : IOEventSource {
	typedef void (*Action)(OSObject *, IOInterruptEventSource *, int); Action act; IOService *prov = NULL; int index = 0; bool pending = false;
	static IOInterruptEventSource *interruptEventSource(OSObject *o, Action a, IOService *p = NULL, int i = 0) { if (fakeFail()) return NULL; auto *t = new IOInterruptEventSource; t->owner = (IOService *)o; t->act = a; t->prov = p; t->index = i; t->enabled = !p; macosRegistersInterrupt(p); return t; }
	void interruptOccurred(void *, IOService *, int) { pending = true; }
};
struct IOFilterInterruptEventSource : IOInterruptEventSource {
	typedef bool (*Filter)(OSObject *, IOFilterInterruptEventSource *); Filter filt;
	static IOFilterInterruptEventSource *filterInterruptEventSource(OSObject *o, IOInterruptEventSource::Action a, Filter f, IOService *p, int i = 0) { if (fakeFail()) return NULL; auto *t = new IOFilterInterruptEventSource; t->owner = (IOService *)o; t->act = a; t->filt = f; t->prov = p; t->index = i; t->enabled = false; macosRegistersInterrupt(p); return t; }
	void enable() override; void signalInterrupt() { pending = true; } bool getAutoDisable() { return false; }
};
typedef IOInterruptEventSource::Action IOInterruptEventAction; typedef IOFilterInterruptEventSource::Filter IOFilterInterruptAction;
struct IOWorkLoop : OSObject {
	IOEventSource *src[16] = {};
	static IOWorkLoop *workLoop() { if (fakeFail()) return NULL; return new IOWorkLoop; }
	IOReturn addEventSource(IOEventSource *e) { for (auto &s : src) if (!s) { s = e; e->added = true; return 0; } return 1; }
	IOReturn removeEventSource(IOEventSource *e) { for (auto &s : src) if (s == e) s = NULL; e->added = false; return 0; }
	typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *);
	IOReturn runAction(Action a, OSObject *o, void *b = 0, void *c = 0, void *d = 0, void *e = 0) { return a(o, b, c, d, e); }
	bool inGate() { return true; } bool onThread() { return true; }
};

struct IOEthernetAddress { UInt8 bytes[6]; }; struct ether_header_fake { uint8_t b[14]; };
struct IONetworkStats { UInt32 inputPackets, inputErrors, outputPackets, outputErrors, collisions; };
struct IOEthernetStats { struct { UInt32 alignmentErrors, fcsErrors, singleCollisionFrames, multipleCollisionFrames, sqeTestErrors, deferredTransmissions, lateCollisions, excessiveCollisions, internalMacTransmitErrors, carrierSenseErrors, frameTooLongs, internalMacReceiveErrors, etherStatsEtherStatsHighCapacityPkts, missedFrames; } dot3StatsEntry;
	struct { UInt32 overruns, watchdogTimeouts, frameTooShorts, collisionErrors, phyErrors, timeouts, interrupts, resets, resourceErrors; } dot3RxExtraEntry;
	struct { UInt32 underruns, jabbers, phyErrors, timeouts, interrupts, resets, resourceErrors; } dot3TxExtraEntry; };
struct IONetworkData : OSObject { uint64_t room[64] = {}; void *getBuffer() { return room; } };
struct IONetworkMedium : OSObject { IOMediumType type; uint64_t speed; UInt32 index;
	static IONetworkMedium *medium(IOMediumType t, uint64_t s, UInt32 = 0, UInt32 i = 0, const char * = 0) { if (fakeFail()) return NULL; auto *m = new IONetworkMedium; m->type = t; m->speed = s; m->index = i; return m; }
	static bool addMedium(OSDictionary *, const IONetworkMedium *m) { const_cast<IONetworkMedium *>(m)->retain(); if (offers < 16) offered[offers++] = m; return true; }
	static inline const IONetworkMedium *offered[16]; static inline unsigned offers;   // what the driver offers macOS; a medium that isn't in here is gone
	IOMediumType getType() const { return type; } uint64_t getSpeed() const { return speed; } UInt32 getIndex() const { return index; } };
struct ifnet_fake; typedef ifnet_fake *ifnet_t;
struct ifnet_stat_increment_param { uint32_t packets_in, bytes_in, errors_in, packets_out, bytes_out, errors_out, collisions, dropped; };
static inline int ifnet_stat_increment_in(ifnet_t, uint32_t, uint32_t, uint32_t) { return 0; }
struct IONetworkInterface : IOService { enum { kInputOptionQueuePacket = 1 }; IONetworkData st, est;
	IONetworkData *getParameter(const char *k) { return strcmp(k, kIONetworkStatsKey) ? &est : &st; } ifnet_t getIfnet() { return NULL; }
	UInt32 inputPacket(mbuf_t m, UInt32 = 0, IOOptionBits = 0, void * = 0); UInt32 flushInputQueue() { return 0; } bool setExtendedFlags(UInt32, UInt32) { return true; }
	UInt32 getFlags() { return 0; } };
struct IOEthernetInterface : IONetworkInterface {};
struct IOOutputQueue : OSObject { bool stalled = false, running = false; unsigned capacity = 0;
	virtual bool start() { running = true; stalled = false; return true; } virtual bool stop() { running = false; return true; }
	virtual UInt32 flush(); virtual bool setCapacity(UInt32 n) { capacity = n; return true; } virtual bool service(IOOptionBits = 0); };
struct IOBasicOutputQueue : IOOutputQueue { enum { kServiceAsync = 1 }; UInt32 getSize() const; };
struct IOGatedOutputQueue : IOBasicOutputQueue { static IOGatedOutputQueue *withTarget(void *, IOWorkLoop *, UInt32 = 0) { if (fakeFail()) return NULL; return new IOGatedOutputQueue; } };
struct IOEthernetController : IOService {
	enum { kChecksumFamilyTCPIP = 1, kChecksumIP = 1, kChecksumTCP = 2, kChecksumUDP = 4, kChecksumTCPNoPseudoHeader = 0x100, kChecksumUDPNoPseudoHeader = 0x200, kChecksumTCPSum16 = 0x1000, kChecksumTCPIPv6 = 0x20, kChecksumUDPIPv6 = 0x40 };
	IOOutputQueue *fq = NULL; UInt32 link = 0; uint64_t speed = 0;
	bool start(IOService *) override { if (!createWorkLoop()) return false; fq = createOutputQueue(); return true; } void stop(IOService *) override {}
	void free() override { if (fq) fq->release(); fq = NULL; delete this; }
	virtual IOReturn enable(IONetworkInterface *) = 0; virtual IOReturn disable(IONetworkInterface *) = 0; virtual UInt32 outputPacket(mbuf_t, void *) = 0;
	virtual bool createWorkLoop() = 0; virtual IOWorkLoop *getWorkLoop() const = 0; virtual IOOutputQueue *createOutputQueue() = 0;
	virtual bool configureInterface(IONetworkInterface *) { return true; }
	virtual IOReturn getHardwareAddress(IOEthernetAddress *) = 0; virtual IOReturn setHardwareAddress(const IOEthernetAddress *) { return kIOReturnUnsupported; }
	virtual IOReturn setPromiscuousMode(bool) { return 0; } virtual IOReturn setMulticastMode(bool) { return 0; } virtual IOReturn setMulticastList(IOEthernetAddress *, UInt32) { return 0; }
	virtual IOReturn selectMedium(const IONetworkMedium *) { return 0; } virtual const OSString *newVendorString() const { return NULL; } virtual const OSString *newModelString() const { return NULL; }
	virtual IOReturn getChecksumSupport(UInt32 *, UInt32, bool) { return 0; } virtual IOReturn getMaxPacketSize(UInt32 *) const { return 0; } virtual IOReturn getMinPacketSize(UInt32 *) const { return 0; }
	virtual UInt32 getFeatures() const { return 0; } virtual IOReturn setMaxPacketSize(UInt32) { return 0; } virtual const OSString *newRevisionString() const { return NULL; }
	IOOutputQueue *getOutputQueue() { return fq; } mbuf_t allocatePacket(UInt32 n); void freePacket(mbuf_t m, IOOptionBits = 0);
	bool attachInterface(IONetworkInterface **i, bool = true); void detachInterface(IONetworkInterface *, bool = true) {}
	bool publishMediumDictionary(const OSDictionary *) { return true; } bool setLinkStatus(UInt32 s, const IONetworkMedium *m = NULL, uint64_t sp = 0, OSObject * = NULL) { link = s; speed = sp; if (m) known(m); return true; }
	bool badMedium = false; void known(const IONetworkMedium *m) { for (unsigned i = 0; i < IONetworkMedium::offers; i++) if (IONetworkMedium::offered[i] == m) return; badMedium = true; }
	bool setSelectedMedium(const IONetworkMedium *m) { if (m) known(m); return true; } bool setCurrentMedium(const IONetworkMedium *m) { if (m) known(m); return true; } const IONetworkMedium *getCurrentMedium() { return NULL; } const IONetworkMedium *getSelectedMedium() { return NULL; }
	void getPacketBufferConstraints(void *) {} void getChecksumDemand(const mbuf_t m, UInt32, UInt32 *d, void * = NULL) { *d = fakeDemand(m); } bool setChecksumResult(mbuf_t m, UInt32, UInt32, UInt32 good, UInt32 = 0, UInt32 = 0) { fakeResult(m, good); return true; }
};
IOEthernetController *fakeDriver();
#endif
