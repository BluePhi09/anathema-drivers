/*
 * accel.c: the GPU user client's RM backend (accel.h), Turing first.
 *
 * Per connection: an RM client of its own (user privilege, src/rm/accel_rm.c) with device, subdevice and a
 * FERMI_VASPACE_A. Buffer objects are RM memory (VRAM: NV01_MEMORY_LOCAL_USER; system memory: the user client's wired
 * pages as an NV01_MEMORY_SYSTEM_OS_DESCRIPTOR page array). A VM_BIND map is an NV50_MEMORY_VIRTUAL reservation at the
 * fixed address plus an NV04_MAP_MEMORY_DMA into it (inside a sparse range: the sparse range's reservation). A channel
 * is a GPFIFO channel (TURING_CHANNEL_GPFIFO_A, or BLACKWELL_CHANNEL_GPFIFO_B on GB20x: family.c) on the GR runlist
 * with the engine objects asked for, its GPFIFO ring, USERD and
 * completion semaphore in one block of system memory the kernel maps for itself and into the connection's
 * kernel-managed VA range. EXEC writes GPFIFO entries for the user's pushes plus one kernel push that releases the
 * channel's completion value (host SEM_EXECUTE: 64-bit where the class publishes it, else 32 bits widened here) and
 * raises a non-stall interrupt, then writes GP_PUT and rings the usermode doorbell with the work-submit token. The
 * non-stall interrupt reaches the user client through an RM kernel-callback event (NV01_EVENT_KERNEL_CALLBACK_EX on
 * the subdevice, NV2080_NOTIFIERS_FIFO_EVENT_MTHD, as RM's own scrubber does: mem_utils.c). A channel RM kills is
 * seen in its error notifier (NvNotification status 0xffff, krcErrorSetNotifier).
 *
 * Values and methods: NVIDIA's open modules 620.70.06 (class/clc46f.h, clc361.h, nvos.h, ctrl*). Run on a card so far
 * (GB206, docs/VFIO-TESTPLAN.md): connections, the VA space, buffers and the CPU's view of them, bindings, making a
 * channel. Not yet: a channel that runs. tools/accelcheck.c and tools/clientcheck run this file over a model of RM's rules.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../../../../../common/sdk/nvidia/inc/nvos.h"
#include "nvos.h"
#include "../accel.h"
#include "nv-kernel-rmapi-ops.h"
#include "class/cl0000.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "class/cl0040.h"
#include "class/cl0005.h"
#include "ctrl/ctrl2080/ctrl2080event.h"
#include "class/cl003e.h"
#include "class/cl0071.h"
#include "class/cl50a0.h"
#include "class/cl90f1.h"
#include "class/clc46f.h"
#include "class/clb0b5sw.h"
#include "class/cl2080_notification.h"
#include "alloc/alloc_channel.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl0080/ctrl0080gpu.h"
#include "ctrl/ctrl2080/ctrl2080gr.h"
#include "ctrl/ctrl2080/ctrl2080fb.h"
#include "ctrl/ctrl2080/ctrl2080tmr.h"
#include "ctrl/ctrl2080/ctrl2080fifo.h"
#include "ctrl/ctrl0080/ctrl0080fifo.h"
#include "ctrl/ctrla06c.h"
#include "ctrl/ctrl2080/ctrl2080gpu.h"
#include "ctrl/ctrla06f/ctrla06fgpfifo.h"
#include "ctrl/ctrlc36f.h"
#include "ctrl/ctrlb06f.h"
#include "ctrl/ctrl906f.h"
#include "ctrl/ctrl208f/ctrl208ffifo.h"
#include "class/cl208f.h"
#include "../rm/chanstate.h"

void NV_API_CALL nvc_rm_user_op(void *ops);     /* src/rm/accel_rm.c */

/* ---- the way into RM, shut while the PC sleeps (pm.c) ---- */
struct nvc_gate nvc_card_gate;

static void noCard(nvidia_kernel_rmapi_ops_t *o)
{
    switch (o->op) {
    case NV04_ALLOC: o->params.alloc.status = NV_ERR_GPU_IS_LOST; break;
    case NV04_CONTROL: o->params.control.status = NV_ERR_GPU_IS_LOST; break;
    case NV01_FREE: o->params.free.status = NV_ERR_GPU_IS_LOST; break;
    case NV04_DUP_OBJECT: o->params.dupObject.status = NV_ERR_GPU_IS_LOST; break;
    case NV04_MAP_MEMORY: o->params.mapMemory.status = NV_ERR_GPU_IS_LOST; break;
    case NV04_UNMAP_MEMORY: o->params.unmapMemory.status = NV_ERR_GPU_IS_LOST; break;
    case NV04_MAP_MEMORY_DMA: o->params.mapMemoryDma.status = NV_ERR_GPU_IS_LOST; break;
    case NV04_UNMAP_MEMORY_DMA: o->params.unmapMemoryDma.status = NV_ERR_GPU_IS_LOST; break;
    }
}
static void kernelOp(nvidia_kernel_rmapi_ops_t *o)
{
    if (!nvc_card_enter()) { noCard(o); return; }
    rm_kernel_rmapi_op(NULL, o);
    nvc_card_leave();
}
static void userOp(nvidia_kernel_rmapi_ops_t *o)
{
    if (!nvc_card_enter()) { noCard(o); return; }
    nvc_rm_user_op(o);
    nvc_card_leave();
}
static NvU32 chanState(NvHandle hClient, NvHandle hChan, NvBool regs, nvc_chan_state *s)
{
    NvU32 st;
    if (!nvc_card_enter()) return NV_ERR_GPU_IS_LOST;
    st = nvc_rm_chan_state(hClient, hChan, regs, s);
    nvc_card_leave();
    return st;
}

#define CHAN_BLOCK      0x10000ULL      /* one channel's system memory */
#define CHAN_USERD      0x0000          /* 512 bytes (NV_RAMUSERD) */
#define CHAN_SEM        0x0400          /* 64-bit completion value */
#define CHAN_GPFIFO     0x1000          /* GPFIFO_ENTRIES * 8 */
#define GPFIFO_ENTRIES  1024u
#define CHAN_PROLOGUE   0x3000          /* SET_OBJECT for the subchannels, once */
#define CHAN_SLOTS      0x4000          /* kernel pushes: one completion release per EXEC */
#define SLOT_SIZE       64u
#define SLOTS           ((CHAN_BLOCK - CHAN_SLOTS) / SLOT_SIZE)
#define USERD_GP_GET    0x88            /* Nvc46fControl */
#define USERD_GP_PUT    0x8c

/* Most lines here can be had by a program as often as it likes (a refused call, a channel made or killed), so the log takes 600 of them, as
 * for several killed channels in full, and then one a second. */
