// The little of IOKit and IOAudioFamily that AnathemaHDA.cpp touches, for a test on the build host (laptops.sh).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdarg.h>
#include <map>
#include <vector>
#include <string>
typedef uint8_t UInt8; typedef uint16_t UInt16; typedef uint32_t UInt32; typedef uint64_t UInt64;
typedef int16_t SInt16; typedef int32_t SInt32; typedef int64_t SInt64; typedef uint64_t AbsoluteTime; typedef unsigned char u_char;
typedef int IOReturn; typedef uint32_t IOOptionBits; typedef uint64_t IOByteCount; typedef uint32_t IOFixed; typedef uint64_t vm_size_t;
#define PAGE_SIZE 4096
#define PAGE_MASK 4095
#define IOMin(a, b) ((a) < (b) ? (a) : (b))
#define IOMax(a, b) ((a) > (b) ? (a) : (b))
enum { kIOReturnSuccess = 0, kIOReturnNotResponding = (int)0xe00002ed, kIOReturnError = -1, kIOReturnBusy = -2, kIOReturnUnsupported = -3, kIOReturnTimeout = -4, kIOReturnOffline = -5 };
enum { kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 16, kIOMemoryMapperNone = 0x800, kIOInterruptTypePCIMessaged = 0x10000 };
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigCommand = 4, kIOPCIMSICapability = 5, kIOPCIMSIXCapability = 0x11,
	kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart = 2 };
#define FOURCC(a, b, c, d) ((UInt32)(a) << 24 | (b) << 16 | (c) << 8 | (d))
enum : UInt32 { kIOAudioSelectorControlSelectionValueInternalSpeaker = FOURCC('i','s','p','k'),
	kIOAudioSelectorControlSelectionValueHeadphones = FOURCC('h','d','p','n'), kIOAudioSelectorControlSelectionValueExternalSpeaker = FOURCC('e','s','p','k'), kIOAudioSelectorControlSelectionValueLine = FOURCC('l','i','n','e'),
	kIOAudioSelectorControlSelectionValueInternalMicrophone = FOURCC('i','m','i','c'),
	kIOAudioSelectorControlSelectionValueExternalMicrophone = FOURCC('e','m','i','c'), kIOAudioDeviceTransportTypeBuiltIn = FOURCC('b','l','t','n'), kIOAudioDeviceTransportTypeHdmi = FOURCC('h','d','m','i') };
enum { kIOAudioStreamDirectionOutput, kIOAudioStreamDirectionInput, kIOAudioControlUsageOutput, kIOAudioControlUsageInput,
	kIOAudioControlChannelIDAll = 0, kIOAudioStreamSampleFormatLinearPCM = 1, kIOAudioStreamNumericRepresentationSignedInt = 1,
	kIOAudioStreamAlignmentHighByte = 1, kIOAudioStreamByteOrderLittleEndian = 1 };
enum IOAudioDevicePowerState { kIOAudioDeviceSleep, kIOAudioDeviceIdle, kIOAudioDeviceActive };
#define kIOAudioControlChannelNameAll "All"
#define override
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, s)
#define OSDynamicCast(t, p) dynamic_cast<t *>(p)
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)

extern bool quiet; extern std::string said;
extern void hostDelay();	// the machine moves on whenever the driver waits
static inline void IOLog(const char *f, ...) { char b[400]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); said += b; if (!quiet) fputs(b, stdout); }
extern uint64_t waited, spun;	// microseconds, and those with a processor kept busy
extern int failAlloc;	// this many allocations from now on one fails
static inline bool noMemory() { return failAlloc && !--failAlloc; }
static inline void IODelay(unsigned us) { waited += us; spun += us; hostDelay(); }
static inline void IOSleep(unsigned ms) { waited += ms * 1000; hostDelay(); }
static inline void *IOMalloc(size_t n) { return noMemory() ? nullptr : malloc(n); }
static inline void IOFree(void *p, size_t) { free(p); }
static inline void bzero_(void *p, size_t n) { memset(p, 0, n); }
#undef bzero
#define bzero bzero_
#undef bcopy
#define bcopy(a, b, n) memmove(b, a, n)
static inline void clock_get_uptime(AbsoluteTime *t) { static AbsoluteTime n; *t = waited * 1000 + (n += 1); }	// nanoseconds
static inline void absolutetime_to_nanoseconds(UInt64 t, UInt64 *n) { *n = t; }
static inline void nanoseconds_to_absolutetime(UInt64 n, UInt64 *t) { *t = n; }

