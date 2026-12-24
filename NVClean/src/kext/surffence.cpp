// surffence.cpp: the surface fence registry (surffence.h).
// From AnathemaNouveau (destinal/anathema agent/nouveau, src/kext/surffence.cpp, MIT), kept identical so that fixes
// flow both ways. Changes: this comment and the include path of mk.h.
//
// One lock for the registry, taken briefly (no waits under it); the waits run on the referenced sync objects outside
// it. Lock order: the registry's, then gpusync's (gsync_value, gsync_ref and gsync_unref take it inside); gpusync never
// calls back here.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "surffence.h"
#include "../mk.h"

struct SfrWriter {
    GSync *s;
    uint64_t point, owner, at, order;
};
struct SfrEntry {
    SfrEntry *next;
    uint32_t id, n;
    uint64_t trace;
    SfrWriter w[kSfrMaxWriters];
};
struct SfrOwner {
    SfrOwner *next;
    uint64_t id, penaltyUntil;
    uint32_t writers;
};

enum { kBuckets = 64 };
static IOLock *gLock;
static SfrEntry *gBucket[kBuckets];
static SfrOwner *gOwners;
static uint32_t gEntries;
static uint64_t gNextOwner, gOrder;

bool sfr_init(void)
{
    if (!gLock) gLock = IOLockAlloc();
    return gLock != nullptr;
}

uint64_t sfr_owner_new(void)
{
    IOLockLock(gLock);
    uint64_t id = ++gNextOwner;
    IOLockUnlock(gLock);
    return id;
}

static SfrEntry **slotOf(uint32_t id) { return &gBucket[id % kBuckets]; }

static SfrOwner *ownerOf(uint64_t id, bool make)
{
    for (SfrOwner *o = gOwners; o; o = o->next)
        if (o->id == id) return o;
    if (!make) return nullptr;
    SfrOwner *o = (SfrOwner *)IOMallocZero(sizeof(SfrOwner));
    if (!o) return nullptr;
    o->id = id;
    o->next = gOwners;
    gOwners = o;
    return o;
}

// writer k of e goes (its reference too)
static void removeWriter(SfrEntry *e, uint32_t k)
{
    if (SfrOwner *o = ownerOf(e->w[k].owner, false))
        if (o->writers) o->writers--;
    gsync_unref(e->w[k].s);
    e->w[k] = e->w[--e->n];
    e->w[e->n] = SfrWriter();
}

static bool reached(const SfrWriter &w) { return gsync_value(w.s) >= w.point; }

// drops what nobody needs to wait for any more: reached points, and fences older than kSfrMaxAgeNs
static void prune(SfrEntry *e, uint64_t now)
{
    for (uint32_t k = 0; k < e->n;)
        if (reached(e->w[k]) || (now > e->w[k].at && now - e->w[k].at > kSfrMaxAgeNs)) removeWriter(e, k);
        else k++;
}

// e out of the table if it has no writer left; pp: the link that points at it
static bool unlinkIfEmpty(SfrEntry **pp)
{
    SfrEntry *e = *pp;
    if (e->n) return false;
    *pp = e->next;
    IOFree(e, sizeof(*e));
    gEntries--;
    return true;
}

static void pruneAll(uint64_t now)
{
    for (SfrEntry *&b : gBucket)
        for (SfrEntry **pp = &b; *pp;) {
            prune(*pp, now);
            if (!unlinkIfEmpty(pp)) pp = &(*pp)->next;
        }
}

IOReturn sfr_set(uint64_t owner, uint32_t id, uint64_t trace, GSync *s, uint64_t point, uint64_t now)
{
    if (!owner || !s || !point) return kIOReturnBadArgument;
    IOLockLock(gLock);
    SfrEntry **pp = slotOf(id);
    while (*pp && (*pp)->id != id) pp = &(*pp)->next;
    SfrEntry *e = *pp;
    if (e) {
        // the ID was given to a new surface: the old one's fences are not this one's
        if (trace && e->trace && e->trace != trace)
            while (e->n) removeWriter(e, 0);
        if (trace) e->trace = trace;
        prune(e, now);
    }
    // the same sync object already listed: a later point replaces it (a timeline that reached the later point has
    // reached the earlier one)
    for (uint32_t k = 0; e && k < e->n; k++) {
        SfrWriter &w = e->w[k];
        if (w.s != s) continue;
        if (point > w.point) w.point = point;
        if (w.owner != owner) {
            if (SfrOwner *o = ownerOf(w.owner, false)) if (o->writers) o->writers--;
            if (SfrOwner *o = ownerOf(owner, true)) o->writers++;
            w.owner = owner;
        }
        w.at = now;
        w.order = ++gOrder;
        IOLockUnlock(gLock);
        return kIOReturnSuccess;
    }
    if (gsync_value(s) >= point) {      // done already: nothing to wait for
        if (e) unlinkIfEmpty(pp);
        IOLockUnlock(gLock);
        return kIOReturnSuccess;
    }
    SfrOwner *o = ownerOf(owner, true);
    if (o && o->writers >= kSfrMaxPerOwner) pruneAll(now);
    if (!e && gEntries >= kSfrMaxEntries) pruneAll(now);
    // pruning may have freed e: look again
    pp = slotOf(id);
    while (*pp && (*pp)->id != id) pp = &(*pp)->next;
    e = *pp;
    IOReturn rc = kIOReturnSuccess;
    if (!o) rc = kIOReturnNoMemory;
    else if (o->writers >= kSfrMaxPerOwner || (!e && gEntries >= kSfrMaxEntries)) rc = kIOReturnNoResources;
    else if (!e) {
        e = (SfrEntry *)IOMallocZero(sizeof(SfrEntry));
        if (!e) rc = kIOReturnNoMemory;
        else {
            e->id = id;
            e->trace = trace;
            e->next = *slotOf(id);
            *slotOf(id) = e;
            gEntries++;
        }
    }
    if (!rc) {
        if (e->n == kSfrMaxWriters) {
            // a fifth writer: the oldest one is not waited for any more (user space should funnel the writes to one
            // surface through few timelines; docs/proposal-surface-write-fence.md)
            uint32_t oldest = 0;
            for (uint32_t k = 1; k < e->n; k++) if (e->w[k].order < e->w[oldest].order) oldest = k;
            removeWriter(e, oldest);
            static uint32_t logged;
            if (logged++ < 4) mk_log("surface %u: more than %d writers, the oldest is not waited for", id, kSfrMaxWriters);
        }
        gsync_ref(s);
        e->w[e->n++] = SfrWriter{ s, point, owner, now, ++gOrder };
        o->writers++;
    }
    IOLockUnlock(gLock);
    return rc;
}

