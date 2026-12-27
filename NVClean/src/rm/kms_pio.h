/* kms_pio.h: in front of the modesetting core's files that touch the display channels' registers (build/nvkms.mk): a channel's GET that got no answer
 * would be taken for "read to the end" (nvEvoMakeRoom) and commands the card hasn't fetched yet overwritten.
 * SPDX-License-Identifier: MIT */
#include "nvkms-dma.h"
#include "card_rm.h"
static inline NvU32 nvc_pio_read(const void *base, NvU32 at)
{
    const NvU32 v = nvc_card_read((char *)base + at, 4, 0);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}
static inline void nvc_pio_write(void *base, NvU32 at, NvU32 v) { if (nvc_card_here()) nvDmaStorePioMethod(base, at, v); }
#define nvDmaLoadPioMethod nvc_pio_read
#define nvDmaStorePioMethod nvc_pio_write
