/*
 * anx_abi_base.h: what the generated class declarations (anx_abi_gen.h) need, and our declarations of the
 * IOSkywalkFamily / IO80211Family / corecapture objects we only *use* (never subclass).
 *
 * Clean-room: written from the interface spec (01-linking §2, §6, §7; 04-datapath; 06 §3) and the public SDK
 * headers. Non-virtual functions are declared as free functions with an asm label naming the exported symbol
 * the spec lists; member functions take their object explicitly as the first argument (`self`), static
 * factories don't. That keeps the calling convention explicit instead of guessing a class layout.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOEventSource.h>
#include <IOKit/network/IOEthernetController.h>
#include <libkern/c++/OSMetaClass.h>
#include <net/ethernet.h>
#include "apple80211_types.h"

/* types that only appear as pointers/references in the slots we declare */
struct mloAddrArray;        /* SET_MAC_ADDRESS payload: first 6 bytes = station MAC (02 §4.4) */
struct apple80211_debug_command;
class IO80211SkywalkInterface;
class IO80211Controller;

/* ---- IO80211WorkQueue: an IOWorkLoop subclass made by the family's static factory (01 §6.1) ---- */
class IO80211WorkQueue : public IOWorkLoop {
public:
	/* never instantiated by us; the layout beyond IOWorkLoop is opaque (size 0x50) */
};
extern "C++" IO80211WorkQueue *anx_IO80211WorkQueue_workQueue() __asm__("__ZN16IO80211WorkQueue9workQueueEv");

/*
 * Two objects the family makes and never lets go of. The glue (one per interface) and its event sources hold each other:
 * the family's stop() ends two of the four, only freeResources() the rest. The agent (one per controller) keeps our log
 * stream. The glue has no getter.
 */
extern "C++" void anx_IO80211Glue_freeResources(OSObject *self) __asm__("__ZN11IO80211Glue13freeResourcesEv");
extern "C" uintptr_t anx_IO80211Glue_vtable[] __asm__("__ZTV11IO80211Glue");
extern "C" uint64_t kvtophys(uintptr_t va);
extern "C++" void anx_IO80211RNGAgent_stop(OSObject *self) __asm__("__ZN15IO80211RNGAgent4stopEv");
extern "C++" void anx_IO80211RNGAgent_freeResources(OSObject *self) __asm__("__ZN15IO80211RNGAgent13freeResourcesEv");
extern "C++" OSObject *anx_IO80211Controller_getRNGAgent(IO80211Controller *self)
    __asm__("__ZN17IO80211Controller11getRNGAgentEv");

/* ---- corecapture (06 §3) ---- */
class CCPipe : public OSObject {};
class CCLogPipe : public CCPipe {};
class CCDataPipe : public CCPipe {};
class CCStream : public OSObject {};
class CCLogStream : public CCStream {};
class CCDataStream : public CCStream {};
class CCFaultReporter : public OSObject {};
struct CCPipeOptions { uint8_t b[0x350]; };     /* offsets in 06 §3.2 */
struct CCStreamOptions { uint8_t b[0x358]; };   /* offsets in 06 §3.3 */
extern "C++" CCPipe *anx_CCPipe_withOwnerNameCapacity(IOService *owner, const char *ownerName, const char *pipeName,
    const CCPipeOptions *opts) __asm__("__ZN6CCPipe21withOwnerNameCapacityEP9IOServicePKcS3_PK13CCPipeOptions");
extern "C++" CCStream *anx_CCStream_withPipeAndName(CCPipe *pipe, const char *name, const CCStreamOptions *opts)
    __asm__("__ZN8CCStream15withPipeAndNameEP6CCPipePKcPK15CCStreamOptions");
extern "C++" CCFaultReporter *anx_CCFaultReporter_withStreamWorkloop(CCDataStream *s, IOWorkLoop *wl)
    __asm__("__ZN15CCFaultReporter18withStreamWorkloopEP12CCDataStreamP10IOWorkLoop");
/* gives back what the reporter holds: its data stream and its sources on the work loop */
extern "C++" void anx_CCFaultReporter_freeResources(CCFaultReporter *self) __asm__("__ZN15CCFaultReporter13freeResourcesEv");
/* 06 §3.1 step 7 / 01 §6.3: CCPipe slots 269/270, not overridden by CCLogPipe/CCDataPipe, so direct calls. A data pipe
 * that is never started has no notify timer, and the first fault report panics in enqueueBlob (06 §3.4). */
extern "C++" bool anx_CCPipe_startPipe(CCPipe *self) __asm__("__ZN6CCPipe9startPipeEv");
extern "C++" void anx_CCPipe_stopPipe(CCPipe *self) __asm__("__ZN6CCPipe8stopPipeEv");
/* the family's wrapper around a CCFaultReporter; this is what controller slot 432 returns (06 §3.1 step 6) */
class IO80211FaultReporter : public OSObject {};
extern "C++" IO80211FaultReporter *anx_IO80211FaultReporter_allocWithParams(CCFaultReporter *r)
    __asm__("__ZN20IO80211FaultReporter15allocWithParamsEP15CCFaultReporter");