void sfr_clear(uint64_t owner, uint32_t id)
{
    IOLockLock(gLock);
    SfrEntry **pp = slotOf(id);
    while (*pp && (*pp)->id != id) pp = &(*pp)->next;
    if (SfrEntry *e = *pp) {
        for (uint32_t k = 0; k < e->n;)
            if (e->w[k].owner == owner) removeWriter(e, k);
            else k++;
        unlinkIfEmpty(pp);
    }
    IOLockUnlock(gLock);
}

void sfr_drop_surface(uint32_t id)
{
    IOLockLock(gLock);
    SfrEntry **pp = slotOf(id);
    while (*pp && (*pp)->id != id) pp = &(*pp)->next;
    if (SfrEntry *e = *pp) {
        while (e->n) removeWriter(e, 0);
        unlinkIfEmpty(pp);
    }
    IOLockUnlock(gLock);
}

void sfr_drop_owner(uint64_t owner)
{
    if (!gLock) return;
    IOLockLock(gLock);
    for (SfrEntry *&b : gBucket)
        for (SfrEntry **pp = &b; *pp;) {
            SfrEntry *e = *pp;
            for (uint32_t k = 0; k < e->n;)
                if (e->w[k].owner == owner) removeWriter(e, k);
                else k++;
            if (!unlinkIfEmpty(pp)) pp = &(*pp)->next;
        }
    for (SfrOwner **op = &gOwners; *op; op = &(*op)->next)
        if ((*op)->id == owner) {
            SfrOwner *o = *op;
            *op = o->next;
            IOFree(o, sizeof(*o));
            break;
        }
    IOLockUnlock(gLock);
}

bool sfr_snapshot(uint32_t id, uint64_t trace, uint64_t now, SfrSnapshot *out)
{
    *out = SfrSnapshot();
    if (!gLock) return false;
    IOLockLock(gLock);
    SfrEntry **pp = slotOf(id);
    while (*pp && (*pp)->id != id) pp = &(*pp)->next;
    if (SfrEntry *e = *pp) {
        prune(e, now);
        if (!trace || !e->trace || e->trace == trace)
            for (uint32_t k = 0; k < e->n; k++) {
                const SfrWriter &w = e->w[k];
                SfrOwner *o = ownerOf(w.owner, false);
                if (o && o->penaltyUntil > now) continue;
                gsync_ref(w.s);
                out->s[out->n] = w.s;
                out->point[out->n] = w.point;
                out->owner[out->n] = w.owner;
                out->n++;
            }
        unlinkIfEmpty(pp);
    }
    IOLockUnlock(gLock);
    return out->n != 0;
}

IOReturn sfr_wait(const SfrSnapshot *sn, uint64_t timeout_ns)
{
    if (!sn || !sn->n) return kIOReturnSuccess;
    GSyncWaitPoint p[kSfrMaxWriters];
    for (uint32_t i = 0; i < sn->n; i++) p[i] = GSyncWaitPoint{ sn->s[i], sn->point[i] };
    IOReturn rc = gsync_wait(p, sn->n, GSYNC_WAIT_ALL, timeout_ns, nullptr, nullptr);
    return rc == kIOReturnSuccess ? rc : kIOReturnTimeout;
}

bool sfr_ready(const SfrSnapshot *sn) { return sfr_wait(sn, 0) == kIOReturnSuccess; }

uint32_t sfr_penalize(const SfrSnapshot *sn, uint64_t now)
{
    uint32_t n = 0;
    if (!sn || !sn->n) return 0;
    IOLockLock(gLock);
    for (uint32_t i = 0; i < sn->n; i++) {
        if (gsync_value(sn->s[i]) >= sn->point[i]) continue;
        if (SfrOwner *o = ownerOf(sn->owner[i], false)) {
            o->penaltyUntil = now + kSfrPenaltyNs;
            n++;
        }
    }
    IOLockUnlock(gLock);
    return n;
}

void sfr_release(SfrSnapshot *sn)
{
    if (!sn) return;
    for (uint32_t i = 0; i < sn->n; i++) gsync_unref(sn->s[i]);
    *sn = SfrSnapshot();
}

uint32_t sfr_entries(void)
{
    if (!gLock) return 0;
    IOLockLock(gLock);
    uint32_t n = gEntries;
    IOLockUnlock(gLock);
    return n;
}

uint32_t sfr_owner_writers(uint64_t owner)
{
    IOLockLock(gLock);
    SfrOwner *o = ownerOf(owner, false);
    uint32_t n = o ? o->writers : 0;
    IOLockUnlock(gLock);
    return n;
}
