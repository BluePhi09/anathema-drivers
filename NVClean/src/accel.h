/*
 * accel.h: the boundary between the GPU user client (src/kext/gpuclient.cpp, IOKit) and its RM backend
 * (src/nvos/accel.c, NVIDIA's headers), as mk.h is for the display. Plain C, fixed-width integers, opaque handles.
 *
 * The user client owns the interface (AnathemaGPU.h): argument checks, handle tables, sync objects, lifetime, CPU
 * mappings (of system memory: video memory has none). The backend owns the RM objects: one RM client per connection with its device, subdevice and VA space,
 * memory, mappings into the VA space, channels. Every call returns 0 or a negative AGPU_E* (mapped to IOReturn by
 * the user client).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_ACCEL_H
#define NVCLEAN_ACCEL_H

#include <stdint.h>
#include "uapi/AnathemaGPU.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    AGPU_OK = 0,
    AGPU_EINVAL = -1,       /* kIOReturnBadArgument */
    AGPU_ENOMEM = -2,       /* kIOReturnNoMemory */
    AGPU_ENOSPC = -3,       /* kIOReturnNoResources: VRAM, BAR1 or VA exhausted */
    AGPU_ENODEV = -4,       /* kIOReturnNoDevice: the GPU is not up, or was lost */
    AGPU_ENOSYS = -5,       /* kIOReturnUnsupported */
    AGPU_EBUSY = -6,        /* kIOReturnBusy */
    AGPU_ENOTREADY = -7,    /* kIOReturnNotReady: VM_INIT first */
    AGPU_EIO = -8,          /* kIOReturnIOError: RM refused (its status is logged) */
};

typedef struct nvc_accel_conn nvc_accel_conn;   /* per connection */
typedef struct nvc_accel_bo nvc_accel_bo;       /* a memory object */
typedef struct nvc_accel_chan nvc_accel_chan;   /* a GPFIFO channel */

/* 1 when the GPU is up and its RM can take user clients (not under nvc_mock: there is no RM there) */
int nvc_accel_ready(void);
/* nvc_mock=1: the user client still opens, with only the calls that need no RM (parameters, sync objects), so the
 * interface's kernel side can be tested on the mock device */
int nvc_accel_mock(void);
uint64_t nvc_accel_features(void);
void nvc_power_watch(void);                    /* tells RM when a laptop goes on or off mains power (perf.c) */
void nvc_perf_log(void);                       /* nvc_perflog=S: performance level and temperature to the log (perf.c) */
uint64_t nvc_accel_vram(void);                 /* the card's video memory in bytes; 0: RM did not say */
int nvc_accel_device_info(nvc_accel_conn *c, struct agpu_device_info *out);
int nvc_accel_getparam(nvc_accel_conn *c, uint64_t param, uint64_t *value);
int nvc_accel_class_list(nvc_accel_conn *c, uint32_t engines, uint32_t *classes, uint32_t max, uint32_t *n);
int nvc_accel_zcull_info(nvc_accel_conn *c, struct agpu_zcull_info *out);

int nvc_accel_open(nvc_accel_conn **out);
void nvc_accel_close(nvc_accel_conn *c);       /* frees everything the connection still has, channels first */
#ifdef AGPU_LEAVES
void nvc_accel_leave(nvc_accel_conn *c);       /* first of all when it closes: nobody waits for its work any more. Calls of it may still run */
#endif
int nvc_accel_vm_init(nvc_accel_conn *c, uint64_t kernel_addr, uint64_t kernel_size);

/* Memory. VRAM: RM allocates it. System memory: the user client supplies wired pages (its own buffer, an IOSurface's
 * or a user range) as a list of physical addresses, and RM describes them (NV01_MEMORY_SYSTEM_OS_DESCRIPTOR). */
int nvc_accel_bo_vram(nvc_accel_conn *c, uint64_t size, uint64_t align, uint32_t kind, nvc_accel_bo **out);
uint64_t nvc_accel_vram_takes(uint64_t size);  /* what RM takes of video memory for that size: whole pages of its own */
int nvc_accel_heap_size(nvc_accel_conn *c, uint64_t *bytes);   /* video memory RM hands out, used or not */
int nvc_accel_bo_pages(nvc_accel_conn *c, const uint64_t *phys, uint64_t npages, int cached, nvc_accel_bo **out);
/* a screen's lit surface (kms.c), for the kernel's own connection only: a duplicate of the display's memory object */
int nvc_accel_bo_lit(nvc_accel_conn *c, int head, nvc_accel_bo **out, uint64_t *size);
int nvc_accel_mapped(nvc_accel_conn *c, uint64_t va, uint64_t size);    /* 1: one mapping of c covers the range */
/* memory that another connection has mapped at [va, va + size), as a memory object of c: *off is where va lies in it */
int nvc_accel_bo_at(nvc_accel_conn *from, uint64_t va, uint64_t size, nvc_accel_conn *c, nvc_accel_bo **out, uint64_t *off);
void nvc_accel_bo_free(nvc_accel_conn *c, nvc_accel_bo *bo);   /* after every binding of it is gone */
int nvc_accel_keep_pages(void);    /* 1: the GPU no longer answers and may still reach pages it had: they are never given back */