struct OSObject { int refs = 1; virtual ~OSObject() {} virtual void free() { delete this; } void retain() { refs++; } void release() { if (!--refs) free(); }
	void *operator new(size_t n) { return calloc(1, n); } void operator delete(void *p) { ::free(p); } };
struct OSNumber : OSObject { UInt32 v; static OSNumber *withNumber(UInt32 v, int) { OSNumber *n = new OSNumber; n->v = v; return n; } };
struct IOLock { int held; };
static inline IOLock *IOLockAlloc() { return noMemory() ? nullptr : (IOLock *)calloc(1, sizeof(IOLock)); }
static inline void IOLockFree(IOLock *l) { ::free(l); }
static inline void IOLockLock(IOLock *l) { if (l->held++) { puts("lock taken twice"); abort(); } }
static inline void IOLockUnlock(IOLock *l) { l->held--; }
static int kernel_task;
static UInt64 nextPhysical = 0x10000000;	// newMachine() starts again: hundreds of machines do not fit below 4 GB
struct IOBufferMemoryDescriptor : OSObject {
	void *p; UInt64 pa;
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, int, size_t n, UInt64) { UInt64 &next = nextPhysical; if (noMemory()) return nullptr; auto *m = new IOBufferMemoryDescriptor; m->p = calloc(1, n); m->pa = next; next += n + 65536; return m; }
	IOReturn prepare() { return 0; } void complete() {} void *getBytesNoCopy() { return p; }
	UInt64 getPhysicalSegment(IOByteCount, IOByteCount *l, IOOptionBits) { *l = 0; return pa; }
	void free() { ::free(p); OSObject::free(); }
};
struct IOEventSource : OSObject {};
struct IOInterruptEventSource : IOEventSource { void enable() {} void disable() {} };
struct IOWorkLoop { typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *); IOReturn runAction(Action f, OSObject *o, void *a) { return f(o, a, 0, 0, 0); } IOReturn addEventSource(IOEventSource *) { return 0; } void removeEventSource(IOEventSource *) {} };
inline int soundServer; static inline void proc_name(int pid, char *b, int n) { if (soundServer && pid == soundServer) snprintf(b, n, "coreaudiod"); }
struct IOFilterInterruptEventSource : IOInterruptEventSource { int pending;
	template <class A, class B, class C, class D> static IOFilterInterruptEventSource *filterInterruptEventSource(A, B, C, D, int) { return noMemory() ? nullptr : new IOFilterInterruptEventSource; }
	void signalInterrupt() { pending = 1; } };
extern int gpuArg;
extern const char *offArg;	// what anx_off= says at this start
static inline bool PE_parse_boot_argn(const char *n, void *v, int len) { if (!strcmp(n, "anx_off")) { if (offArg) snprintf((char *)v, len, "%s", offArg); return offArg; } *(int *)v = gpuArg; return gpuArg; }
struct IOTimerEventSource : IOEventSource { bool armed; int ms; template <class A, class B> static IOTimerEventSource *timerEventSource(A, B) { return noMemory() ? nullptr : new IOTimerEventSource; }
	void setTimeoutMS(int t) { armed = true; ms = t; } void cancelTimeout() { armed = false; } };
struct IOMemoryMap : OSObject { UInt64 getLength() { return 0x4000; } uintptr_t va; uintptr_t getVirtualAddress() { return va; } };
struct IOService : OSObject { std::string left; void setProperty(const char *k, bool) { left = k; } bool getProperty(const char *k) { return left == k; } IOService *above, *below; bool ending; bool isInactive() { return ending; } IOService *getProvider() { return above; } IOService *getChildEntry(int) { return below; }
	virtual int getPowerState() { return 2; } virtual void detachFromChild(IOService *) { below = nullptr; } virtual void detach(IOService *p) { p->detachFromChild(this); } };
