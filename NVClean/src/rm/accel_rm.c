/*
 * accel_rm.c: RM API calls made for a user process, at user privilege. Built inside NVIDIA's resource manager (with
 * its headers, build/nvrm.mk) because the entry points it needs are internal to RM.
 *
 * Why: rm_kernel_rmapi_op makes every object at kernel privilege. A GPFIFO channel made that way is a privileged
 * channel (kernel_channel.c: privLevel >= RS_PRIV_LEVEL_KERNEL sets NVOS04_FLAGS_PRIVILEGED_CHANNEL), and a privileged
 * channel runs its pushbuffers with privileged host methods. The GPU user client (src/nvos/accel.c) runs user
 * processes' pushbuffers, so it makes their RM client, channels and the objects under them here, with the privilege a
 * user's ioctl gets on Linux (escape.c), RS_PRIV_LEVEL_USER, never USER_ROOT (which RM treats as admin: privileged
 * channels again). Parameters are in kernel memory (copied in by the user client), so paramLocation is KERNEL.
 *
 * SPDX-License-Identifier: MIT
 */
#include <core/prelude.h>
#include <core/locks.h>
#include <nv.h>
#include <osapi.h>
#include <rmapi/exports.h>
#include <nvos.h>
#include "rmapi/client_resource.h"
#include "nv-kernel-rmapi-ops.h"
#include <class/clc361.h>
#include <gpu/gpu.h>
#include <gpu/bus/kern_bus.h>
#include <gpu/fifo/kernel_fifo.h>
#include <gpu/fifo/kernel_channel.h>
#include <gpu/mem_mgr/mem_desc.h>
#include <kernel/core/thread_state.h>
#include <published/blackwell/gb100/dev_vm.h>
#include <published/blackwell/gb202/dev_ram.h>
#include <published/blackwell/gb202/dev_runlist.h>
#include "chanstate.h"

void NV_API_CALL nvc_rm_user_op(void *ops_cmd)
{
    nvidia_kernel_rmapi_ops_t *ops = ops_cmd;
    API_SECURITY_INFO sec;

    portMemSet(&sec, 0, sizeof(sec));
    sec.privLevel = RS_PRIV_LEVEL_USER;
    sec.paramLocation = PARAM_LOCATION_KERNEL;

    switch (ops->op)
    {
        case NV01_FREE:             Nv01FreeWithSecInfo(&ops->params.free, sec); break;
        case NV04_ALLOC:            Nv04AllocWithAccessSecInfo(&ops->params.alloc, sec); break;
        case NV04_CONTROL:          Nv04ControlWithSecInfo(&ops->params.control, sec); break;
        case NV04_MAP_MEMORY_DMA:   Nv04MapMemoryDmaWithSecInfo(&ops->params.mapMemoryDma, sec); break;
        case NV04_UNMAP_MEMORY_DMA: Nv04UnmapMemoryDmaWithSecInfo(&ops->params.unmapMemoryDma, sec); break;
        case NV04_DUP_OBJECT:       Nv04DupObjectWithSecInfo(&ops->params.dupObject, sec); break;
        default:
            /* no NV04_MAP_MEMORY: on a user client RM prepares an mmap; accel.c maps on a kernel client (kMap) */
            break;
    }
}