static int mayLog(void)
{
    static NvU64 at;                        /* what the lines so far have used up, a second each */
    const NvU64 now = mk_now_ns() + 600 * 1000000000ull;
    NvU64 was = __atomic_load_n(&at, __ATOMIC_RELAXED), next;
    do {
        next = (was + 600 * 1000000000ull < now ? now - 600 * 1000000000ull : was) + 1000000000ull;
        if (next > now) return 0;
    } while (!__atomic_compare_exchange_n(&at, &was, next, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return 1;
}
#define mk_log(...) do { if (mayLog()) mk_log(__VA_ARGS__); } while (0)

typedef struct vmap { NvU64 va, size, off; NvHandle hDma, hMem; int ownDma; } vmap;
typedef struct sparse { NvU64 va, size; NvHandle hDma; int small; } sparse_t;      /* small: 4 KiB pages only */

struct nvc_accel_conn {
    NvHandle hClient, hDevice, hSubdevice, hVASpace;
    NvHandle hKern;                     /* the kernel's client for its own CPU mappings (kMap), with K_DEVICE and K_SUBDEVICE */
    volatile NvU32 nextHandle;
    NvU64 kva, kvaSize, kvaUsed;        /* the kernel-managed VA range (VM_INIT) and what channels took of it */
    vmap *maps; NvU32 nmaps, mapCap;
    sparse_t *sparses; NvU32 nsparse, sparseCap;
};

/* a kernel mapping of a connection's memory: the duplicate it was made through, and its address */
typedef struct kmapping { NvHandle hDup, hDev; void *va; } kmapping;

struct nvc_accel_bo {
    NvHandle hMem;
    NvU64 size;
    int vram;
    nvc_pagelist pages;                 /* system memory: the user client's pages */
};

struct nvc_accel_chan {
    nvc_accel_conn *c;
    NvHandle hChan, hMem, hErr, hVirt, hObj[8];
    NvU32 nobj;
    kmapping memMap, errMap;
    NvU8 *cpu;                          /* kernel mapping of the block */
    NvU64 gpu;                          /* its GPU VA */
    NvU32 put;                          /* next GPFIFO entry */
    NvU64 seq;                          /* last completion value pushed; stored before the doorbell rings */
    NvU64 done;                         /* the last release read that made sense */
    NvU32 token;                        /* work-submit token for the doorbell */
    NvU32 prologueDwords;
    int prologueDone, dead;
    NvU16 endPut[SLOTS];                /* where GP_PUT stood after each completion value's entries (gpGet) */
    volatile NvU8 *err;                 /* kernel mapping of the error notifier */
    int graphics, compute;              /* the classes it has */
    int off;                            /* nvc_accel_chan_run took it off the card: what it has left is not waited for before a sleep */
    NvU64 ctxVa, ctxSize;               /* its buffers for being interrupted, in the kernel's range; 0: none */
};

static volatile NvU32 *doorbell;

/* The channels there are, for the sleep. One is out of here before its first object goes, and that goes through the gate: whoever has shut the gate can use what is here.
 * One too many is only not waited for: RM takes it off the card all the same. */
#define CHANS_KNOWN 512
static nvc_accel_chan *volatile chan_list[CHANS_KNOWN];
static void chanKnown(nvc_accel_chan *was, nvc_accel_chan *is)
{
    NvU32 i;
    for (i = 0; i < CHANS_KNOWN; i++) {
        nvc_accel_chan *old = was;
        if (__atomic_compare_exchange_n(&chan_list[i], &old, is, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
    }
}

/* ---- completion events: one RM kernel-callback event for the device ------------------------------------------------ */
static void (*notifyFn)(void);
static NvHandle evClient;
static NVOS10_EVENT_KERNEL_CALLBACK_EX evCallback;

/* From RM's non-stall interrupt servicing on the kext's interrupt thread: no RM calls, no blocking. */
static void nonstall(void *a1, void *a2, NvHandle hEvent, NvU32 data, NvU32 status)
{
    if (notifyFn) notifyFn();
}

void nvc_accel_set_notify(void (*fn)(void)) { notifyFn = fn; }

static NvU32 kAlloc(NvHandle client, NvHandle parent, NvHandle h, NvU32 cls, void *params)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_ALLOC;
    o.params.alloc.hRoot = client;
    o.params.alloc.hObjectParent = parent;
    o.params.alloc.hObjectNew = h;
    o.params.alloc.hClass = cls;
    o.params.alloc.pAllocParms = NV_PTR_TO_NvP64(params);
    kernelOp(&o);
    return o.params.alloc.status;
}

static NvU32 kControl(NvHandle client, NvHandle h, NvU32 cmd, void *params, NvU32 size)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_CONTROL;
    o.params.control.hClient = client;
    o.params.control.hObject = h;
    o.params.control.cmd = cmd;
    o.params.control.params = NV_PTR_TO_NvP64(params);
    o.params.control.paramsSize = size;
    kernelOp(&o);
    return o.params.control.status;
}

static void kFree(NvHandle client, NvHandle parent, NvHandle h)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV01_FREE;
    o.params.free.hRoot = client;
    o.params.free.hObjectParent = parent;
    o.params.free.hObjectOld = h;
    kernelOp(&o);
}

/* A kernel-privilege RM client with the card's device and subdevice. 0 and an error line if RM refuses. */
#define K_DEVICE    0x4e450001u
#define K_SUBDEVICE 0x4e450002u
static NvHandle kClient(const char *what)
{
    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS id;
    NV0080_ALLOC_PARAMETERS dev;
    NV2080_ALLOC_PARAMETERS sub;
    NvHandle c = 0;
    NvU32 st = kAlloc(0, 0, 0, NV01_ROOT, &c);
    if (st || !c) { mk_log("accel: no RM client for %s: 0x%x", what, st); return 0; }
    mk_memset(&id, 0, sizeof(id));
    mk_memset(&dev, 0, sizeof(dev));
    mk_memset(&sub, 0, sizeof(sub));
    id.gpuId = nvc_the_dev->nv.gpu_id;
    dev.hClientShare = c;
    if (!(st = kControl(c, c, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &id, sizeof(id)))) {
        dev.deviceId = id.deviceInstance;
        if (!(st = kAlloc(c, c, K_DEVICE, NV01_DEVICE_0, &dev)) &&
            !(st = kAlloc(c, K_DEVICE, K_SUBDEVICE, NV20_SUBDEVICE_0, &sub))) return c;
    }
    mk_log("accel: no device for %s: 0x%x", what, st);
    kFree(c, 0, c);
    return 0;
}

/* The event lives in a kernel RM client of its own, made once (kernel privilege is right here: it is the kernel's). */
static void eventMake(void)
{
    NV0005_ALLOC_PARAMETERS ev;
    NV2080_CTRL_EVENT_SET_NOTIFICATION_PARAMS set;
    const NvHandle hEv = 0x4e450003;
    NvHandle c;
    NvU32 st;
    if (!nvc_the_dev || !(c = kClient("the completion event"))) return;
    evCallback.func = nonstall;
    evCallback.arg = NULL;
    mk_memset(&ev, 0, sizeof(ev));
    ev.hParentClient = c;
    ev.hClass = NV01_EVENT_KERNEL_CALLBACK_EX;
    ev.notifyIndex = NV2080_NOTIFIERS_FIFO_EVENT_MTHD | NV01_EVENT_NONSTALL_INTR;
    ev.data = NV_PTR_TO_NvP64(&evCallback);
    mk_memset(&set, 0, sizeof(set));
    set.event = NV2080_NOTIFIERS_FIFO_EVENT_MTHD;
    set.action = NV2080_CTRL_EVENT_SET_NOTIFICATION_ACTION_REPEAT;
    if ((st = kAlloc(c, K_SUBDEVICE, hEv, NV01_EVENT_KERNEL_CALLBACK_EX, &ev))) {
        mk_log("accel: no completion event (0x%x): completions are polled", st);
        kFree(c, 0, c);
        return;
    }
    if ((st = kControl(c, K_SUBDEVICE, NV2080_CTRL_CMD_EVENT_SET_NOTIFICATION, &set, sizeof(set))))
        mk_log("accel: completion event not armed (0x%x): completions are polled", st);
    __atomic_store_n(&evClient, c, __ATOMIC_RELEASE);
}
/* Two programs may open the card as its first at the same moment: one of them makes the event, the other doesn't wait for it
 * (until it is there completions are polled). Both made one before, and nothing ever freed the second. */
static void eventInit(void)
{
    static int making;
    if (__atomic_exchange_n(&making, 1, __ATOMIC_ACQ_REL)) return;
    if (!evClient) eventMake();
    __atomic_store_n(&making, 0, __ATOMIC_RELEASE);
}

#define XID_CTXSW_TIMEOUT 109           /* NVIDIA's public list of Xids: "Context Switch Timeout Error" */

/* ---- whose turn ----------------------------------------------------------------------------------------------------------
 * RM's defaults give every channel the same slice of 1 ms, in a ring: ten programs with 16 channels each are 160 ms before
 * WindowServer draws again, and a job that cannot be interrupted keeps the card for 4.3 s. The rules:
 *   FIRST: the runlist is built by interleave level, WindowServer's channels are HIGH: one of them is tried after every other
 *   channel's slice. Without work it costs next to nothing.
 *   PREEMPT: a channel whose job keeps the card gets buffers to save its state in, and may then be interrupted between a compute job's
 *   groups and inside a draw ("interrupting a job" below). A shader that never ends still cannot be left:
 *   LIMIT: the card ends what does not leave within NVC_LIMIT_MS (Xid 109), and only that channel is lost.
 *   SHARE: what can't be interrupted and still ends in time, such as one large draw of 900 ms after the other, keeps to a quarter of the
 *   card while WindowServer has work, all such programs together (gpuclient.cpp).
 * A rule that RM refuses is said in the log and left out: the card works without it as it did before. */
int nvc_accel_rule(uint32_t rule) { static int r = -1; if (r < 0) r = (int)mk_boot_arg("nvc_rules", 0xff); return !!(r & rule); }
uint32_t nvc_accel_limit_ms(void)
{
    static NvU32 ms;
    if (!ms) { NvU32 v = (NvU32)mk_boot_arg("nvc_joblimit", NVC_LIMIT_MS); ms = v < 50 || v > 60000 ? NVC_LIMIT_MS : v; }
    return ms;
}

int nvc_accel_time_limit(uint32_t ms)
{
    NV2080_CTRL_FIFO_CONFIG_CTXSW_TIMEOUT_PARAMS t;
    NvU32 st;
    if (!evClient) return AGPU_ENODEV;
    mk_memset(&t, 0, sizeof(t));
    t.timeout = (NvU32)((NvU64)ms * 1000000 / 1024);        /* ticks of 1024 ns */
    t.bEnable = NV_TRUE;
    st = kControl(evClient, K_SUBDEVICE, NV2080_CTRL_CMD_FIFO_CONFIG_CTXSW_TIMEOUT, &t, sizeof(t));
    mk_log("accel: a job may keep others off the card for %u ms%s (0x%x)", ms, st ? ": REFUSED" : "", st);
    return st ? AGPU_EIO : AGPU_OK;
}

static void schedInit(void)
{
    static NvHandle doneFor;                    /* the policy goes with the client that set it */
    NV2080_CTRL_FIFO_RUNLIST_SET_SCHED_POLICY_PARAMS s;
    NvU32 st;
    if (!evClient || __atomic_exchange_n(&doneFor, evClient, __ATOMIC_ACQ_REL) == evClient) return;
    if (nvc_accel_rule(NVC_RULE_FIRST)) {
        mk_memset(&s, 0, sizeof(s));
        s.schedPolicy = NV2080_CTRL_FIFO_RUNLIST_SCHED_POLICY_CHANNEL_INTERLEAVED;
        st = kControl(evClient, K_SUBDEVICE, NV2080_CTRL_CMD_FIFO_RUNLIST_SET_SCHED_POLICY, &s, sizeof(s));
        mk_log("accel: channels take turns by level%s (0x%x)", st ? ": REFUSED" : "", st);
    }
    if (nvc_accel_rule(NVC_RULE_LIMIT)) nvc_accel_time_limit(nvc_accel_limit_ms());
}

/* a new channel's level: as the kernel, a program has no say in it */
static void chanRules(nvc_accel_conn *c, NvHandle hChan, int first)
{
    static NvU32 told;
    if (nvc_accel_rule(NVC_RULE_FIRST)) {
        NVA06F_CTRL_INTERLEAVE_LEVEL_PARAMS l;
        NvU32 st;
        mk_memset(&l, 0, sizeof(l));
        l.channelInterleaveLevel = first ? NVA06C_CTRL_INTERLEAVE_LEVEL_HIGH : NVA06C_CTRL_INTERLEAVE_LEVEL_LOW;
        st = kControl(c->hClient, hChan, NVA06F_CTRL_CMD_SET_INTERLEAVE_LEVEL, &l, sizeof(l));
        if (st || !(__atomic_fetch_or(&told, 1u << !!first, __ATOMIC_RELAXED) & 1u << !!first))
            mk_log("accel: channel 0x%x: level %u%s (0x%x)", hChan, l.channelInterleaveLevel, st ? " REFUSED" : "", st);
    }
}

/* ---- RM calls ------------------------------------------------------------------------------------------------------- */
static NvHandle newHandle(nvc_accel_conn *c) { return 0x4e560000u + __atomic_add_fetch(&c->nextHandle, 1, __ATOMIC_ACQ_REL); }

static NvU32 failWhat, failStatus;                /* nvc_accel_last_failure; two at once may mix: it is for a report */
static void noteFailure(NvU32 what, NvU32 status) { failWhat = what; failStatus = status; }
void nvc_accel_last_failure(uint32_t *what, uint32_t *status) { *what = failWhat; *status = failStatus; }

static NvU32 uAlloc(nvc_accel_conn *c, NvHandle parent, NvHandle h, NvU32 cls, void *params)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_ALLOC;
    o.params.alloc.hRoot = c->hClient;
    o.params.alloc.hObjectParent = parent;
    o.params.alloc.hObjectNew = h;
    o.params.alloc.hClass = cls;
    o.params.alloc.pAllocParms = NV_PTR_TO_NvP64(params);
    userOp(&o);
    if (o.params.alloc.status) {
        noteFailure(cls, o.params.alloc.status);
        mk_log("accel: alloc class 0x%x -> 0x%x", cls, o.params.alloc.status);
    }
    return o.params.alloc.status;
}

static NvU32 uControl(nvc_accel_conn *c, NvHandle h, NvU32 cmd, void *params, NvU32 size)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_CONTROL;
    o.params.control.hClient = c->hClient;
    o.params.control.hObject = h;
    o.params.control.cmd = cmd;
    o.params.control.params = NV_PTR_TO_NvP64(params);
    o.params.control.paramsSize = size;
    userOp(&o);
    if (o.params.control.status) {
        noteFailure(cmd, o.params.control.status);
        mk_log("accel: control 0x%x -> 0x%x", cmd, o.params.control.status);
    }
    return o.params.control.status;
}

static void uFree(nvc_accel_conn *c, NvHandle parent, NvHandle h)
{
    nvidia_kernel_rmapi_ops_t o;
    if (!h) return;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV01_FREE;
    o.params.free.hRoot = c->hClient;
    o.params.free.hObjectParent = parent;
    o.params.free.hObjectOld = h;
    userOp(&o);
}

/* A kernel CPU mapping of the connection's memory. Not on the connection's client: what RM makes of NV04_MAP_MEMORY
 * follows the privilege the client was made with, not the caller's (serverMap_Prologue, rmclientGetCachedPrivilege). On
 * a user's client it prepares a Linux mmap instead: it returns the bus address as if it were a pointer (video memory)
 * or fails (system memory). So the memory is duplicated into the connection's kernel client, which RM lets a kernel
 * client do, and mapped there. The duplicate keeps the memory alive until kUnmap. */
