/* kapi_mem.c: the RM handles behind a KAPI memory object (NVIDIA's own structures), so that kms.c can have the lit surface
 * duplicated for the kernel's copies. Built with the modesetting core's headers (build/nvkms.mk).
 * SPDX-License-Identifier: MIT */
#include "nvkms-kapi-internal.h"
#include "nv-kernel-rmapi-ops.h"
#include "nvidia-modeset-os-interface.h"
void nvc_kapi_memory(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU32 *hClient, NvU32 *hMem, NvU64 *size);
void nvc_kapi_memory(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU32 *hClient, NvU32 *hMem, NvU64 *size)
{
    *hClient = dev->hRmClient;
    *hMem = mem->hRmHandle;
    *size = mem->size;
}

/* As the KAPI's own mapping for the kernel (nvkms-kapi.c, MapMemory, over nvkms-rmapi-dgpu.c, nvRmApiMapMemory, which the core keeps to itself), but only the first bytes: BAR1 may be as small as 256 MB, and nobody but
 * the card draws into what lies behind them. kapi.unmapMemory takes it back, by its address. */
void *nvc_kapi_map(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU64 bytes);
void *nvc_kapi_map(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU64 bytes)
{
    nvidia_kernel_rmapi_ops_t ops = { 0 };
    if (bytes > mem->size) return NULL;
    ops.op = NV04_MAP_MEMORY;
    ops.params.mapMemory.hClient = dev->hRmClient;
    ops.params.mapMemory.hDevice = dev->hRmSubDevice;
    ops.params.mapMemory.hMemory = mem->hRmHandle;
    ops.params.mapMemory.length = bytes;
    nvkms_call_rm(&ops);
    return ops.params.mapMemory.status == NV_OK ? NvP64_VALUE(ops.params.mapMemory.pLinearAddress) : NULL;
}
