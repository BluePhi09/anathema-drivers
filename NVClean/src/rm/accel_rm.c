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
            /* CPU mappings go through rm_kernel_rmapi_op: they are the kernel's own (the user client maps them on) */
            break;
    }
}