static NvU32 kMap(nvc_accel_conn *c, NvHandle hDev, NvHandle hMem, NvU64 size, const char *what, kmapping *m)
{
    nvidia_kernel_rmapi_ops_t o;
    NvHandle dup = newHandle(c);
    NvU32 st;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_DUP_OBJECT;
    o.params.dupObject.hClient = c->hKern;
    o.params.dupObject.hParent = K_DEVICE;
    o.params.dupObject.hObject = dup;
    o.params.dupObject.hClientSrc = c->hClient;
    o.params.dupObject.hObjectSrc = hMem;
    kernelOp(&o);
    if ((st = o.params.dupObject.status)) {
        noteFailure(NV04_DUP_OBJECT, st);
        mk_log("accel: CPU mapping of %s: duplicate -> 0x%x", what, st);
        return st;
    }
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_MAP_MEMORY;
    o.params.mapMemory.hClient = c->hKern;
    o.params.mapMemory.hDevice = hDev;
    o.params.mapMemory.hMemory = dup;
    o.params.mapMemory.length = size;
    kernelOp(&o);
    st = o.params.mapMemory.status;
    if (!st && !NvP64_VALUE(o.params.mapMemory.pLinearAddress)) st = NV_ERR_INVALID_ADDRESS;
    if (st) {
        noteFailure(NV04_MAP_MEMORY, st);
        mk_log("accel: CPU mapping of %s, 0x%llx bytes: map -> 0x%x", what, (unsigned long long)size, st);
        kFree(c->hKern, K_DEVICE, dup);
        return st;
    }
    m->hDup = dup;
    m->hDev = hDev;
    m->va = NvP64_VALUE(o.params.mapMemory.pLinearAddress);
    return 0;
}

static void kUnmap(nvc_accel_conn *c, kmapping *m)
{
    nvidia_kernel_rmapi_ops_t o;
    if (!m->va) return;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_UNMAP_MEMORY;
    o.params.unmapMemory.hClient = c->hKern;
    o.params.unmapMemory.hDevice = m->hDev;
    o.params.unmapMemory.hMemory = m->hDup;
    o.params.unmapMemory.pLinearAddress = NV_PTR_TO_NvP64(m->va);
    kernelOp(&o);
    if (o.params.unmapMemory.status) mk_log("accel: CPU unmap -> 0x%x", o.params.unmapMemory.status);
    kFree(c->hKern, K_DEVICE, m->hDup);
    mk_memset(m, 0, sizeof(*m));
}

static int status_err(NvU32 st)
{
    if (!st) return AGPU_OK;
    if (st == NV_ERR_NO_MEMORY || st == NV_ERR_INSUFFICIENT_RESOURCES) return AGPU_ENOSPC;
    if (st == NV_ERR_INVALID_ARGUMENT || st == NV_ERR_INVALID_OFFSET || st == NV_ERR_INVALID_LIMIT) return AGPU_EINVAL;
    if (st == NV_ERR_NOT_SUPPORTED) return AGPU_ENOSYS;
    return AGPU_EIO;
}

/* ---- device ----------------------------------------------------------------------------------------------------------- */
/* Not after BAR1 went back to physical mode (nvc_gsponly=1, a failed display start): RM's scrubber drives its channel
 * through BAR1, and a CPU mapping of video memory would reach memory of someone else. */
int nvc_accel_ready(void)
{
    nvc_dev *d = nvc_the_dev;
    return d && d->started && !nvc_mock() && !nvc_bar1_taken() && nvc_gate_is(&nvc_card_gate) != NVC_GATE_LOST;
}

int nvc_accel_mock(void) { return nvc_mock(); }

int nvc_accel_keep_pages(void) { return nvc_gate_is(&nvc_card_gate) == NVC_GATE_LOST; }     /* RM can't take them off the card any more */

uint64_t nvc_accel_features(void)
{
    if (nvc_mock()) return AGPU_FEATURE_SYNC_TIMELINE | AGPU_FEATURE_SYNC_EXPORT | AGPU_FEATURE_SYNC_TRANSFER |
                           AGPU_FEATURE_WAIT_SUBMITTED;
    uint64_t f = AGPU_FEATURE_SYNC_TIMELINE | AGPU_FEATURE_SYNC_EXPORT | AGPU_FEATURE_SYNC_TRANSFER |
                 AGPU_FEATURE_WAIT_SUBMITTED | AGPU_FEATURE_SPARSE | AGPU_FEATURE_ASYNC_BIND | AGPU_FEATURE_TILED |
                 AGPU_FEATURE_VRAM_USED | AGPU_FEATURE_ZCULL;
    /* channels where family.c knows the channel class and doorbell: Turing, Ampere and Ada, Blackwell GB20x */
    if (nvc_the_dev && nvc_r->chan_class) f |= AGPU_FEATURE_EXEC;
    return f;
}

static NvU32 boot0(void) { return nvc_the_dev ? nvc_card_id() : 0; }

static int fbInfo(nvc_accel_conn *c, NvU32 index, NvU64 *v)
{
    NV2080_CTRL_FB_GET_INFO_V2_PARAMS *p = mk_alloc(sizeof(*p));    /* 1 KiB: too much for the stack above RM */
    NvU32 st;
    if (!p) return AGPU_ENOMEM;
    p->fbInfoListSize = 1;
    p->fbInfoList[0].index = index;
    st = uControl(c, c->hSubdevice, NV2080_CTRL_CMD_FB_GET_INFO_V2, p, sizeof(*p));
    if (!st) *v = (NvU64)p->fbInfoList[0].data << 10;     /* KiB */
    mk_free(p, sizeof(*p));
    return st ? AGPU_EIO : AGPU_OK;
}

static int graphUnits(nvc_accel_conn *c, NvU32 *gpcs, NvU32 *tpcs)
{
    NV2080_CTRL_GR_GET_GPC_MASK_PARAMS g;
    NvU32 i, n = 0, t = 0;
    mk_memset(&g, 0, sizeof(g));
    if (uControl(c, c->hSubdevice, NV2080_CTRL_CMD_GR_GET_GPC_MASK, &g, sizeof(g))) return AGPU_EIO;
    for (i = 0; i < 32; i++) {
        NV2080_CTRL_GR_GET_TPC_MASK_PARAMS tp;
        if (!(g.gpcMask & (1u << i))) continue;
        n++;
        mk_memset(&tp, 0, sizeof(tp));
        tp.gpcId = i;
        if (!uControl(c, c->hSubdevice, NV2080_CTRL_CMD_GR_GET_TPC_MASK, &tp, sizeof(tp)))
            t += __builtin_popcount(tp.tpcMask);
    }
    *gpcs = n; *tpcs = t;
    return AGPU_OK;
}

int nvc_accel_getparam(nvc_accel_conn *c, uint64_t param, uint64_t *v)
{
    nvc_dev *d = nvc_the_dev;
    /* c is NULL under nvc_mock=1: these ask the resource manager. An unknown parameter stays EINVAL there too */
    if (!c && (param == AGPU_PARAM_FB_SIZE || param == AGPU_PARAM_VRAM_USED || param == AGPU_PARAM_GRAPH_UNITS ||
               param == AGPU_PARAM_PTIMER_TIME))
        return AGPU_ENODEV;
    if (!d) return AGPU_ENODEV;
    switch (param) {
    case AGPU_PARAM_PCI_VENDOR: *v = d->desc.vendor; return AGPU_OK;
    case AGPU_PARAM_PCI_DEVICE: *v = d->desc.device; return AGPU_OK;
    case AGPU_PARAM_BUS_TYPE: *v = 2; return AGPU_OK;
    case AGPU_PARAM_CHIPSET_ID: *v = (boot0() >> 20) & 0x1ff; return AGPU_OK;
    case AGPU_PARAM_FB_SIZE: return fbInfo(c, NV2080_CTRL_FB_INFO_INDEX_TOTAL_RAM_SIZE, v);
    case AGPU_PARAM_VRAM_BAR_SIZE: *v = 0; return AGPU_OK;    /* no AGPU_FEATURE_VRAM_MAP (gpuclient.cpp, struct Bo) */
    case AGPU_PARAM_VRAM_USED: {
        NvU64 size, free;
        if (fbInfo(c, NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE, &size) || fbInfo(c, NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE, &free))
            return AGPU_EIO;
        *v = size > free ? size - free : 0;
        return AGPU_OK;
    }
    case AGPU_PARAM_GRAPH_UNITS: {
        NvU32 g, t;
        int e = graphUnits(c, &g, &t);
        if (!e) *v = (g & 0xff) | ((NvU64)(t & 0xffff) << 8);
        return e;
    }
    case AGPU_PARAM_PTIMER_TIME: {
        NV2080_CTRL_TIMER_GET_TIME_PARAMS p;
        mk_memset(&p, 0, sizeof(p));
        if (uControl(c, c->hSubdevice, NV2080_CTRL_CMD_TIMER_GET_TIME, &p, sizeof(p))) return AGPU_EIO;
        *v = p.time_nsec;
        return AGPU_OK;
    }
    case AGPU_PARAM_HAS_VMA_TILEMODE: *v = 1; return AGPU_OK;
    case AGPU_PARAM_VA_KERNEL_START: *v = 1ULL << 39; return AGPU_OK;
    case AGPU_PARAM_VA_BITS: *v = 49; return AGPU_OK;
    case AGPU_PARAM_GPFIFO_ENTRIES: *v = GPFIFO_ENTRIES; return AGPU_OK;
    default: return AGPU_EINVAL;
    }
}

