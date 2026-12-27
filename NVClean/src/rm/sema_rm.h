/* sema_rm.h: in front of RM's channel_utils.c (build/nvrm.mk). RM's own copy channel, which wipes video memory before a program gets it, says "done" with a number
 * in video memory. Read through BAR1 without an answer it would be all ones, later than every number: memory given out that isn't wiped yet.
 * SPDX-License-Identifier: MIT */
#include "gpu/mem_mgr/channel_utils.h"
#include "gpu/gpu_access.h"
#include "card_rm.h"
#undef MEM_RD32
#define MEM_RD32(p) nvc_card_read((volatile void *)(p), 4, 0)