/* GPU VA: map a BO range at a fixed address of the connection's VA space, unmap, sparse ranges. */
int nvc_accel_map(nvc_accel_conn *c, nvc_accel_bo *bo, uint64_t bo_offset, uint64_t va, uint64_t size, uint32_t kind);
int nvc_accel_unmap(nvc_accel_conn *c, uint64_t va, uint64_t size);
int nvc_accel_sparse(nvc_accel_conn *c, uint64_t va, uint64_t size, int on);

/* Who gets the card, and for how long (accel.c, "whose turn"). nvc_rules=MASK: the rules in force, all of them by default. */
enum { NVC_RULE_FIRST = 1, NVC_RULE_PREEMPT = 2, NVC_RULE_LIMIT = 4, NVC_RULE_ACCOUNT = 8, NVC_RULE_RESERVE = 16, NVC_RULE_CLOSE = 32, NVC_RULE_SHARE = 64 };
int nvc_accel_rule(uint32_t rule);
#define NVC_LIMIT_MS 2000               /* a job that keeps others off the card longer is ended with its channel (nvc_joblimit=ms) */
#define NVC_LIMIT_SHORT_MS 200          /* the same while a user's account of lost time is over (losttime.h) */
uint32_t nvc_accel_limit_ms(void);      /* the usual one */
/* SHARE (gpuclient.cpp): a job that can't be interrupted and keeps WindowServer waiting. Looked at from _LOOK, counted from _MS, dear from _LONG */
#define NVC_SHARE_LOOK_MS 15
#define NVC_SHARE_MS 30
#define NVC_SHARE_LONG_MS 100
int nvc_accel_time_limit(uint32_t ms);  /* calls RM: no locks that EXEC takes */

/* Channels: a GPFIFO channel on a runlist with the engine objects asked for; the kernel writes GPFIFO entries for
 * EXEC and a semaphore release after them. push returns the completion value that release writes; completed reads
 * the last value the GPU wrote. */
#define NVC_ACCEL_CHAN_SYSTEM 0x11000  /* system memory of a channel: its block and its error notifier */
/* first: WindowServer's channel, which gets its turn between any two others */
int nvc_accel_chan_alloc(nvc_accel_conn *c, uint32_t runlist, const uint32_t *classes, const uint32_t *subchannels,
                         uint32_t n, int first, nvc_accel_chan **out);
void nvc_accel_chan_free(nvc_accel_conn *c, nvc_accel_chan *ch);
/* Interrupting a channel inside a job (accel.c, "interrupting a job"): how much memory that takes (0: never for this one), whether the
 * card works on it, off and on again, and the buffer itself, for a channel that is off the card. The memory outlives the channel. */
#define NVC_LONG_JOB_MS 10
uint64_t nvc_accel_chan_ctx_size(nvc_accel_chan *ch);
int nvc_accel_chan_on_card(nvc_accel_chan *ch);
int nvc_accel_shows_jobs(void);                                 /* 0: a card that never shows whose job it works on (Turing) */
int nvc_accel_chan_run(nvc_accel_chan *ch, int on);
int nvc_accel_chan_bind(nvc_accel_conn *c, nvc_accel_chan *ch, nvc_accel_bo *mem);
uint32_t nvc_accel_chan_room(nvc_accel_chan *ch);              /* free GPFIFO entries */
int nvc_accel_chan_push(nvc_accel_chan *ch, const struct agpu_exec_push *p, uint32_t n, uint64_t *seq);
uint64_t nvc_accel_chan_completed(nvc_accel_chan *ch);
int nvc_accel_chan_error(nvc_accel_chan *ch);                  /* nonzero: the channel is dead (device lost) */
int nvc_accel_chan_timed_out(nvc_accel_chan *ch);              /* ... because its job kept others off the card */
void nvc_accel_chan_dump(nvc_accel_chan *ch, const char *why); /* a stuck channel in the log, before it is freed */
/* The channel's state as memory shows it, without asking RM: the ring, the completion value, the error notifier. */
struct nvc_accel_chan_info {
    uint64_t completed, seq;            /* the last completion value written, and the last one pushed */
    uint32_t put, userd_put, userd_get; /* GPFIFO: ours; USERD's GP_PUT and GP_GET */
    uint32_t token, doorbell;           /* and the doorbell's offset in BAR0 */
    uint32_t xid;                       /* NvNotification: info32, info16, status (0xffff: RM killed the channel) */
    uint16_t err_info16, err_status;
};
void nvc_accel_chan_info(nvc_accel_chan *ch, struct nvc_accel_chan_info *out);
/* The last thing RM refused to anyone: a class or control command, and RM's status. Zeros: nothing yet */
void nvc_accel_last_failure(uint32_t *what, uint32_t *status);
/* fn runs on the GPU's interrupt thread at every non-stall interrupt (completions): it must only wake someone */
void nvc_accel_set_notify(void (*fn)(void));

#ifdef __cplusplus
}
#endif
#endif