int nvc_accel_device_info(nvc_accel_conn *c, struct agpu_device_info *o)
{
    nvc_dev *d = nvc_the_dev;
    NvU32 b0 = boot0(), chip = (b0 >> 20) & 0x1ff;
    static const struct { NvU32 chip; const char *name; } names[] = {
        { 0x162, "TU102" }, { 0x164, "TU104" }, { 0x166, "TU106" }, { 0x168, "TU116" }, { 0x167, "TU117" }, { 0x174, "GA104" }, { 0x177, "GA107" },
        { 0x192, "AD102" }, { 0x193, "AD103" }, { 0x194, "AD104" }, { 0x196, "AD106" }, { 0x197, "AD107" },
        { 0x1b2, "GB202" }, { 0x1b3, "GB203" }, { 0x1b5, "GB205" }, { 0x1b6, "GB206" }, { 0x1b7, "GB207" },
    };
    unsigned i;
    if (!d) return AGPU_ENODEV;
    mk_memset(o, 0, sizeof(*o));
    o->chipset = chip;
    o->platform = AGPU_PLATFORM_DISCRETE;
    o->vendor_id = d->desc.vendor; o->device_id = d->desc.device;
    o->subsystem_vendor_id = d->desc.subvendor; o->subsystem_id = d->desc.subdevice;
    o->pci_domain = d->desc.domain; o->pci_bus = d->desc.bus; o->pci_dev = d->desc.dev; o->pci_func = d->desc.fn;
    o->revision = (NvU8)(b0 & 0xff);
    fbInfo(c, NV2080_CTRL_FB_INFO_INDEX_TOTAL_RAM_SIZE, &o->vram_size);
    graphUnits(c, &o->gpc_count, &o->tpc_count);
    {
        static const char hx[] = "0123456789ABCDEF";
        o->chip[0] = 'N'; o->chip[1] = 'V'; o->chip[2] = hx[(chip >> 8) & 15]; o->chip[3] = hx[(chip >> 4) & 15];
        o->chip[4] = hx[chip & 15]; o->chip[5] = 0;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (names[i].chip == chip) mk_memcpy(o->chip, names[i].name, os_string_length(names[i].name) + 1);
    {
        /* RM's name for the board, else "NVIDIA <chip> (10de:xxxx)": never a guessed retail name */
        char *n = o->name;
        const char *pre = "NVIDIA ";
        unsigned k = 0, j;
        for (j = 0; pre[j]; j++) n[k++] = pre[j];
        for (j = 0; o->chip[j] && k < 40; j++) n[k++] = o->chip[j];
        n[k++] = ' '; n[k++] = '(';
        {
            static const char hx[] = "0123456789abcdef";
            NvU16 id = o->device_id;
            n[k++] = '1'; n[k++] = '0'; n[k++] = 'd'; n[k++] = 'e'; n[k++] = ':';
            n[k++] = hx[(id >> 12) & 15]; n[k++] = hx[(id >> 8) & 15]; n[k++] = hx[(id >> 4) & 15]; n[k++] = hx[id & 15];
        }
        n[k++] = ')'; n[k] = 0;
    }
    return AGPU_OK;
}

/* The engine classes the device has, picked as NVK picks them: per engine the highest class with its low byte. */
/* the card's engine classes, by the engine's low byte */
static const struct { NvU32 engine, lo; } engineClasses[] = {
    { AGPU_ENGINE_COPY, 0xb5 }, { AGPU_ENGINE_2D, 0x2d }, { AGPU_ENGINE_3D, 0x97 }, { AGPU_ENGINE_M2MF, 0x40 },
    { AGPU_ENGINE_COMPUTE, 0xc0 },
};

int nvc_accel_class_list(nvc_accel_conn *c, uint32_t engines, uint32_t *out, uint32_t max, uint32_t *n)
{
    NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS *p = mk_alloc(sizeof(*p));      /* 800 bytes: not on the stack above RM, and not
                                                                               shared: two programs may ask at once */
    NvU32 st;
    unsigned i, k;
    *n = 0;
    if (!p) return AGPU_ENOMEM;
    st = uControl(c, c->hDevice, NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2, p, sizeof(*p));
    for (i = 0; !st && i < sizeof(engineClasses) / sizeof(engineClasses[0]); i++) {
        NvU32 best = 0;
        if (!(engines & engineClasses[i].engine)) continue;
        for (k = 0; k < p->numClasses && k < NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE; k++)
            if ((p->classList[k] & 0xff) == engineClasses[i].lo && p->classList[k] > best && p->classList[k] > 0x9000) best = p->classList[k];
        if (best && *n < max) out[(*n)++] = best;
    }
    mk_free(p, sizeof(*p));
    return st ? AGPU_EIO : AGPU_OK;
}

/* What a program puts on its channel is an engine class of this card. RM makes many other things from a class number (a
 * client of its own, memory, debuggers), and some of them outlive the channel: those numbers never get there. */
static int classesAllowed(nvc_accel_conn *c, const uint32_t *classes, uint32_t n)
{
    NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS *p;
    unsigned i, k, e;
    int rc = AGPU_OK;
    if (!n) return AGPU_OK;
    if (!(p = mk_alloc(sizeof(*p)))) return AGPU_ENOMEM;
    if (uControl(c, c->hDevice, NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2, p, sizeof(*p))) rc = AGPU_EIO;
    for (i = 0; !rc && i < n; i++) {
        int engine = 0, listed = 0;
        for (e = 0; e < sizeof(engineClasses) / sizeof(engineClasses[0]); e++) if ((classes[i] & 0xff) == engineClasses[e].lo) engine = 1;
        for (k = 0; k < p->numClasses && k < NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE; k++) if (p->classList[k] == classes[i]) listed = 1;
        if (!engine || !listed || classes[i] <= 0x9000) rc = AGPU_EINVAL;
    }
    mk_free(p, sizeof(*p));
    return rc;
}

int nvc_accel_zcull_info(nvc_accel_conn *c, struct agpu_zcull_info *o)
{
    NV2080_CTRL_GR_GET_ZCULL_INFO_PARAMS p;
    mk_memset(&p, 0, sizeof(p));
    if (uControl(c, c->hSubdevice, NV2080_CTRL_CMD_GR_GET_ZCULL_INFO, &p, sizeof(p))) return AGPU_EIO;
    mk_memset(o, 0, sizeof(*o));
    o->width_align_pixels = p.widthAlignPixels;
    o->height_align_pixels = p.heightAlignPixels;
    o->pixel_squares_by_aliquots = p.pixelSquaresByAliquots;
    o->aliquot_total = p.aliquotTotal;
    o->zcull_region_byte_multiplier = p.zcullRegionByteMultiplier;
    o->zcull_region_header_size = p.zcullRegionHeaderSize;
    o->zcull_subregion_header_size = p.zcullSubregionHeaderSize;
    o->subregion_count = p.subregionCount;
    o->subregion_width_align_pixels = p.subregionWidthAlignPixels;
    o->subregion_height_align_pixels = p.subregionHeightAlignPixels;
    return AGPU_OK;     /* ctxsw_size 0: no zcull context switching (as nouveau reports without it) */
}

uint64_t nvc_accel_vram(void)
{
    nvc_accel_conn *c;
    uint64_t v = 0;
    if (nvc_accel_open(&c)) return 0;
    if (nvc_accel_getparam(c, AGPU_PARAM_FB_SIZE, &v)) v = 0;
    nvc_accel_close(c);
    return v;
}

/* ---- connections ------------------------------------------------------------------------------------------------------ */
int nvc_accel_open(nvc_accel_conn **out)
{
    nvc_dev *d = nvc_the_dev;
    nvc_accel_conn *c;
    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS id;
    NV0080_ALLOC_PARAMETERS dev;
    NV2080_ALLOC_PARAMETERS sub;
    nvidia_kernel_rmapi_ops_t o;
    *out = NULL;
    if (!nvc_accel_ready()) return AGPU_ENODEV;
    c = mk_alloc(sizeof(*c));
    if (!c) return AGPU_ENOMEM;
    /* the client itself at user privilege: RM derives its channels' privilege from it */
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_ALLOC;
    o.params.alloc.hClass = NV01_ROOT;
    o.params.alloc.pAllocParms = NV_PTR_TO_NvP64(&c->hClient);
    userOp(&o);
    if (o.params.alloc.status || !c->hClient) { mk_free(c, sizeof(*c)); return AGPU_EIO; }
    mk_memset(&id, 0, sizeof(id));
    id.gpuId = d->nv.gpu_id;
    c->hDevice = newHandle(c);
    c->hSubdevice = newHandle(c);
    mk_memset(&dev, 0, sizeof(dev));
    mk_memset(&sub, 0, sizeof(sub));
    if (uControl(c, c->hClient, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &id, sizeof(id)) ||
        (dev.deviceId = id.deviceInstance, dev.hClientShare = c->hClient,
         uAlloc(c, c->hClient, c->hDevice, NV01_DEVICE_0, &dev)) ||
        uAlloc(c, c->hDevice, c->hSubdevice, NV20_SUBDEVICE_0, &sub) ||
        !(c->hKern = kClient("CPU mappings"))) {
        uFree(c, c->hClient, c->hClient);
        mk_free(c, sizeof(*c));
        return AGPU_EIO;
    }
    eventInit();
    schedInit();
    *out = c;
    return AGPU_OK;
}

void nvc_accel_close(nvc_accel_conn *c)
{
    if (!c) return;
    kFree(c->hKern, 0, c->hKern);               /* the mappings first: they hold the memory */
    uFree(c, c->hClient, c->hClient);           /* RM frees everything under the client */
    if (c->maps) mk_free(c->maps, c->mapCap * sizeof(vmap));
    if (c->sparses) mk_free(c->sparses, c->sparseCap * sizeof(sparse_t));
    mk_free(c, sizeof(*c));
}

int nvc_accel_vm_init(nvc_accel_conn *c, uint64_t kaddr, uint64_t ksize)
{
    NV_VASPACE_ALLOCATION_PARAMETERS p;
    if (ksize < (64ULL << 20) || (kaddr | ksize) & 0xffff || kaddr < (1ULL << 32)) return AGPU_EINVAL;
    mk_memset(&p, 0, sizeof(p));
    p.index = NV_VASPACE_ALLOCATION_INDEX_GPU_NEW;
    p.bigPageSize = NV_VASPACE_BIG_PAGE_SIZE_64K;
    c->hVASpace = newHandle(c);
    if (uAlloc(c, c->hDevice, c->hVASpace, FERMI_VASPACE_A, &p)) { c->hVASpace = 0; return AGPU_EIO; }
    if (p.vaSize && kaddr + ksize > p.vaBase + p.vaSize) {
        uFree(c, c->hDevice, c->hVASpace);
        c->hVASpace = 0;
        return AGPU_EINVAL;
    }
    c->kva = kaddr; c->kvaSize = ksize; c->kvaUsed = 0;
    return AGPU_OK;
}

/* ---- memory ------------------------------------------------------------------------------------------------------------ */
int nvc_accel_bo_vram(nvc_accel_conn *c, uint64_t size, uint64_t align, uint32_t kind, nvc_accel_bo **out)
{
    NV_MEMORY_ALLOCATION_PARAMS m;
    nvc_accel_bo *b = mk_alloc(sizeof(*b));
    NvU32 st;
    if (!b) return AGPU_ENOMEM;
    mk_memset(&m, 0, sizeof(m));
    m.owner = 0x4e564b00;       /* 'NVK' */
    m.type = NVOS32_TYPE_IMAGE;
    m.flags = align > 4096 ? NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE : 0;
    m.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM) | DRF_DEF(OS32, _ATTR, _PHYSICALITY, _ALLOW_NONCONTIGUOUS) |
             DRF_DEF(OS32, _ATTR, _FORMAT, _PITCH);
    m.attr2 = DRF_DEF(OS32, _ATTR2, _GPU_CACHEABLE, _YES);
    m.size = size;
    m.alignment = align;
    b->hMem = newHandle(c);
    st = uAlloc(c, c->hDevice, b->hMem, NV01_MEMORY_LOCAL_USER, &m);
    if (st) { mk_free(b, sizeof(*b)); return status_err(st) == AGPU_EIO ? AGPU_ENOSPC : status_err(st); }
    b->size = size;
    b->vram = 1;
    (void)kind;                         /* the kind is a property of each mapping (VM_BIND), as on nouveau */
    *out = b;
    return AGPU_OK;
}

/* memmgrDeterminePageSize without a size asked for: pages of 2 MiB from 2 MiB on, else of 64 KiB */
uint64_t nvc_accel_vram_takes(uint64_t size)
{
    const NvU64 page = size >= 0x200000 ? 0x200000 : 0x10000;
    return (size + page - 1) & ~(page - 1);
}

int nvc_accel_heap_size(nvc_accel_conn *c, uint64_t *bytes) { return fbInfo(c, NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE, bytes); }

int nvc_accel_bo_pages(nvc_accel_conn *c, const uint64_t *phys, uint64_t npages, int cached, nvc_accel_bo **out)
{
    NV_OS_DESC_MEMORY_ALLOCATION_PARAMS m;
    nvc_accel_bo *b = mk_alloc(sizeof(*b));
    NvU32 st;
    if (!b) return AGPU_ENOMEM;
    b->pages.count = npages;
    b->pages.phys = phys;               /* read only during the alloc (nv_register_user_pages copies it) */
    mk_memset(&m, 0, sizeof(m));
    m.type = NVOS32_TYPE_IMAGE;
    m.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _PCI) | DRF_DEF(OS32, _ATTR, _PHYSICALITY, _NONCONTIGUOUS) |
             (cached ? DRF_DEF(OS32, _ATTR, _COHERENCY, _CACHED) : DRF_DEF(OS32, _ATTR, _COHERENCY, _UNCACHED));
    m.attr2 = DRF_DEF(OS32, _ATTR2, _GPU_CACHEABLE, _NO);
    m.descriptor = NV_PTR_TO_NvP64(&b->pages);
    m.limit = npages * 4096 - 1;
    m.descriptorType = NVOS32_DESCRIPTOR_TYPE_OS_PAGE_ARRAY;
    b->hMem = newHandle(c);
    st = uAlloc(c, c->hDevice, b->hMem, NV01_MEMORY_SYSTEM_OS_DESCRIPTOR, &m);
    b->pages.phys = NULL;
    if (st) { mk_free(b, sizeof(*b)); return status_err(st); }
    b->size = npages * 4096;
    *out = b;
    return AGPU_OK;
}