/* Under RM's API and GPU locks, because PRAMIN's window is RM's own and is put back here as found. */
static void chanState(OBJGPU *pGpu, KernelChannel *pKernelChannel, NvBool bRamfc, nvc_chan_state *s)
{
    KernelFifo *pKernelFifo = GPU_GET_KERNEL_FIFO(pGpu);
    KernelBus *pKernelBus = GPU_GET_KERNEL_BUS(pGpu);
    MEMORY_DESCRIPTOR *pRamfc = NULL;
    NvU32 i;

    s->doorbell = pKernelFifo->vfPageOffset + NVC361_NOTIFY_CHANNEL_PENDING;
    s->chid = pKernelChannel->ChID;
    s->runlist = kchannelGetRunlistId(pKernelChannel);
    for (i = 0; i < 2; i++) s->time[i] = GPU_REG_RD32(pGpu, GPU_GET_VREG_OFFSET(pGpu, NV_VIRTUAL_FUNCTION_TIME_0));
    for (i = 0; i < 6; i++) s->fault[i] = GPU_REG_RD32(pGpu, 0xB83080 + i * 4);
    /* The channel RAM and the runlist registers per runlist came with Ampere (kfifoIsPerRunlistChramSupportedInHw). On
     * Turing RM's table has no address for them, and the offsets would be other registers: left at 0 there. */
    if (kfifoIsPerRunlistChramEnabled(pKernelFifo) &&
        kfifoEngineInfoXlate_HAL(pGpu, pKernelFifo, ENGINE_INFO_TYPE_RUNLIST, s->runlist,
                                 ENGINE_INFO_TYPE_CHRAM_PRI_BASE, &s->chram_at) == NV_OK)
    {
        s->chram_at += NV_CHRAM_CHANNEL(s->chid);
        s->chram = GPU_REG_RD32(pGpu, s->chram_at);
    }
    if (kfifoIsPerRunlistChramEnabled(pKernelFifo) &&
        kfifoEngineInfoXlate_HAL(pGpu, pKernelFifo, ENGINE_INFO_TYPE_RUNLIST, s->runlist,
                                 ENGINE_INFO_TYPE_RUNLIST_PRI_BASE, &s->runlist_at) == NV_OK)
        /* Ampere and Ada have it at 0x98 (ampere/ga100/dev_runlist.h), Blackwell GB20x at 0x14 */
        s->preempt = GPU_REG_RD32(pGpu, s->runlist_at + (IsAMPERE(pGpu) || IsADA(pGpu) ? 0x98 : NV_RUNLIST_PREEMPT));

    if (bRamfc &&
        kfifoChannelGetFifoContextMemDesc_HAL(pGpu, pKernelFifo, pKernelChannel, FIFO_CTX_RAMFC, &pRamfc) == NV_OK &&
        pRamfc != NULL && memdescGetAddressSpace(pRamfc) == ADDR_FBMEM)
    {
        NvU64 at = memdescGetPhysAddr(pRamfc, AT_GPU, 0);
        NvU64 window = kbusGetBAR0WindowVidOffset_HAL(pGpu, pKernelBus);

        if ((at & 0xffff) + sizeof(s->fc) <= 0x10000 &&
            kbusSetBAR0WindowVidOffset_HAL(pGpu, pKernelBus, at & ~0xffffULL) == NV_OK)
        {
            for (i = 0; i < NV_ARRAY_ELEMENTS(s->fc); i++)
                s->fc[i] = GPU_REG_RD32(pGpu, DRF_BASE(NV_PRAMIN) + (NvU32)(at & 0xffff) + i * 4);
            s->ramfc = at;
            NV_ASSERT_OK(kbusSetBAR0WindowVidOffset_HAL(pGpu, pKernelBus, window));
        }
    }
}

NvU32 NV_API_CALL nvc_rm_chan_state(NvHandle hClient, NvHandle hChannel, NvBool bRamfc, nvc_chan_state *s)
{
    THREAD_STATE_NODE threadState;
    RsClient *pClient = NULL;
    KernelChannel *pKernelChannel = NULL;
    NV_STATUS status;

    portMemSet(s, 0, sizeof(*s));
    threadStateInit(&threadState, THREAD_STATE_FLAGS_NONE);
    if ((status = rmapiLockAcquire(API_LOCK_FLAGS_NONE, RM_LOCK_MODULES_DIAG)) == NV_OK)
    {
        if ((status = serverGetClientUnderLock(&g_resServ, hClient, &pClient)) == NV_OK &&
            (status = CliGetKernelChannel(pClient, hChannel, &pKernelChannel)) == NV_OK &&
            (status = rmGpuLocksAcquire(GPUS_LOCK_FLAGS_NONE, RM_LOCK_MODULES_DIAG)) == NV_OK)
        {
            chanState(GPU_RES_GET_GPU(pKernelChannel), pKernelChannel, bRamfc, s);
            rmGpuLocksRelease(GPUS_LOCK_FLAGS_NONE, NULL);
        }
        rmapiLockRelease();
    }
    threadStateFree(&threadState, THREAD_STATE_FLAGS_NONE);
    return status;
}