/* ---- IOSkywalkFamily objects (04-datapath) ---- */
class IOSkywalkPacket : public OSObject {};
class IOSkywalkNetworkPacket : public IOSkywalkPacket {};
class IOSkywalkPacketBufferPool : public OSObject {};
class IOSkywalkPacketQueue : public IOEventSource {};
class IOSkywalkTxSubmissionQueue : public IOSkywalkPacketQueue {};
class IOSkywalkTxCompletionQueue : public IOSkywalkPacketQueue {};
class IOSkywalkRxCompletionQueue : public IOSkywalkPacketQueue {};
class IOSkywalkRxSubmissionQueue : public IOSkywalkPacketQueue {};

struct AnxPoolOptions {            /* PoolOptions, 04 §2 (>= 0x28 bytes; zero what we don't set) */
	uint32_t packetCount;          /* 0x00 */
	uint32_t bufferCount;          /* 0x04 */
	uint32_t bufferSize;           /* 0x08 */
	uint32_t maxBuffersPerPacket;  /* 0x0c */
	uint32_t memorySegmentSize;    /* 0x10 */
	uint32_t flags;                /* 0x14: bit 0 user-mapped */
	uint64_t r18, r20;             /* 0x18, 0x20 */
	uint64_t spare[4];             /* padding: zero */
};
static_assert(__builtin_offsetof(AnxPoolOptions, r20) == 0x20, "PoolOptions layout");

typedef uint32_t (*AnxTxSubAction)(OSObject *owner, IOSkywalkTxSubmissionQueue *q, IOSkywalkPacket *const *pkts,
    uint32_t count, void *refcon);
typedef uint32_t (*AnxTxSubSizeAction)(OSObject *owner, IOSkywalkTxSubmissionQueue *q, uint32_t *out);
typedef uint32_t (*AnxTxCompAction)(OSObject *owner, IOSkywalkTxCompletionQueue *q, IOSkywalkPacket **pkts,
    uint32_t count, void *refcon);
typedef uint32_t (*AnxRxCompAction)(OSObject *owner, IOSkywalkRxCompletionQueue *q, IOSkywalkPacket **pkts,
    uint32_t count, void *refcon);

