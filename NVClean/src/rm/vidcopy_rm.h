/* vidcopy_rm.h: in front of RM's mem_utils.c (build/nvrm.mk). The processor copies page table entries there from video memory into a new table (memmgrMemCopy, through BAR2).
 * An entry read without an answer would be all ones: a valid one, with another program's memory behind it. Half an entry of all ones is read again by src/nvos/card.c.
 * SPDX-License-Identifier: MIT */
#include "nvport/nvport.h"
#include "card_rm.h"
static inline void *nvc_vid_copy(void *to, NvLength room, const void *from, NvLength size)
{
    NvLength i;
    if (size > room || size > 0x10000 || (((NvUPtr)to | (NvUPtr)from | size) & 7)) return portMemCopy(to, room, from, size);
    for (i = 0; i < size; i += 8) {
        volatile NvU32 *w = (volatile NvU32 *)((NvUPtr)from + i);
        NvU64 v = *(volatile NvU64 *)w;
        if ((NvU32)v == 0xffffffffu || (NvU32)(v >> 32) == 0xffffffffu) { v = nvc_card_read(w, 4, 0); v |= (NvU64)nvc_card_read(w + 1, 4, 0) << 32; }
        *(volatile NvU64 *)((NvUPtr)to + i) = v;
    }
    return to;
}
#undef portMemCopy
#define portMemCopy nvc_vid_copy
