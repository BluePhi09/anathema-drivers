/* kapi_mem.c: the RM handles behind a KAPI memory object (NVIDIA's own structures), so that kms.c can have the lit surface
 * duplicated for the kernel's copies. Built with the modesetting core's headers (build/nvkms.mk).
 * SPDX-License-Identifier: MIT */
#include "nvkms-kapi-internal.h"
void nvc_kapi_memory(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU32 *hClient, NvU32 *hMem, NvU64 *size);
void nvc_kapi_memory(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU32 *hClient, NvU32 *hMem, NvU64 *size)
{
    *hClient = dev->hRmClient;
    *hMem = mem->hRmHandle;
    *size = mem->size;
}
