// gpusync.h: timeline sync objects for the GPU user client (docs/GPU-INTERFACE.md, "Sync objects").
//
// Driver-neutral: nothing here knows NVIDIA's resource manager. A sync object is a 64-bit counter that only goes up.
// A point on it is signalled by the CPU (SYNC_SIGNAL), by another point (SYNC_TRANSFER), or by a fence: a
// (fence context, sequence number) pair that the driver completes when the GPU has finished that work. Waiters sleep
// until every (or any) point they wait for is reached. Objects are shared across connections by 128-bit tokens.
// The same module can serve AnathemaNouveau: its channels are fence contexts too.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_GPUSYNC_H
#define NVCLEAN_GPUSYNC_H
#include <stdint.h>
#include <IOKit/IOReturn.h>

struct GSync;           // one timeline
struct GFenceCtx;       // one source of fences (a channel, or a VM bind queue)

bool gsync_init(void);

// freed(arg) runs when the last reference is gone, under this module's lock: for whoever counts the memory.
GSync *gsync_create(uint64_t initial, void (*freed)(void *) = nullptr, void *arg = nullptr);
void gsync_ref(GSync *s);
void gsync_unref(GSync *s);

uint64_t gsync_value(GSync *s);
// The counter goes up to value (never down); waiters for points up to it wake. Points bound to later values stay.
void gsync_signal(GSync *s, uint64_t value);
// Back to 0 (binary syncs re-armed); pending bindings are dropped.
void gsync_reset(GSync *s);
// A call passes on up to 512 transfers before it returns, its own first; a chain that is longer goes on by itself on the module's
// thread, each program in turn. This is one turn: it does the next 512 and says whether some are left: for tests.
bool gsync_rest(void);
// "Submitted": a signal for this point is known to come (a bound fence, a CPU signal, a transfer). For waits with
// GSYNC_WAIT_SUBMITTED (Vulkan's wait-before-signal across processes).
uint64_t gsync_submitted(GSync *s);
void gsync_note_submitted(GSync *s, uint64_t value);

// When src reaches src_point, dst goes to dst_point (at once if it already has). kIOReturnNoResources: src has
// kGSyncTransfersMax of them pending already, or dst leads back to src (an object to itself included).
enum { kGSyncTransfersMax = 64 };
IOReturn gsync_transfer(GSync *dst, uint64_t dst_point, GSync *src, uint64_t src_point);

// Fences. A context counts what its producer has submitted (gsync_fence_next) and completed
// (gsync_fence_complete, from the driver's completion interrupt or worker). Points bound to a sequence number are
// signalled when it completes. A lost context (channel killed, device lost) signals every point bound to it, so that
// nobody waits for ever, and says it is lost: the next EXEC on it fails with kIOReturnNoDevice (as nouveau's fences
// signal with an error and EXEC returns -ENODEV).
GFenceCtx *gsync_fence_ctx_create(void);
void gsync_fence_ctx_destroy(GFenceCtx *c);         // pending bindings are dropped as lost
uint64_t gsync_fence_next(GFenceCtx *c);            // the next sequence number (1, 2, ...)
// true: more points were due than one call signals (64). Call it again, with the same seq, until it is false.
bool gsync_fence_complete(GFenceCtx *c, uint64_t seq);
uint64_t gsync_fence_completed(GFenceCtx *c);
bool gsync_fence_lost(GFenceCtx *c);                // true: as above, the rest with gsync_fence_complete
bool gsync_fence_is_lost(GFenceCtx *c);
bool gsync_bind(GSync *s, uint64_t point, GFenceCtx *c, uint64_t seq);  // false: no memory
// Waits for seq on c (BO_WAIT, CTX idle): kIOReturnSuccess, kIOReturnTimeout, kIOReturnAborted (lost, or interrupted)
IOReturn gsync_fence_wait(GFenceCtx *c, uint64_t seq, uint64_t timeout_ns);

// Waits.
enum { GSYNC_WAIT_ALL = 1, GSYNC_WAIT_SUBMITTED = 2 };
struct GSyncWaitPoint { GSync *s; uint64_t value; };
// timeout_ns relative, UINT64_MAX for ever. *first: the index of a reached point (any-mode). kIOReturnTimeout,
// kIOReturnAborted (thread interrupted: the task is being killed), kIOReturnNotAttached (closing).
IOReturn gsync_wait(const GSyncWaitPoint *p, uint32_t n, uint32_t flags, uint64_t timeout_ns, uint32_t *first,
                    volatile bool *closing);
// Wakes every waiter (a connection is closing; they re-check closing).
void gsync_kick(void);

// Tokens: 16 random bytes that name a sync object for another connection while it is alive (no reference held).
void gsync_export(GSync *s, uint8_t token[16]);
GSync *gsync_import(const uint8_t token[16]);       // referenced, or nullptr

#endif
