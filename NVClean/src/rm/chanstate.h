/*
 * chanstate.h: what RM and the registers say about one channel (accel_rm.c), for the report on a channel that got stuck
 * and for checking our doorbell address against RM's. Include after NVIDIA's types.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_CHANSTATE_H
#define NVCLEAN_CHANSTATE_H

typedef struct nvc_chan_state {
    NvU32 doorbell;             /* where RM rings: BAR0 offset */
    NvU32 chid, runlist;
    NvU32 chram_at, chram;      /* the channel's NV_CHRAM_CHANNEL: BAR0 offset and value */
    NvU32 runlist_at, preempt;  /* its runlist's registers, and NV_RUNLIST_PREEMPT */
    NvU32 time[2];              /* NV_VIRTUAL_FUNCTION_TIME_0 of the doorbell's page, read twice: it counts */
    NvU32 fault[6];             /* the MMU's last fault that went to no buffer: address, instance, info, status */
    NvU64 ramfc;                /* the saved host context in video memory; 0: not read */
    NvU32 fc[64];
} nvc_chan_state;

/* Only reads. NV_OK, or why RM does not know the channel. ramfc: also the saved host context, through PRAMIN's window. */
NvU32 NV_API_CALL nvc_rm_chan_state(NvHandle hClient, NvHandle hChannel, NvBool ramfc, nvc_chan_state *s);

#endif
