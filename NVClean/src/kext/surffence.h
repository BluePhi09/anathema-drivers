// surffence.h: the surface fence registry (docs/DESIGN.md 2.4, gpu-cleanroom spec 15 2.2-2.4). For each IOSurface ID,
// the GPU writes into it that may not have finished, as (sync object, point): set by the GPU user client when user
// space says "this submission writes surface X; it is done at (sync, point)" (SURFACE_WRITE_FENCE, proposed for
// AnathemaGPU 1.1: docs/proposal-surface-write-fence.md), read by the display pipe before it copies or flips a frame.
//
// Why it is needed: the accelerator family waits for each plane resource's last-write event before performTransaction,
// but only IOAccel channels arm those events. Our GPU work does not go through them, so without this a frame is shown
// whether its rendering has finished or not.
//
// Keys: the surface ID user space passes and the display pipe has (AnaScanoutFrame.sid, from the transaction's
// IOSurface). Surface IDs are recycled; a trace ID (non-zero when the caller could look the surface up) tells a new
// surface from an old one with the same ID, and a writer registered for another trace is dropped. Without a trace an
// old writer's point is normally reached long before the ID comes back, and is pruned then.
//
// Driver-neutral (gpusync only), like gpusync: NVClean and AnathemaVirtGPU-style drivers can take it as it is.
// In NVClean: from AnathemaNouveau's src/kext/surffence.h unchanged but for this line; SURFACE_WRITE_FENCE is in
// AnathemaGPU 1.1.
// SPDX-License-Identifier: MIT
#ifndef ANV_SURFFENCE_H
#define ANV_SURFFENCE_H
#include <stdint.h>
#include <IOKit/IOReturn.h>
#include "gpusync.h"

enum {
    kSfrMaxWriters = 4,         // writers kept per surface (distinct sync objects); a fifth replaces the oldest
    kSfrMaxEntries = 4096,      // surfaces in the registry, device-wide
    kSfrMaxPerOwner = 1024,     // writer slots one connection may hold
};
static const uint64_t kSfrMaxAgeNs = 5000000000ULL;     // a write fence older than this is forgotten
static const uint64_t kSfrPenaltyNs = 1000000000ULL;    // a writer that made a frame give up is not waited for so long

bool sfr_init(void);
uint64_t sfr_owner_new(void);               // an owner number for a new connection (never 0, never reused)

// The write into surface id is done when s reaches point (s is referenced while the registry keeps it). A later
// point on the same sync object replaces the earlier one. now: mk_now_ns(). kIOReturnNoResources: the registry or the
// owner's share of it is full of fences not yet reached.
IOReturn sfr_set(uint64_t owner, uint32_t id, uint64_t trace, GSync *s, uint64_t point, uint64_t now);
void sfr_clear(uint64_t owner, uint32_t id);    // the owner's write fences on id (it writes no more, or freed it)
void sfr_drop_surface(uint32_t id);             // every write fence on id (the surface is gone)
void sfr_drop_owner(uint64_t owner);            // the connection closed

// The writes to wait for before surface id is read (trace 0: any): referenced, give back with sfr_release. Points
// already reached are pruned on the way. false (n == 0): nothing to wait for.
struct SfrSnapshot {
    uint32_t n;
    GSync *s[kSfrMaxWriters];
    uint64_t point[kSfrMaxWriters];
    uint64_t owner[kSfrMaxWriters];
};
bool sfr_snapshot(uint32_t id, uint64_t trace, uint64_t now, SfrSnapshot *out);
// kIOReturnSuccess when every point is reached, kIOReturnTimeout after timeout_ns.
IOReturn sfr_wait(const SfrSnapshot *sn, uint64_t timeout_ns);
bool sfr_ready(const SfrSnapshot *sn);
// A frame gave up waiting: the owners of the points still not reached are not waited for until now + kSfrPenaltyNs
// (a writer that never signals costs the display one frame budget per second at most). Returns how many.
uint32_t sfr_penalize(const SfrSnapshot *sn, uint64_t now);
void sfr_release(SfrSnapshot *sn);

uint32_t sfr_entries(void);                     // surfaces with write fences (tests, logs)
uint32_t sfr_owner_writers(uint64_t owner);     // writer slots the owner holds (tests)
#endif
