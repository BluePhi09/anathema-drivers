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
enum { kIOReturnSuccess = 0, kIOReturnError = -1, kIOReturnBusy = -2, kIOReturnUnsupported = -3, kIOReturnTimeout = -4, kIOReturnOffline = -5 };
enum { kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 16, kIOMemoryMapperNone = 0x800, kIOInterruptTypePCIMessaged = 0x10000 };
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigSubSystemVendorID = 0x2c, kIOPCIConfigBaseAddress0 = 0x10 };
#define FOURCC(a, b, c, d) ((UInt32)(a) << 24 | (b) << 16 | (c) << 8 | (d))
enum : UInt32 { kIOAudioSelectorControlSelectionValueInternalSpeaker = FOURCC('i','s','p','k'),
	kIOAudioSelectorControlSelectionValueHeadphones = FOURCC('h','d','p','n'), kIOAudioSelectorControlSelectionValueLine = FOURCC('l','i','n','e'),
	kIOAudioSelectorControlSelectionValueInternalMicrophone = FOURCC('i','m','i','c'),
	kIOAudioSelectorControlSelectionValueExternalMicrophone = FOURCC('e','m','i','c'), kIOAudioDeviceTransportTypeBuiltIn = FOURCC('b','l','t','n') };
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
extern uint64_t waited;	// microseconds
static inline void IODelay(unsigned us) { waited += us; hostDelay(); }
static inline void IOSleep(unsigned ms) { waited += ms * 1000; hostDelay(); }
static inline void *IOMalloc(size_t n) { return malloc(n); }
static inline void IOFree(void *p, size_t) { free(p); }
static inline void bzero_(void *p, size_t n) { memset(p, 0, n); }
#undef bzero
#define bzero bzero_
#undef bcopy
#define bcopy(a, b, n) memmove(b, a, n)
static inline void clock_get_uptime(AbsoluteTime *t) { static AbsoluteTime n; *t = n += 1000; }
static inline void nanoseconds_to_absolutetime(UInt64 n, UInt64 *t) { *t = n; }

struct OSObject { int refs = 1; virtual ~OSObject() {} virtual void free() { delete this; } void retain() { refs++; } void release() { if (!--refs) free(); }
	void *operator new(size_t n) { return calloc(1, n); } void operator delete(void *p) { ::free(p); } };
struct OSNumber : OSObject { UInt32 v; static OSNumber *withNumber(UInt32 v, int) { OSNumber *n = new OSNumber; n->v = v; return n; } };
struct IOLock { int held; };
static inline IOLock *IOLockAlloc() { return (IOLock *)calloc(1, sizeof(IOLock)); }
static inline void IOLockFree(IOLock *l) { ::free(l); }
static inline void IOLockLock(IOLock *l) { if (l->held++) { puts("lock taken twice"); abort(); } }
static inline void IOLockUnlock(IOLock *l) { l->held--; }
static int kernel_task;
struct IOBufferMemoryDescriptor : OSObject {
	void *p; UInt64 pa;
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, int, size_t n, UInt64) { static UInt64 next = 0x10000000; auto *m = new IOBufferMemoryDescriptor; m->p = calloc(1, n); m->pa = next; next += n + 65536; return m; }
	IOReturn prepare() { return 0; } void complete() {} void *getBytesNoCopy() { return p; }
	UInt64 getPhysicalSegment(IOByteCount, IOByteCount *l, IOOptionBits) { *l = 0; return pa; }
	void free() { ::free(p); OSObject::free(); }
};
struct IOEventSource : OSObject {};
struct IOInterruptEventSource : IOEventSource { void enable() {} void disable() {} };
struct IOWorkLoop { IOReturn addEventSource(IOEventSource *) { return 0; } void removeEventSource(IOEventSource *) {} };
struct IOFilterInterruptEventSource : IOInterruptEventSource { int pending;
	template <class A, class B, class C, class D> static IOFilterInterruptEventSource *filterInterruptEventSource(A, B, C, D, int) { return new IOFilterInterruptEventSource; }
	void signalInterrupt() { pending = 1; } };
struct IOTimerEventSource : IOEventSource { bool armed; template <class A, class B> static IOTimerEventSource *timerEventSource(A, B) { return new IOTimerEventSource; }
	void setTimeoutMS(int) { armed = true; } void cancelTimeout() { armed = false; } };
struct IOMemoryMap : OSObject { uintptr_t va; uintptr_t getVirtualAddress() { return va; } };
struct IOService : OSObject {};
struct IOPCIDevice : IOService { UInt8 cfg[256]; void *bar;
	UInt8 configRead8(int o) { return cfg[o]; } UInt16 configRead16(int o) { return cfg[o] | cfg[o + 1] << 8; } UInt32 configRead32(int o) { return configRead16(o) | (UInt32)configRead16(o + 2) << 16; }
	void configWrite8(int o, UInt8 v) { cfg[o] = v; } void configWrite16(int o, UInt16 v) { cfg[o] = v; cfg[o + 1] = v >> 8; } void setMemoryEnable(bool) {} void setBusMasterEnable(bool) {}
	IOReturn getInterruptType(int i, int *t) { *t = kIOInterruptTypePCIMessaged; return i ? -1 : 0; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int) { auto *m = new IOMemoryMap; m->va = (uintptr_t)bar; return m; } };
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
	void addAvailableSelection(SInt32, const char *) {} void removeAvailableSelection(SInt32) {} };
struct IOAudioEngine : IOService { std::vector<IOAudioControl *> *controls;
	bool init(void *) { return true; } virtual bool initHardware(IOService *) { return true; }
	void setSampleRate(IOAudioSampleRate *) {} void setNumSampleFramesPerBuffer(UInt32) {} void setClockIsStable(bool) {} void setDescription(const char *) {} void setSampleOffset(UInt32) {}
	IOReturn addAudioStream(IOAudioStream *) { return 0; } void takeTimeStamp(bool = true, AbsoluteTime * = nullptr) {}
	void addDefaultAudioControl(IOAudioControl *c) { c->retain(); if (!controls) controls = new std::vector<IOAudioControl *>; controls->push_back(c); } };
struct IOAudioDevice : IOService { IOWorkLoop loop; virtual bool initHardware(IOService *) { return true; } virtual void stop(IOService *) {} IOWorkLoop *getWorkLoop() { return &loop; }
	IOReturn activateAudioEngine(IOAudioEngine *e) { return e->initHardware(this) ? 0 : -1; }
	void setDeviceName(const char *) {} void setDeviceShortName(const char *) {} void setManufacturerName(const char *) {} void setDeviceModelName(const char *) {} void setDeviceTransportType(UInt32) {} };
template <class... A> static inline void IOAF_Float32ToNativeInt16(A...) {}
template <class... A> static inline void IOAF_Float32ToNativeInt32(A...) {}
template <class... A> static inline void IOAF_NativeInt16ToFloat32(A...) {}
template <class... A> static inline void IOAF_NativeInt32ToFloat32(A...) {}