/* a memory object of one client as an object of c. As the kernel: the user client decides what may be duplicated. */
static int dupInto(nvc_accel_conn *c, NvHandle hClient, NvHandle hMem, NvU64 size, const char *what, nvc_accel_bo **out)
{
    nvidia_kernel_rmapi_ops_t o;
    nvc_accel_bo *b = mk_alloc(sizeof(*b));
    if (!b) return AGPU_ENOMEM;
    b->hMem = newHandle(c);
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_DUP_OBJECT;
    o.params.dupObject.hClient = c->hClient;
    o.params.dupObject.hParent = c->hDevice;
    o.params.dupObject.hObject = b->hMem;
    o.params.dupObject.hClientSrc = hClient;
    o.params.dupObject.hObjectSrc = hMem;
    kernelOp(&o);
    if (o.params.dupObject.status) {
        mk_log("accel: duplicate of %s -> 0x%x", what, o.params.dupObject.status);
        mk_free(b, sizeof(*b));
        return status_err(o.params.dupObject.status);
    }
    b->size = size;
    *out = b;
    return AGPU_OK;
}

int nvc_accel_bo_lit(nvc_accel_conn *c, int head, nvc_accel_bo **out, uint64_t *size)
{
    NvU32 hClient, hMem;
    if (!nvc_head_memory(head, &hClient, &hMem, size)) return AGPU_ENODEV;
    return dupInto(c, hClient, hMem, *size, "the lit surface", out);
}

int nvc_accel_mapped(nvc_accel_conn *c, uint64_t va, uint64_t size)
{
    NvU32 i;
    for (i = 0; size && va + size > va && i < c->nmaps; i++)
        if (va >= c->maps[i].va && va + size <= c->maps[i].va + c->maps[i].size) return 1;
    return 0;
}

int nvc_accel_bo_at(nvc_accel_conn *from, uint64_t va, uint64_t size, nvc_accel_conn *c, nvc_accel_bo **out, uint64_t *off)
{
    NvU32 i;
    if (!size || va + size < va) return AGPU_EINVAL;
    for (i = 0; i < from->nmaps; i++) {
        const vmap *m = &from->maps[i];
        if (va < m->va || va + size > m->va + m->size) continue;
        *off = m->off + (va - m->va);
        return dupInto(c, from->hClient, m->hMem, m->off + m->size, "a surface's twin", out);
    }
    return AGPU_EINVAL;
}

void nvc_accel_bo_free(nvc_accel_conn *c, nvc_accel_bo *b)
{
    if (!b) return;
    uFree(c, c->hDevice, b->hMem);
    mk_free(b, sizeof(*b));
}

/* ---- GPU VA ------------------------------------------------------------------------------------------------------------ */
/* What RM makes of a fixed range (memmgrAllocDetermineAlignment_GM107, gvaspaceApplyDefaultAlignment): it picks a page size, by default 64 KiB
 * or, from 2 MiB on, 2 MiB, moves the address down to it and rounds the size up, into whatever lies there. And whatever the page size, it refuses
 * an address that is not aligned to the compression page size, 64 KiB on GB206, unless the caller forces the alignment, which is for ranges that
 * never hold compressed memory. We never allocate any. So: the page size the range can have, and that alignment forced. */
#define SMALL_PAGE 0x1000ULL
#define BIG_PAGE 0x10000ULL
#define HUGE_PAGE 0x200000ULL
static int smallPages(NvU64 va, NvU64 size) { return !!((va | size) & (BIG_PAGE - 1)); }
static int hugeMisfit(NvU64 va, NvU64 size) { return size >= HUGE_PAGE && ((va | size) & (HUGE_PAGE - 1)); }

/* small: only 4 KiB pages are ever mapped there, as in system memory */
static NvHandle reserve(nvc_accel_conn *c, NvU64 va, NvU64 size, int sparseRange, int small)
{
    NV_MEMORY_ALLOCATION_PARAMS m;
    NvHandle h = newHandle(c);
    mk_memset(&m, 0, sizeof(m));
    m.owner = 0x4e564b00;
    m.type = NVOS32_TYPE_IMAGE;
    m.flags = NVOS32_ALLOC_FLAGS_VIRTUAL | NVOS32_ALLOC_FLAGS_FIXED_ADDRESS_ALLOCATE |
              (sparseRange ? NVOS32_ALLOC_FLAGS_SPARSE : 0);
    if (small) m.attr = DRF_DEF(OS32, _ATTR, _PAGE_SIZE, _4KB), m.alignment = SMALL_PAGE;
    else if (hugeMisfit(va, size)) m.attr = DRF_DEF(OS32, _ATTR, _PAGE_SIZE, _BIG), m.alignment = BIG_PAGE;
    if (m.alignment) m.flags |= NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE;
    m.size = size;
    m.offset = va;
    m.hVASpace = c->hVASpace;
    return uAlloc(c, c->hDevice, h, NV50_MEMORY_VIRTUAL, &m) ? 0 : h;
}

static sparse_t *sparseOf(nvc_accel_conn *c, NvU64 va, NvU64 size)
{
    NvU32 i;
    for (i = 0; i < c->nsparse; i++)
        if (va >= c->sparses[i].va && va + size <= c->sparses[i].va + c->sparses[i].size) return &c->sparses[i];
    return NULL;
}

static int growArray(void **arr, NvU32 *cap, NvU32 n, size_t elem)
{
    void *nw;
    NvU32 ncap;
    if (n < *cap) return 1;
    ncap = *cap ? *cap * 2 : 64;
    nw = mk_alloc(ncap * elem);
    if (!nw) return 0;
    if (*arr) { mk_memcpy(nw, *arr, n * elem); mk_free(*arr, *cap * elem); }
    *arr = nw;
    *cap = ncap;
    return 1;
}

static int mapAt(nvc_accel_conn *c, NvHandle hMem, int vram, NvU64 off, NvU64 va, NvU64 size, NvU32 kind)
{
    nvidia_kernel_rmapi_ops_t o;
    sparse_t *s = sparseOf(c, va, size);
    const int small = s ? s->small : smallPages(va | off, size) || (!vram && hugeMisfit(va, size));
    NvHandle hDma = s ? s->hDma : reserve(c, va, size, 0, small);
    if (!hDma) return AGPU_ENOSPC;
    if (!growArray((void **)&c->maps, &c->mapCap, c->nmaps, sizeof(vmap))) { if (!s) uFree(c, c->hDevice, hDma); return AGPU_ENOMEM; }
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_MAP_MEMORY_DMA;
    o.params.mapMemoryDma.hClient = c->hClient;
    o.params.mapMemoryDma.hDevice = c->hDevice;
    o.params.mapMemoryDma.hDma = hDma;
    o.params.mapMemoryDma.hMemory = hMem;
    o.params.mapMemoryDma.offset = off;
    o.params.mapMemoryDma.length = size;
    o.params.mapMemoryDma.flags = DRF_DEF(OS46, _FLAGS, _ACCESS, _READ_WRITE) | DRF_DEF(OS46, _FLAGS, _DMA_OFFSET_FIXED, _TRUE) |
                                  DRF_DEF(OS46, _FLAGS, _PAGE_KIND_OVERRIDE, _YES);
    /* RM maps whole pages, and left to itself it takes video memory's own page size, 2 MiB in a large buffer, as soon as the address is
     * aligned to it, even if the offset or the size is not */
    if (small || smallPages(va | off, size)) o.params.mapMemoryDma.flags |= DRF_DEF(OS46, _FLAGS, _PAGE_SIZE, _4KB);
    else if (vram && ((va | off | size) & (HUGE_PAGE - 1))) o.params.mapMemoryDma.flags |= DRF_DEF(OS46, _FLAGS, _PAGE_SIZE, _BIG);
    else o.params.mapMemoryDma.flags |= DRF_DEF(OS46, _FLAGS, _PAGE_SIZE, _BOTH);
    /* The CPU has system memory cached. Without this flag RM makes the mapping non-coherent, and the GPU may read what
     * memory held before the CPU's last writes (dmaAllocMapping_GM107). No effect on video memory. */
    if (nvc_r->snoop) o.params.mapMemoryDma.flags |= DRF_DEF(OS46, _FLAGS, _CACHE_SNOOP, _ENABLE);
    o.params.mapMemoryDma.kindOverride = kind;
    o.params.mapMemoryDma.dmaOffset = va;
    userOp(&o);
    if (o.params.mapMemoryDma.status) {
        noteFailure(NV04_MAP_MEMORY_DMA, o.params.mapMemoryDma.status);
        mk_log("accel: map 0x%llx +0x%llx kind 0x%x -> 0x%x", (unsigned long long)va, (unsigned long long)size, kind,
               o.params.mapMemoryDma.status);
        if (!s) uFree(c, c->hDevice, hDma);
        return status_err(o.params.mapMemoryDma.status);
    }
    c->maps[c->nmaps].va = va; c->maps[c->nmaps].size = size; c->maps[c->nmaps].hDma = hDma;
    c->maps[c->nmaps].off = off;
    c->maps[c->nmaps].hMem = hMem; c->maps[c->nmaps].ownDma = !s;
    c->nmaps++;
    return AGPU_OK;
}

int nvc_accel_map(nvc_accel_conn *c, nvc_accel_bo *bo, uint64_t off, uint64_t va, uint64_t size, uint32_t kind)
{
    if (!c->hVASpace) return AGPU_ENOTREADY;
    if (va + size > c->kva && va < c->kva + c->kvaSize) return AGPU_EINVAL;     /* the kernel's range */
    return mapAt(c, bo->hMem, bo->vram, off, va, size, kind);
}

int nvc_accel_unmap(nvc_accel_conn *c, uint64_t va, uint64_t size)
{
    NvU32 i;
    for (i = 0; i < c->nmaps; i++) {
        nvidia_kernel_rmapi_ops_t o;
        vmap m = c->maps[i];
        if (m.va != va || m.size != size) continue;
        mk_memset(&o, 0, sizeof(o));
        o.op = NV04_UNMAP_MEMORY_DMA;
        o.params.unmapMemoryDma.hClient = c->hClient;
        o.params.unmapMemoryDma.hDevice = c->hDevice;
        o.params.unmapMemoryDma.hDma = m.hDma;
        o.params.unmapMemoryDma.hMemory = m.hMem;
        o.params.unmapMemoryDma.dmaOffset = m.va;
        userOp(&o);
        if (m.ownDma) uFree(c, c->hDevice, m.hDma);     /* inside a sparse range the pages go back to sparse */
        c->maps[i] = c->maps[--c->nmaps];
        return status_err(o.params.unmapMemoryDma.status);
    }
    return AGPU_EINVAL;
}

int nvc_accel_sparse(nvc_accel_conn *c, uint64_t va, uint64_t size, int on)
{
    NvU32 i;
    if (!c->hVASpace) return AGPU_ENOTREADY;
    if (on) {
        NvHandle h;
        if (va + size > c->kva && va < c->kva + c->kvaSize) return AGPU_EINVAL;
        if (!growArray((void **)&c->sparses, &c->sparseCap, c->nsparse, sizeof(sparse_t))) return AGPU_ENOMEM;
        const int small = smallPages(va, size) || hugeMisfit(va, size);        /* a sparse range takes pages of every size, or only small ones */
        h = reserve(c, va, size, 1, small);
        if (!h) return AGPU_ENOSPC;
        c->sparses[c->nsparse].va = va; c->sparses[c->nsparse].size = size; c->sparses[c->nsparse].hDma = h;
        c->sparses[c->nsparse].small = small;
        c->nsparse++;
        return AGPU_OK;
    }
    for (i = 0; i < c->nsparse; i++) {
        if (c->sparses[i].va != va || c->sparses[i].size != size) continue;
        uFree(c, c->hDevice, c->sparses[i].hDma);       /* the user client unmapped what was mapped in it first */
        c->sparses[i] = c->sparses[--c->nsparse];
        return AGPU_OK;
    }
    return AGPU_EINVAL;
}