enum { gIOServicePlane, kIOPCIDeviceOnState = 2, kIOPCIPCIExpressCapability = 0x10 };
struct IOPCIBridge : IOService {};
struct IOPCIDevice : IOService { UInt8 cfg[256]; void *bar;
	int space; UInt16 configRead16(int, int o) { return configRead16(o); } void configWrite16(int, int o, UInt16 v) { configWrite16(o, v); }	// through the bridge
	// as IOPCIFamily: a driver that lets go leaves a mark, and with it the next look for drivers resets the device first
	bool marked, flr; int power, resets, asked; int getPowerState() override { return power; }
	void detachFromChild(IOService *c) override { if (!ending && c->ending) marked = true; IOService::detachFromChild(c); }
	IOReturn getResources() { asked++; if (power != 2) return -1; if (marked && !below) { marked = false; resets++; if (!flr && !dynamic_cast<IOPCIDevice *>(above->above)) return -1; } return 0; }
	bool msi = false;	// a message interrupt at 0x60, 64-bit address, no mask: as Intel's sound chips have it
	UInt8 findPCICapability(UInt8 id, UInt8 *o) { if (id == kIOPCIMSICapability && msi) { *o = 0x60; return id; } if (id != kIOPCIPCIExpressCapability || !flr) return 0; *o = 0x40; cfg[0x47] = 0x10; return id; }
	int cfgReads; UInt8 configRead8(int o) { cfgReads++; return cfg[o]; } UInt16 configRead16(int o) { cfgReads++; return cfg[o] | cfg[o + 1] << 8; } UInt32 configRead32(int o) { return configRead16(o) | (UInt32)configRead16(o + 2) << 16; }
	struct {} space;	// with it the bridge is asked (shared/pci_quiet.h)
	template <class S> UInt16 configRead16(S, int o) { return configRead16(o); } template <class S> void configWrite16(S, int o, UInt16 v) { configWrite16(o, v); }
	void configWrite8(int o, UInt8 v) { cfg[o] = v; } void configWrite16(int o, UInt16 v) { cfg[o] = v; cfg[o + 1] = v >> 8; } void setMemoryEnable(bool) {} void setBusMasterEnable(bool) {}
	void configWrite32(int o, UInt32 v) { configWrite16(o, v); configWrite16(o + 2, v >> 16); if (o == 0x10 && v && addressed) addressed(); } void (*addressed)();
	IOReturn getInterruptType(int i, int *t) { *t = kIOInterruptTypePCIMessaged; return i ? -1 : 0; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int) { if (noMemory()) return nullptr; auto *m = new IOMemoryMap; m->va = (uintptr_t)bar; return m; } };
struct IOAudioSampleRate { UInt32 whole, fraction; };
struct IOAudioStreamFormat { UInt32 fNumChannels, fSampleFormat, fNumericRepresentation; UInt8 fBitDepth, fBitWidth, fAlignment, fByteOrder; bool fIsMixable; };
struct IOAudioEngine;
struct IOAudioStream : OSObject { bool initWithAudioEngine(IOAudioEngine *, int, int) { return true; } void addAvailableFormat(IOAudioStreamFormat *, IOAudioSampleRate *, IOAudioSampleRate *) {}
	void setSampleBuffer(void *, UInt32) {} IOReturn setFormat(IOAudioStreamFormat *) { return 0; } };
struct IOAudioControl : OSObject { typedef IOReturn (*IntValueChangeHandler)(OSObject *, IOAudioControl *, SInt32, SInt32); IntValueChangeHandler h; OSObject *t; SInt32 v, lo, hi; int kind;
	void setValueChangeHandler(IntValueChangeHandler f, OSObject *o) { h = f; t = o; } SInt32 getIntValue() { return v; } void hardwareValueChanged(OSNumber *n) { v = n->v; } };