extern "C++" {
IOSkywalkPacketBufferPool *anx_Pool_withName(const char *name, OSObject *owner, uint32_t type, const AnxPoolOptions *o)
    __asm__("__ZN25IOSkywalkPacketBufferPool8withNameEPKcP8OSObjectjPKNS_11PoolOptionsE");
IOReturn anx_Pool_allocatePacket(IOSkywalkPacketBufferPool *self, IOSkywalkPacket **out, uint32_t flags)
    __asm__("__ZN25IOSkywalkPacketBufferPool14allocatePacketEPP15IOSkywalkPacketj");
IOReturn anx_Pool_allocatePacketBufs(IOSkywalkPacketBufferPool *self, uint32_t bufCount, IOSkywalkPacket **out,
    uint32_t flags) __asm__("__ZN25IOSkywalkPacketBufferPool14allocatePacketEjPP15IOSkywalkPacketj");
IOReturn anx_Pkt_prepareWithQueue(IOSkywalkPacket *self, IOSkywalkPacketQueue *q, uint32_t direction, uint32_t flags)
    __asm__("__ZN15IOSkywalkPacket16prepareWithQueueEP20IOSkywalkPacketQueuejj");
uint32_t anx_Pkt_getPacketBufferCount(const IOSkywalkPacket *self) __asm__("__ZNK15IOSkywalkPacket20getPacketBufferCountEv");
void anx_Pool_deallocatePacket(IOSkywalkPacketBufferPool *self, IOSkywalkPacket *p)
    __asm__("__ZN25IOSkywalkPacketBufferPool16deallocatePacketEP15IOSkywalkPacket");

IOSkywalkTxSubmissionQueue *anx_TxSub_withPool(IOSkywalkPacketBufferPool *pool, uint32_t capacity, uint32_t queueId,
    OSObject *owner, AnxTxSubSizeAction sizeAction, AnxTxSubAction action, void *refcon, uint32_t options,
    uint32_t serviceClass)
    __asm__("__ZN26IOSkywalkTxSubmissionQueue8withPoolEP25IOSkywalkPacketBufferPooljjP8OSObjectPFjS3_PS_PjEPFjS3_S4_PKP15IOSkywalkPacketjPvESC_jj");
IOReturn anx_TxSub_requestDequeue(IOSkywalkTxSubmissionQueue *self, void *refcon, uint32_t flags)
    __asm__("__ZN26IOSkywalkTxSubmissionQueue14requestDequeueEPvj");
IOSkywalkTxCompletionQueue *anx_TxComp_withPool(IOSkywalkPacketBufferPool *pool, uint32_t capacity, uint32_t queueId,
    OSObject *owner, AnxTxCompAction action, void *refcon, uint32_t options)
    __asm__("__ZN26IOSkywalkTxCompletionQueue8withPoolEP25IOSkywalkPacketBufferPooljjP8OSObjectPFjS3_PS_PP15IOSkywalkPacketjPvES8_j");
IOReturn anx_TxComp_enqueuePackets(IOSkywalkTxCompletionQueue *self, IOSkywalkPacket *const *pkts, uint32_t count,
    uint32_t flags) __asm__("__ZN26IOSkywalkTxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj");
IOReturn anx_TxComp_completePackets(IOSkywalkTxCompletionQueue *self, IOSkywalkPacket **pkts, uint32_t count)
    __asm__("__ZN26IOSkywalkTxCompletionQueue15completePacketsEPP15IOSkywalkPacketj");
IOSkywalkRxCompletionQueue *anx_RxComp_withPool(IOSkywalkPacketBufferPool *pool, uint32_t capacity, uint32_t queueId,
    OSObject *owner, AnxRxCompAction action, void *refcon, uint32_t options)
    __asm__("__ZN26IOSkywalkRxCompletionQueue8withPoolEP25IOSkywalkPacketBufferPooljjP8OSObjectPFjS3_PS_PP15IOSkywalkPacketjPvES8_j");
IOReturn anx_RxComp_enqueuePackets(IOSkywalkRxCompletionQueue *self, IOSkywalkPacket *const *pkts, uint32_t count,
    uint32_t flags) __asm__("__ZN26IOSkywalkRxCompletionQueue14enqueuePacketsEPKP15IOSkywalkPacketjj");

/* packet data (01 §6.2); these are virtual but never overridden by the packet classes we get, so direct calls */
uintptr_t anx_Pkt_getDataVirtualAddress(const IOSkywalkPacket *self) __asm__("__ZNK15IOSkywalkPacket21getDataVirtualAddressEv");
uint32_t anx_Pkt_getDataOffset(const IOSkywalkPacket *self) __asm__("__ZNK15IOSkywalkPacket13getDataOffsetEv");
uint32_t anx_Pkt_getDataLength(const IOSkywalkPacket *self) __asm__("__ZNK15IOSkywalkPacket13getDataLengthEv");
IOReturn anx_Pkt_setDataOffsetAndLength(IOSkywalkPacket *self, uint16_t off, uint32_t len)
    __asm__("__ZN15IOSkywalkPacket22setDataOffsetAndLengthEtj");
uint32_t anx_NetPkt_getServiceClass(const IOSkywalkNetworkPacket *self) __asm__("__ZNK22IOSkywalkNetworkPacket15getServiceClassEv");
IOReturn anx_NetPkt_setLinkHeaderOffset(IOSkywalkNetworkPacket *self, uint32_t off)
    __asm__("__ZN22IOSkywalkNetworkPacket19setLinkHeaderOffsetEj");

/* interface registration (01 §6.1-6.2, §7). Member functions: self first. */
void anx_initRegistrationInfo(OSObject *self, void *ri, uint32_t version, unsigned long size)
    __asm__("__ZN26IOSkywalkEthernetInterface20initRegistrationInfoEPNS_16RegistrationInfoEjm");
IOReturn anx_registerInfraEthernetInterface(OSObject *self, void *ri, IOSkywalkPacketQueue **queues, uint32_t count,
    IOSkywalkPacketBufferPool *txPool, IOSkywalkPacketBufferPool *rxPool)
    __asm__("__ZN21IO80211InfraInterface30registerInfraEthernetInterfaceEPN26IOSkywalkEthernetInterface16RegistrationInfoEPP20IOSkywalkPacketQueuejP25IOSkywalkPacketBufferPoolS7_");
void anx_setInterfaceRole(OSObject *self, uint32_t role) __asm__("__ZN23IO80211SkywalkInterface16setInterfaceRoleEj");
void anx_setInterfaceId(OSObject *self, uint32_t id) __asm__("__ZN23IO80211SkywalkInterface14setInterfaceIdEj");
}

/* RegistrationInfo field offsets (01 §7); size 0x130 */
enum : uint32_t {
	kRI_Size = 0x130,
	kRI_SubFamily = 0x00c, kRI_WakeFlags = 0x010, kRI_MediaCount = 0x014, kRI_ActiveMedium = 0x024,
	kRI_CurrentMedium = 0x028, kRI_TxHeadroom = 0x03c, kRI_RxOffset = 0x03e, kRI_PowerFlags = 0x040,
	kRI_MTU = 0x048, kRI_MaxMTU = 0x04c, kRI_MAC = 0x108,
};