/* ---- channels ------------------------------------------------------------------------------------------------------------ */
static NvU32 mthd(NvU32 subch, NvU32 method, NvU32 count)
{
    /* SEC_OP 31:29 = 1 (incrementing), COUNT 28:16, SUBCHANNEL 15:13, ADDRESS 11:0 (dwords) */
    return (1u << 29) | (count << 16) | (subch << 13) | (method >> 2);
}

static int doorbellMap(void)
{
    if (doorbell) return 1;
    if (!nvc_the_dev) return 0;
    doorbell = mk_map_phys(nvc_the_dev->desc.bar[0].phys + nvc_r->doorbell, 4, MK_CACHE_UNCACHED);
    return doorbell != NULL;
}

/* The doorbell is the one address here that fails without a sign: the write goes elsewhere and the channel never starts.
 * So the family table's address is compared with the one RM rings itself. */
static int doorbellCheck(nvc_accel_chan *ch)
{
    nvc_chan_state *s = mk_alloc(sizeof(*s));
    int ok = 0;
    NvU32 st;
    if (!s) return 0;
    if ((st = chanState(ch->c->hClient, ch->hChan, NV_FALSE, s)))
        mk_log("accel: RM does not say where its doorbell is (0x%x): no channel", st);
    else if (s->doorbell != nvc_r->doorbell)
        mk_log("accel: RM's doorbell is at BAR0 0x%x, ours at 0x%x: no channel", s->doorbell, nvc_r->doorbell);
    else ok = 1;
    if (ok && mk_boot_arg("nvc_clientlog", 0))
        mk_log("accel: channel %u on runlist %u, token 0x%x, doorbell 0x%x (time 0x%x, 0x%x), CHRAM 0x%x: 0x%08x", s->chid,
               s->runlist, ch->token, s->doorbell, s->time[0], s->time[1], s->chram_at, s->chram);
    mk_free(s, sizeof(*s));
    return ok;
}

_Static_assert(NVC_ACCEL_CHAN_SYSTEM == CHAN_BLOCK + 0x1000, "what gpuclient.cpp counts for a channel");
int nvc_accel_chan_alloc(nvc_accel_conn *c, uint32_t runlist, const uint32_t *classes, const uint32_t *subch, uint32_t n,
                         int first, nvc_accel_chan **out)
{
    NV_MEMORY_ALLOCATION_PARAMS m;
    NV_CHANNEL_ALLOC_PARAMS cp;
    NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS sched;
    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tok;
    nvc_accel_chan *ch;
    NvU32 i, *pro;
    int e = AGPU_EIO;

    *out = NULL;
    if (!(nvc_accel_features() & AGPU_FEATURE_EXEC)) return AGPU_ENOSYS;
    if (runlist != AGPU_ENGINE_RUNLIST_GR) return AGPU_ENOSYS;          /* copy and video runlists: later */
    if (!c->hVASpace) return AGPU_ENOTREADY;
    if ((e = classesAllowed(c, classes, n))) return e;
    e = AGPU_EIO;
    if (c->kvaUsed + CHAN_BLOCK > c->kvaSize || !doorbellMap()) return AGPU_ENOSPC;
    ch = mk_alloc(sizeof(*ch));
    if (!ch) return AGPU_ENOMEM;
    ch->c = c;

    /* the block: USERD, completion value, GPFIFO, prologue and kernel pushes, in system memory */
    mk_memset(&m, 0, sizeof(m));
    m.owner = 0x4e564b00;
    m.type = NVOS32_TYPE_IMAGE;
    m.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _PCI) | DRF_DEF(OS32, _ATTR, _PHYSICALITY, _NONCONTIGUOUS) |
             DRF_DEF(OS32, _ATTR, _COHERENCY, _CACHED);
    m.attr2 = DRF_DEF(OS32, _ATTR2, _GPU_CACHEABLE, _NO);
    m.size = CHAN_BLOCK;
    ch->hMem = newHandle(c);
    if (uAlloc(c, c->hDevice, ch->hMem, NV01_MEMORY_SYSTEM, &m)) { ch->hMem = 0; goto fail; }
    m.size = 0x1000;
    ch->hErr = newHandle(c);
    if (uAlloc(c, c->hDevice, ch->hErr, NV01_MEMORY_SYSTEM, &m)) { ch->hErr = 0; goto fail; }
    if (kMap(c, K_DEVICE, ch->hMem, CHAN_BLOCK, "a channel's block", &ch->memMap)) goto fail;
    ch->cpu = ch->memMap.va;
    mk_memset(ch->cpu, 0, CHAN_BLOCK);
    ch->gpu = c->kva + c->kvaUsed;
    if ((e = mapAt(c, ch->hMem, 0, 0, ch->gpu, CHAN_BLOCK, 0))) { ch->gpu = 0; goto fail; }
    c->kvaUsed += CHAN_BLOCK;

    mk_memset(&cp, 0, sizeof(cp));
    cp.hObjectError = ch->hErr;
    cp.gpFifoOffset = ch->gpu + CHAN_GPFIFO;
    cp.gpFifoEntries = GPFIFO_ENTRIES;
    cp.hVASpace = c->hVASpace;
    cp.hUserdMemory[0] = ch->hMem;
    cp.userdOffset[0] = CHAN_USERD;
    cp.engineType = NV2080_ENGINE_TYPE_GR0;
    ch->hChan = newHandle(c);
    e = AGPU_EIO;
    if (uAlloc(c, c->hDevice, ch->hChan, nvc_r->chan_class, &cp)) { ch->hChan = 0; goto fail; }
    if (kMap(c, K_DEVICE, ch->hErr, 0x1000, "a channel's error notifier", &ch->errMap)) goto fail;   /* errors unseen */
    ch->err = ch->errMap.va;

    /* engine objects; the copy engine is the graphics runlist's partner (GRCE) */
    for (i = 0; i < n && i < 8; i++) {
        NVB0B5_ALLOCATION_PARAMETERS ce;
        void *params = NULL;
        if ((classes[i] & 0xff) == 0xb5) {
            NV2080_CTRL_GPU_GET_ENGINE_PARTNERLIST_PARAMS pl;
            mk_memset(&pl, 0, sizeof(pl));
            pl.engineType = NV2080_ENGINE_TYPE_GR0;
            /* RM takes the channel's class here, not the copy engine's: that one it refuses */
            pl.partnershipClassId = nvc_r->ce_partner ? nvc_r->chan_class : classes[i];
            mk_memset(&ce, 0, sizeof(ce));
            ce.version = NVB0B5_ALLOCATION_PARAMETERS_VERSION_1;
            ce.engineType = !uControl(c, c->hSubdevice, NV2080_CTRL_CMD_GPU_GET_ENGINE_PARTNERLIST, &pl, sizeof(pl)) &&
                            pl.numPartners ? pl.partnerList[0] : NV2080_ENGINE_TYPE_COPY0;
            params = &ce;
        }
        ch->hObj[i] = newHandle(c);
        if (uAlloc(c, ch->hChan, ch->hObj[i], classes[i], params)) { ch->hObj[i] = 0; goto fail; }
        ch->nobj = i + 1;
        if ((classes[i] & 0xff) == 0x97) ch->graphics = 1;
        if ((classes[i] & 0xff) == 0xc0) ch->compute = 1;
    }
    chanRules(c, ch->hChan, first);              /* before it runs */
    mk_memset(&sched, 0, sizeof(sched));
    sched.bEnable = NV_TRUE;
    if (uControl(c, ch->hChan, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &sched, sizeof(sched))) goto fail;
    mk_memset(&tok, 0, sizeof(tok));
    if (uControl(c, ch->hChan, NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &tok, sizeof(tok))) goto fail;
    ch->token = tok.workSubmitToken;
    if (!doorbellCheck(ch)) goto fail;

    /* the prologue binds the engine objects to their subchannels (SET_OBJECT takes the class on Volta and later) */
    pro = (NvU32 *)(ch->cpu + CHAN_PROLOGUE);
    for (i = 0; i < n && i < 8; i++) {
        if (subch[i] > 7) continue;
        pro[ch->prologueDwords++] = mthd(subch[i], NVC46F_SET_OBJECT, 1);
        pro[ch->prologueDwords++] = classes[i] & 0xffff;
    }
    chanKnown(NULL, ch);
    *out = ch;
    return AGPU_OK;

fail:
    nvc_accel_chan_free(c, ch);
    return e;
}

void nvc_accel_chan_free(nvc_accel_conn *c, nvc_accel_chan *ch)
{
    NvU32 i;
    if (!ch) return;
    chanKnown(ch, NULL);
    for (i = ch->nobj; i-- > 0;) uFree(c, ch->hChan, ch->hObj[i]);
    if (ch->hChan) uFree(c, c->hDevice, ch->hChan);
    /* with the channel gone nothing reads its block. Its addresses stay used: the kernel range is not reused in version 1 */
    if (ch->ctxVa) nvc_accel_unmap(c, ch->ctxVa, ch->ctxSize);
    if (ch->gpu) nvc_accel_unmap(c, ch->gpu, CHAN_BLOCK);
    kUnmap(c, &ch->memMap);
    kUnmap(c, &ch->errMap);
    if (ch->hErr) uFree(c, c->hDevice, ch->hErr);
    if (ch->hMem) uFree(c, c->hDevice, ch->hMem);
    mk_free(ch, sizeof(*ch));
}

/* ---- interrupting a job ----------------------------------------------------------------------------------------------------
 * The card can leave a compute job between two groups (CTA) and a draw between two triangles or inside one (GfxP), but it saves far more
 * then than at the end of a job, into buffers that are ours to give. RM takes the mode without them, and then the card writes to
 * addresses where nothing is (Xid 44 on an RTX 3070), so the mode is only ever set together with them (PREEMPTION_BIND), and only
 * on cards where that has been tried. nvc_interrupt=1: on the others, too. */
#define CTX_PARTS 7
static const struct { NvU8 id, slot, graphics; } ctxPart[CTX_PARTS] = {     /* engine ids of ctrl0080fifo.h, slots of ctrl2080gr.h */
    { 0x0a, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_MAIN, 0 }, { 0x0b, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_MAIN, 1 },
    { 0x0c, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_SPILL, 1 }, { 0x0d, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_PAGEPOOL, 1 },
    { 0x0e, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_BETACB, 1 }, { 0x0f, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_RTV, 1 },
    { 0x19, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_SETUP, 1 } };
static NvU32 ctxBytes[CTX_PARTS];
static int ctxKnown;                    /* 1: ctxBytes holds what RM said, -1: it did not say */

/* where each buffer lies in the one the channel gets (slots without one: ~0), and the size of it all; 0: this channel gets none */
static NvU64 ctxLayout(nvc_accel_chan *ch, NvU64 *at)
{
    NvU64 size[NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END], sum = 0;
    NvU32 i;
    mk_memset(size, 0, sizeof(size));
    for (i = 0; i < CTX_PARTS; i++) {
        if (ctxPart[i].graphics && !ch->graphics) continue;     /* the first belongs to every channel, also to one without the compute class */
        if (!ctxBytes[i] && ctxPart[i].id != 0x19) return 0;    /* the card has no setup buffer: 0 is an answer there */
        if (size[ctxPart[i].slot] < ctxBytes[i]) size[ctxPart[i].slot] = ctxBytes[i];
    }
    for (i = 0; i < NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END; i++) {
        at[i] = size[i] ? sum : ~0ULL;
        sum += (size[i] + BIG_PAGE - 1) & ~(BIG_PAGE - 1);
    }
    return (sum + HUGE_PAGE - 1) & ~(HUGE_PAGE - 1);
}