struct IOAudioLevelControl : IOAudioControl { static IOAudioLevelControl *createVolumeControl(SInt32 v, SInt32 lo, SInt32 hi, IOFixed, IOFixed, UInt32, const char *, UInt32, UInt32) { auto *c = new IOAudioLevelControl; c->v = v; c->lo = lo; c->hi = hi; c->kind = 1; return c; } };
struct IOAudioToggleControl : IOAudioControl { static IOAudioToggleControl *createMuteControl(bool v, UInt32, const char *, UInt32, UInt32) { auto *c = new IOAudioToggleControl; c->v = v; c->kind = 2; return c; } };
struct IOAudioSelectorControl : IOAudioControl { static IOAudioSelectorControl *make(SInt32 v) { auto *c = new IOAudioSelectorControl; c->v = v; c->kind = 3; return c; }
	static IOAudioSelectorControl *createInputSelector(SInt32 v, UInt32, const char *) { return make(v); } static IOAudioSelectorControl *createOutputSelector(SInt32 v, UInt32, const char *) { return make(v); }
	std::map<SInt32, std::string> offered; void addAvailableSelection(SInt32 c, const char *n) { offered[c] = n; } void removeAvailableSelection(SInt32 c) { offered.erase(c); } };
struct OSArray { std::vector<OSObject *> v; unsigned getCount() { return v.size(); } OSObject *getObject(unsigned i) { return v[i]; }
	void setObject(OSObject *o) { o->retain(); v.push_back(o); } void removeObject(unsigned i) { OSObject *o = v[i]; v.erase(v.begin() + i); o->release(); } };
struct IOAudioEngine : IOService { std::vector<IOAudioControl *> *controls; UInt32 index_; bool started, inactive; std::string *description;
	static std::vector<IOAudioEngine *> &shown() { static std::vector<IOAudioEngine *> v; return v; } virtual void registerService(IOOptionBits = 0) { shown().push_back(this); }
	virtual void setIndex(UInt32 i) { index_ = i; } virtual IOReturn performAudioEngineStart() { return 0; } virtual IOReturn performAudioEngineStop() { return 0; }
	IOReturn startAudioEngine() { IOReturn r = performAudioEngineStart(); started = !r; return r; } void stopAudioEngine() { if (started) performAudioEngineStop(); started = false; }
	void terminate() { inactive = true; release(); }	// the reference of its place in the registry
	bool init(void *) { return true; } virtual bool initHardware(IOService *) { return true; }
	void setSampleRate(IOAudioSampleRate *) {} void setNumSampleFramesPerBuffer(UInt32) {} void setClockIsStable(bool) {} void setDescription(const char *s) { description = new std::string(s); } void setSampleOffset(UInt32) {}
	IOReturn addAudioStream(IOAudioStream *) { return 0; } void takeTimeStamp(bool = true, AbsoluteTime * = nullptr) {}
	void addDefaultAudioControl(IOAudioControl *c) { c->retain(); if (!controls) controls = new std::vector<IOAudioControl *>; controls->push_back(c); } };
struct IOAudioDevice : IOService { IOWorkLoop loop; OSArray *audioEngines; std::string *deviceName; virtual bool initHardware(IOService *) { return true; } virtual void stop(IOService *) {} IOWorkLoop *getWorkLoop() { return &loop; }
	void deactivateAllAudioEngines() { if (audioEngines) { for (auto *o : audioEngines->v) { ((IOAudioEngine *)o)->inactive = true; o->release(); } audioEngines->v.clear(); } }
	IOReturn activateAudioEngine(IOAudioEngine *e) { if (!e->initHardware(this)) return -1; if (!audioEngines) audioEngines = new OSArray; e->retain(); audioEngines->setObject(e); e->setIndex(audioEngines->getCount() - 1); e->registerService(); return 0; }
	void setDeviceName(const char *s) { deviceName = new std::string(s); } void setDeviceShortName(const char *) {} void setManufacturerName(const char *) {} void setDeviceModelName(const char *) {} void setDeviceTransportType(UInt32) {} };
template <class... A> static inline void IOAF_Float32ToNativeInt16(A...) {}
template <class... A> static inline void IOAF_Float32ToNativeInt32(A...) {}
template <class... A> static inline void IOAF_NativeInt16ToFloat32(A...) {}
template <class... A> static inline void IOAF_NativeInt32ToFloat32(A...) {}