uint64_t nvc_accel_chan_ctx_size(nvc_accel_chan *ch)
{
    NvU64 at[NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END];
    NvU32 i;
    if (!evClient || !(ch->graphics || ch->compute)) return 0;
    if (!nvc_r->interrupt && !mk_boot_arg("nvc_interrupt", 0)) return 0;
    if (!__atomic_load_n(&ctxKnown, __ATOMIC_ACQUIRE)) {        /* two at once ask the same and get the same */
        int known = 1;
        for (i = 0; i < CTX_PARTS; i++) {
            NV0080_CTRL_FIFO_GET_ENGINE_CONTEXT_PROPERTIES_PARAMS e;
            NvU32 st;
            mk_memset(&e, 0, sizeof(e));
            e.engineId = ctxPart[i].id;
            st = kControl(evClient, K_DEVICE, NV0080_CTRL_CMD_FIFO_GET_ENGINE_CONTEXT_PROPERTIES, &e, sizeof(e));
            if (st || e.alignment > BIG_PAGE) { mk_log("accel: buffer 0x%x for interrupting: 0x%x, alignment %u: no job is interrupted", ctxPart[i].id, st, e.alignment); known = -1; break; }
            ctxBytes[i] = e.size;
        }
        __atomic_store_n(&ctxKnown, known, __ATOMIC_RELEASE);
    }
    return ctxKnown < 0 ? 0 : ctxLayout(ch, at);
}

/* 1: the engine works on this channel's job; 2: the host has it; 3: both, so it is the engine's next one, or the only one; 4: just its
 * context is still on the engine; 0: it is off the card; -1: not to be seen here (Turing). While one draw keeps the engine, the next
 * channel claims the engine as well: read on an RTX 3050 Ti as 0x98e for the one that draws, 0xcce for the one that waits, 0x18a for one
 * that has nothing to do */
int nvc_accel_chan_on_card(nvc_accel_chan *ch)
{
    nvc_chan_state *s = mk_alloc(sizeof(*s));
    int r = -1;
    if (!s) return -1;
    if (!chanState(ch->c->hClient, ch->hChan, NV_FALSE, s) && s->chram_at)      /* NV_CHRAM_CHANNEL: 6 ON_PBDMA, 7 ON_ENG, 11 ENG_BUSY */
    {
        const NvU32 at = s->chram & (1u << 7 | 1u << 11);
        r = (at == (1u << 7 | 1u << 11) ? 1 : at ? 4 : 0) | (s->chram & 1u << 6 ? 2 : 0);
    }
    mk_free(s, sizeof(*s));
    return r;
}

/* Turing keeps a channel's state where only the host engine sees it: no job can be interrupted safely there, nor its owner told */
int nvc_accel_shows_jobs(void) { return nvc_r->chan_class != 0xc46f; }

int nvc_accel_chan_run(nvc_accel_chan *ch, int on)
{
    NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS sched;
    mk_memset(&sched, 0, sizeof(sched));
    sched.bEnable = on ? NV_TRUE : NV_FALSE;
    if (uControl(ch->c, ch->hChan, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &sched, sizeof(sched))) return AGPU_EIO;
    ch->off = !on;
    if (on && nvc_card_enter()) {
        if (nvc_card_here()) *doorbell = ch->token;     /* a ring while it was off may be lost; one too many does nothing */
        nvc_card_leave();
    }
    return AGPU_OK;
}

/* AGPU_OK: mem belongs to the channel now, until nvc_accel_chan_free, also if RM refused the call: who knows what the card has of it. */
int nvc_accel_chan_bind(nvc_accel_conn *c, nvc_accel_chan *ch, nvc_accel_bo *mem)
{
    NV2080_CTRL_GR_CTXSW_PREEMPTION_BIND_PARAMS b;
    NvU64 at[NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END], size, va = (c->kva + c->kvaUsed + HUGE_PAGE - 1) & ~(HUGE_PAGE - 1);
    NvU32 i, st;
    int e;
    if (ch->ctxVa || ctxKnown <= 0 || !(size = ctxLayout(ch, at)) || mem->size < size) return AGPU_EINVAL;
    if (va + size > c->kva + c->kvaSize) return AGPU_ENOSPC;
    if ((e = mapAt(c, mem->hMem, mem->vram, 0, va, size, 0))) return e;
    c->kvaUsed = va + size - c->kva;
    ch->ctxVa = va; ch->ctxSize = size;
    mk_memset(&b, 0, sizeof(b));
    b.hClient = c->hClient; b.hChannel = ch->hChan;
    for (i = 0; i < NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END; i++) if (at[i] != ~0ULL) b.vMemPtrs[i] = va + at[i];
    if (ch->compute) {
        b.flags |= DRF_DEF(2080, _CTRL_GR_SET_CTXSW_PREEMPTION_MODE_FLAGS, _CILP, _SET);
        b.cilpPreemptMode = NV2080_CTRL_SET_CTXSW_PREEMPTION_MODE_COMPUTE_CTA;
    }
    if (ch->graphics) {
        b.flags |= DRF_DEF(2080, _CTRL_GR_SET_CTXSW_PREEMPTION_MODE_FLAGS, _GFXP, _SET);
        b.gfxpPreemptMode = NV2080_CTRL_SET_CTXSW_PREEMPTION_MODE_GFX_GFXP;
    }
    st = kControl(c->hClient, c->hSubdevice, NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND, &b, sizeof(b));
    mk_log("accel: channel 0x%x: may be interrupted inside a job, %llu KiB of %s memory%s (0x%x)", ch->hChan, (unsigned long long)(size >> 10),
           mem->vram ? "video" : "system", st ? ": REFUSED" : "", st);
    return AGPU_OK;
}

/* The card's value says how far it is behind the last one pushed: less than SLOTS (nvc_accel_chan_room), also where the low half of a
 * 32-bit release wraps. The completion thread calls this without the channel's lock, so
 * the card's value is read first: its submission was in ch->seq before the doorbell rang, and what is read after it is
 * not older. A value that still makes no sense, newer than anything pushed or too old, counts as nothing new. It must
 * never be widened to a huge one: every later fence of the channel would signal at once (seen on a GB206: a copy was
 * "done" while its data was still on the way). That goes for 64-bit releases as well: the value lies where the program's own work
 * on the card can write it, and with one past the last push the ring never has room again. */
uint64_t nvc_accel_chan_completed(nvc_accel_chan *ch)
{
    const NvU64 done = __atomic_load_n(&ch->done, __ATOMIC_RELAXED);
    const NvU64 sem = nvc_r->sem64 ? __atomic_load_n((NvU64 *)(ch->cpu + CHAN_SEM), __ATOMIC_ACQUIRE)
                                   : __atomic_load_n((NvU32 *)(ch->cpu + CHAN_SEM), __ATOMIC_ACQUIRE);
    const NvU64 seq = __atomic_load_n(&ch->seq, __ATOMIC_ACQUIRE), behind = nvc_r->sem64 ? seq - sem : (NvU32)seq - (NvU32)sem;
    if (behind >= SLOTS || behind > seq || seq - behind <= done) return done;
    __atomic_store_n(&ch->done, seq - behind, __ATOMIC_RELAXED);
    return seq - behind;
}

/* How far the GPU has read the ring. Blackwell's USERD has no GP_GET (Nvca6fControl): there everything up to the last
 * completed submission is read, as nvidia-push does with its progress semaphore. */
static NvU32 gpGet(nvc_accel_chan *ch)
{
    NvU64 done;
    if (nvc_r->gp_get) return *(volatile NvU32 *)(ch->cpu + CHAN_USERD + USERD_GP_GET) % GPFIFO_ENTRIES;
    done = nvc_accel_chan_completed(ch);
    return done ? ch->endPut[done % SLOTS] : 0;
}

uint32_t nvc_accel_chan_room(nvc_accel_chan *ch)
{
    NvU32 used = (ch->put + GPFIFO_ENTRIES - gpGet(ch)) % GPFIFO_ENTRIES;
    if (ch->seq - nvc_accel_chan_completed(ch) >= SLOTS - 1) return 0;
    return GPFIFO_ENTRIES - 1 - used;
}

/* The card is gone (fell off the bus, lost its power): then nothing it owes comes any more, and nobody writes an error notifier either: RM only
 * gives the card up (osHandleGpuLost). A single lost read is nothing (cardlost.h), so all ones five times, a second apart: the desktop's
 * own watch, which starts the PC again, needs three and goes first. Asked only while somebody waits for work. */
#define GONE_LOOKS 5
static int cardGone(void)
{
    static volatile NvU32 *reg;
    static NvU64 next;
    static NvU32 silent;
    NvU64 now, at = __atomic_load_n(&next, __ATOMIC_ACQUIRE);
    NvU32 n = __atomic_load_n(&silent, __ATOMIC_ACQUIRE);
    const int gate = nvc_gate_is(&nvc_card_gate);
    if (n >= GONE_LOOKS || gate == NVC_GATE_LOST) return 1;
    if (gate == NVC_GATE_SHUT) return 0;                /* asleep, not gone */
    if ((now = mk_now_ns()) < at || !nvc_the_dev ||
        !__atomic_compare_exchange_n(&next, &at, now + 1000000000ull, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 0;
    if (!reg) reg = mk_map_phys(nvc_the_dev->desc.bar[0].phys, 4, MK_CACHE_UNCACHED);
    n = nvc_card_given_up() || (reg && *reg == 0xffffffffu) ? n + 1 : 0;
    if (n == GONE_LOOKS) mk_log("accel: the card is gone: every channel ends here");
    __atomic_store_n(&silent, n, __ATOMIC_RELEASE);
    return n >= GONE_LOOKS;
}

int nvc_accel_chan_error(nvc_accel_chan *ch)
{
    if (!ch->dead && cardGone()) ch->dead = 1;
    /* NvNotification {timeStamp[2], info32 (the Xid), info16, status}: RM writes status 0xffff when it kills the channel */
    if (!ch->dead && ch->err && *(volatile NvU16 *)(ch->err + 14) == 0xffff) {
        ch->dead = 1;
        mk_log("accel: channel 0x%x killed by RM: Xid %u", ch->hChan, *(volatile NvU32 *)(ch->err + 8));
        if (mayLog()) mk_trace_error("accel: channel 0x%x killed: Xid %u", ch->hChan, *(volatile NvU32 *)(ch->err + 8));
    }
    return ch->dead;
}

int nvc_accel_chan_timed_out(nvc_accel_chan *ch) { return ch->dead && ch->err && *(volatile NvU32 *)(ch->err + 8) == XID_CTXSW_TIMEOUT; }

void nvc_accel_chan_info(nvc_accel_chan *ch, struct nvc_accel_chan_info *o)
{
    const volatile NvU32 *userd = (const volatile NvU32 *)(ch->cpu + CHAN_USERD);
    o->completed = nvc_accel_chan_completed(ch); o->seq = ch->seq;
    o->put = ch->put; o->userd_put = userd[USERD_GP_PUT / 4]; o->userd_get = userd[USERD_GP_GET / 4];
    o->token = ch->token; o->doorbell = nvc_r->doorbell;
    o->xid = ch->err ? *(volatile NvU32 *)(ch->err + 8) : 0;
    o->err_info16 = ch->err ? *(volatile NvU16 *)(ch->err + 12) : 0;
    o->err_status = ch->err ? *(volatile NvU16 *)(ch->err + 14) : 0;
}

static void gpEntry(nvc_accel_chan *ch, NvU64 va, NvU32 bytes, int noPrefetch)
{
    volatile NvU32 *e = (volatile NvU32 *)(ch->cpu + CHAN_GPFIFO + ch->put * 8);
    e[0] = (NvU32)va & ~3u;                                                       /* GET 31:2, FETCH unconditional */
    e[1] = ((NvU32)(va >> 32) & 0xff) | ((bytes / 4) << 10) | (noPrefetch ? 1u << 31 : 0);   /* LENGTH 30:10, SYNC 31 */
    ch->put = (ch->put + 1) % GPFIFO_ENTRIES;
}

static int push(nvc_accel_chan *ch, const struct agpu_exec_push *p, uint32_t n, uint64_t *seq)
{
    NvU64 s = ch->seq + 1, sem = ch->gpu + CHAN_SEM;
    NvU32 slot = (NvU32)(s % SLOTS), *k = (NvU32 *)(ch->cpu + CHAN_SLOTS + slot * SLOT_SIZE), i, w = 0;
    if (ch->dead || !nvc_card_here()) return AGPU_ENODEV;           /* nothing is written yet: a job the card can't get is refused, not lost */
    if (!ch->prologueDone && ch->prologueDwords) gpEntry(ch, ch->gpu + CHAN_PROLOGUE, ch->prologueDwords * 4, 0);
    ch->prologueDone = 1;
    for (i = 0; i < n; i++) gpEntry(ch, p[i].va, p[i].va_len, p[i].flags & AGPU_EXEC_PUSH_NO_PREFETCH);
    /* the kernel's push: release s as a 64-bit value after the work (WFI), then a non-stall interrupt */
    k[w++] = mthd(0, NVC46F_SEM_ADDR_LO, 5);
    k[w++] = (NvU32)sem & ~3u;
    k[w++] = (NvU32)(sem >> 32) & 0xff;
    k[w++] = (NvU32)s;
    k[w++] = nvc_r->sem64 ? (NvU32)(s >> 32) : 0;
    /* the same host methods on c46f and ca6f (SEM_ADDR_LO 0x5c .. SEM_EXECUTE 0x6c, OPERATION 2:0, RELEASE_WFI 20,
     * PAYLOAD_SIZE 24) */
    k[w++] = NVC46F_SEM_EXECUTE_OPERATION_RELEASE | (NVC46F_SEM_EXECUTE_RELEASE_WFI_EN << 20) |
             ((nvc_r->sem64 ? NVC46F_SEM_EXECUTE_PAYLOAD_SIZE_64BIT : NVC46F_SEM_EXECUTE_PAYLOAD_SIZE_32BIT) << 24);
    k[w++] = mthd(0, NVC46F_NON_STALL_INTERRUPT, 1);
    k[w++] = 0;
    gpEntry(ch, ch->gpu + CHAN_SLOTS + slot * SLOT_SIZE, w * 4, 0);
    ch->endPut[slot] = (NvU16)ch->put;
    __atomic_store_n(&ch->seq, s, __ATOMIC_RELEASE);        /* before the card can finish it: nvc_accel_chan_completed */
    __asm__ volatile("mfence" ::: "memory");
    *(volatile NvU32 *)(ch->cpu + CHAN_USERD + USERD_GP_PUT) = ch->put;
    __asm__ volatile("mfence" ::: "memory");
    *doorbell = ch->token;
    *seq = s;
    return AGPU_OK;
}

int nvc_accel_chan_push(nvc_accel_chan *ch, const struct agpu_exec_push *p, uint32_t n, uint64_t *seq)
{
    int e;
    if (!nvc_card_enter()) return AGPU_ENODEV;
    e = push(ch, p, n, seq);
    nvc_card_leave();
    return e;
}

/* Before a sleep, with the gate shut: nothing new comes. A job that hangs is not waited for longer than ms; RM takes its channel off the card next. */
int nvc_accel_drain(NvU32 ms)
{
    const NvU64 end = mk_now_ns() + ms * 1000000ULL;
    NvU32 i;
    int busy;
    for (;;) {
        for (busy = 0, i = 0; i < CHANS_KNOWN; i++) {
            nvc_accel_chan *ch = chan_list[i];
            if (ch && !ch->off && !ch->dead && nvc_accel_chan_completed(ch) != ch->seq) busy++;
        }
        if (!busy || mk_now_ns() >= end) break;
        mk_sleep_ms(1);
    }
    for (i = 0; busy && i < CHANS_KNOWN; i++) {
        nvc_accel_chan *ch = chan_list[i];
        if (ch && !ch->off && !ch->dead && nvc_accel_chan_completed(ch) != ch->seq)
            mk_log("sleep: channel 0x%x still works after %u ms, completed %llu of %llu: it is taken off the card as it is", ch->hChan, ms,
                   (unsigned long long)nvc_accel_chan_completed(ch), (unsigned long long)ch->seq);
    }
    return busy;
}

/* ---- a channel that got stuck --------------------------------------------------------------------------------------------
 * Everything that tells where it stopped, while it still exists: our memory first, then the registers, then what GSP says
 * (slowest, and the part that may fail). Only reads. */
static void dumpWords(const char *what, const volatile NvU32 *w, NvU32 n)
{
    NvU32 i;
    for (i = 0; i + 8 <= n; i += 8)
        mk_log("stuck: %s +0x%03x: %08x %08x %08x %08x %08x %08x %08x %08x", what, i * 4, w[i], w[i + 1], w[i + 2], w[i + 3],
               w[i + 4], w[i + 5], w[i + 6], w[i + 7]);
}

void nvc_accel_chan_dump(nvc_accel_chan *ch, const char *why)
{
    nvc_accel_conn *c = ch->c;
    union {
        nvc_chan_state s;
        NVB06F_CTRL_GET_CHANNEL_HW_STATE_PARAMS hw;
        NV906F_CTRL_GET_MMU_FAULT_INFO_PARAMS mmu;
        NV208F_CTRL_FIFO_GET_CHANNEL_STATE_PARAMS st;
    } *u = mk_alloc(sizeof(*u));
    const volatile NvU32 *userd = (const volatile NvU32 *)(ch->cpu + CHAN_USERD);
    NvHandle diag;
    NvU32 st, v;

    mk_log("stuck: channel 0x%x: %s. Completed %llu of %llu, GP_PUT ours %u, USERD %u, GP_GET %u%s", ch->hChan, why,
           (unsigned long long)nvc_accel_chan_completed(ch), (unsigned long long)ch->seq, ch->put, userd[USERD_GP_PUT / 4],
           userd[USERD_GP_GET / 4], nvc_r->gp_get ? "" : " (not written on this card)");
    mk_log("stuck: class 0x%x, token 0x%x, doorbell BAR0 0x%x, block at 0x%llx", nvc_r->chan_class, ch->token, nvc_r->doorbell,
           (unsigned long long)ch->gpu);
    dumpWords("USERD", userd, 64);
    dumpWords("completion", (const volatile NvU32 *)(ch->cpu + CHAN_SEM), 8);
    dumpWords("GPFIFO", (const volatile NvU32 *)(ch->cpu + CHAN_GPFIFO), 16);
    dumpWords("prologue", (const volatile NvU32 *)(ch->cpu + CHAN_PROLOGUE), 8);
    dumpWords("last kernel push", (const volatile NvU32 *)(ch->cpu + CHAN_SLOTS + (ch->seq % SLOTS) * SLOT_SIZE), 16);
    dumpWords("error notifier", (const volatile NvU32 *)ch->err, 8);
    if (!u) return;

    if ((st = chanState(c->hClient, ch->hChan, NV_TRUE, &u->s))) mk_log("stuck: registers: RM says 0x%x", st);
    else {
        v = u->s.chram;
        mk_log("stuck: RM: channel %u, runlist %u, doorbell BAR0 0x%x (time 0x%x, 0x%x)", u->s.chid, u->s.runlist, u->s.doorbell,
               u->s.time[0], u->s.time[1]);
        /* NV_CHRAM_CHANNEL, gb202/dev_runlist.h. The doorbell makes a channel PENDING or BUSY. Turing has none (0) */
        mk_log("stuck: CHRAM 0x%x: 0x%08x%s%s%s%s%s%s%s%s%s%s%s%s", u->s.chram_at, v, v & 1u << 1 ? " enabled" : " NOT-ENABLED",
               v & 1u << 2 ? " next" : "", v & 1u << 3 ? " busy" : "", v & 1u << 4 ? " PBDMA-FAULTED" : "",
               v & 1u << 5 ? " ENGINE-FAULTED" : "", v & 1u << 6 ? " on-pbdma" : "", v & 1u << 7 ? " on-engine" : "",
               v & 1u << 8 ? " pending" : "", v & 1u << 9 ? " ctx-reload" : "", v & 1u << 10 ? " pbdma-busy" : "",
               v & 1u << 11 ? " engine-busy" : "", v & 1u << 12 ? " ACQUIRE-FAIL" : "");
        mk_log("stuck: runlist registers 0x%x, PREEMPT 0x%08x", u->s.runlist_at, u->s.preempt);
        mk_log("stuck: MMU fault registers: addr 0x%08x%08x inst 0x%08x%08x info 0x%08x status 0x%08x", u->s.fault[1], u->s.fault[0],
               u->s.fault[3], u->s.fault[2], u->s.fault[4], u->s.fault[5]);
        if (u->s.ramfc) {
            /* gb100/dev_ram.h: GP_BASE words 36 and 37, GP_GET 38. Current while the channel is off its PBDMA */
            if (nvc_r->mmu_ver == 3)
                mk_log("stuck: saved host context at 0x%llx: GP_GET %u, GP_BASE 0x%08x 0x%08x", (unsigned long long)u->s.ramfc, u->s.fc[38],
                       u->s.fc[37], u->s.fc[36]);
            dumpWords("RAMFC", u->s.fc, 64);
        } else mk_log("stuck: saved host context not read");
    }

    mk_memset(u, 0, sizeof(*u));
    if (!uControl(c, ch->hChan, NVB06F_CTRL_CMD_GET_CHANNEL_HW_STATE, &u->hw, sizeof(u->hw)))
        mk_log("stuck: GSP: hardware state 0x%x (1 next, 2 reload, 4 pending, 8 engine fault, 16 PBDMA fault, 32 acquire fail)",
               u->hw.state);
    mk_memset(u, 0, sizeof(*u));
    if (!uControl(c, ch->hChan, NV906F_CTRL_CMD_GET_MMU_FAULT_INFO, &u->mmu, sizeof(u->mmu)))
        mk_log("stuck: GSP: MMU fault 0x%08x%08x, type 0x%x %.31s", u->mmu.addrHi, u->mmu.addrLo, u->mmu.faultType,
               u->mmu.faultString);
    diag = newHandle(c);
    if (!uAlloc(c, c->hSubdevice, diag, NV20_SUBDEVICE_DIAG, NULL)) {
        mk_memset(u, 0, sizeof(*u));
        u->st.hClient = c->hClient;
        u->st.hChannel = ch->hChan;
        if (!uControl(c, diag, NV208F_CTRL_CMD_FIFO_GET_CHANNEL_STATE, &u->st, sizeof(u->st)))
            mk_log("stuck: GSP: enabled %d, scheduled %d, contention %d, error recovery deferred %d; RM: runlist set %d", u->st.bEnabled,
                   u->st.bScheduled, u->st.bContention, u->st.bDeferRC, u->st.bRunlistSet);
        uFree(c, c->hSubdevice, diag);
    }
    mk_free(u, sizeof(*u));
    mk_log("stuck: end");
}

#undef mk_log                               /* the host checks include this file */
