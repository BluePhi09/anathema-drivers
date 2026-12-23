// gpusync.cpp: timeline sync objects and fences (gpusync.h).
//
// One lock for the module and one wait channel: a signal wakes every sleeping waiter and each re-checks its own points.
// Signals are rare compared with GPU work (one per submission at most), so this costs little and has no lost-wakeup
// window: a waiter checks and sleeps under the same lock the signaller takes. If it ever shows up in a profile, waiters
// can get their own channels without changing the interface.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <libkern/OSAtomic.h>
#include "gpusync.h"
#include "../mk.h"

struct GXfer { GXfer *next; GSync *dst; uint64_t dstPoint, srcPoint; };
struct GBind { GBind *next; GSync *s; uint64_t point, seq; };

struct GSync {
    int32_t refs;
    uint64_t value;         // reached
    uint64_t submitted;     // highest point a signal is known to come for
    GXfer *xfers;           // points of other syncs waiting for this one
    GSync *nextExported;
    bool exported;
    uint8_t token[16];
    uint32_t nxfers;
    GSync *work;            // the list of a walk through transfers: signalLocked, unrefLocked, reaches
    bool onWork, seen;
    void (*freed)(void *);  // for whoever counts the memory
    void *freedArg;
};

struct GFenceCtx {
    uint64_t next, completed;
    bool lost;
    GBind *binds;           // ascending seq
};

static IOLock *gs;
static int gsEvent;
static GSync *exportedList;

bool gsync_init(void)
{
    if (!gs) gs = IOLockAlloc();
    return gs != nullptr;
}

static void wakeAll(void) { IOLockWakeup(gs, &gsEvent, false); }

// Transfers make chains of any length, which a program chooses: every walk through them uses a list, never the stack (16 KiB).
// Drops references, and the objects whose last one that was.
static void unrefLocked(GSync *s)
{
    if (--s->refs > 0) return;
    s->work = nullptr;
    for (GSync *dying = s; dying;) {
        s = dying;
        dying = s->work;
        if (s->exported) {
            for (GSync **pp = &exportedList; *pp; pp = &(*pp)->nextExported)
                if (*pp == s) { *pp = s->nextExported; break; }
        }
        while (GXfer *x = s->xfers) {
            s->xfers = x->next;
            if (--x->dst->refs <= 0) { x->dst->work = dying; dying = x->dst; }
            IOFree(x, sizeof(*x));
        }
        if (s->freed) s->freed(s->freedArg);
        IOFree(s, sizeof(*s));
    }
}

static bool raiseTo(GSync *s, uint64_t v)
{
    if (v <= s->value) return false;
    s->value = v;
    if (v > s->submitted) s->submitted = v;
    return true;
}

static void signalLocked(GSync *s, uint64_t v)
{
    if (!raiseTo(s, v)) return;
    s->refs++;                                          // the list holds a reference on each object in it
    s->work = nullptr; s->onWork = true;
    for (GSync *todo = s; todo;) {
        s = todo;
        todo = s->work;
        s->onWork = false;
        for (GXfer **pp = &s->xfers; *pp;) {
            GXfer *x = *pp;
            if (x->srcPoint > s->value) { pp = &x->next; continue; }
            *pp = x->next;
            s->nxfers--;
            if (raiseTo(x->dst, x->dstPoint) && !x->dst->onWork) { x->dst->work = todo; x->dst->onWork = true; todo = x->dst; }    // with the transfer's reference
            else unrefLocked(x->dst);
            IOFree(x, sizeof(*x));
        }
        unrefLocked(s);
    }
}

static void dropXfers(GSync *s)
{
    while (GXfer *x = s->xfers) {
        s->xfers = x->next;
        unrefLocked(x->dst);
        IOFree(x, sizeof(*x));
    }
    s->nxfers = 0;
}

// Does a signal on from reach to through transfers? A ring of them would keep its own objects alive for ever. More than
// kReachMax objects on the way count as yes.
static bool reaches(GSync *from, GSync *to)
{
    const uint32_t kReachMax = 1024;
    GSync *all = from, *last = from;
    uint32_t n = 1;
    bool yes = false;
    from->work = nullptr; from->seen = true;
    for (GSync *s = from; s && !yes; s = s->work) {
        if (s == to) yes = true;
        for (GXfer *x = s->xfers; x && !yes; x = x->next) {
            if (x->dst->seen) continue;
            if (n++ == kReachMax) { yes = true; break; }
            x->dst->seen = true; x->dst->work = nullptr;
            last->work = x->dst;
            last = x->dst;
        }
    }
    for (GSync *s = all; s; s = s->work) s->seen = false;
    return yes;
}

GSync *gsync_create(uint64_t initial, void (*freed)(void *), void *arg)
{
    GSync *s = (GSync *)IOMallocZero(sizeof(GSync));
    if (!s) return nullptr;
    s->refs = 1;
    s->value = s->submitted = initial;
    s->freed = freed; s->freedArg = arg;
    return s;
}

void gsync_ref(GSync *s) { IOLockLock(gs); s->refs++; IOLockUnlock(gs); }
void gsync_unref(GSync *s) { if (!s) return; IOLockLock(gs); unrefLocked(s); IOLockUnlock(gs); }

uint64_t gsync_value(GSync *s) { IOLockLock(gs); uint64_t v = s->value; IOLockUnlock(gs); return v; }
uint64_t gsync_submitted(GSync *s) { IOLockLock(gs); uint64_t v = s->submitted; IOLockUnlock(gs); return v; }

void gsync_note_submitted(GSync *s, uint64_t v)
{
    IOLockLock(gs);
    if (v > s->submitted) { s->submitted = v; wakeAll(); }
    IOLockUnlock(gs);
}

void gsync_signal(GSync *s, uint64_t v)
{
    IOLockLock(gs);
    signalLocked(s, v);
    wakeAll();
    IOLockUnlock(gs);
}

void gsync_reset(GSync *s)
{
    IOLockLock(gs);
    s->value = s->submitted = 0;
    dropXfers(s);
    IOLockUnlock(gs);
}

IOReturn gsync_transfer(GSync *dst, uint64_t dstPoint, GSync *src, uint64_t srcPoint)
{
    GXfer *x = (GXfer *)IOMallocZero(sizeof(GXfer));
    IOReturn rc = kIOReturnSuccess;
    IOLockLock(gs);
    if (src->value >= srcPoint) {
        signalLocked(dst, dstPoint);
    } else if (!x) {
        rc = kIOReturnNoMemory;
    } else if (src->nxfers >= kGSyncTransfersMax || reaches(dst, src)) {
        rc = kIOReturnNoResources;
    } else {
        src->nxfers++;
        x->dst = dst; x->dstPoint = dstPoint; x->srcPoint = srcPoint;
        dst->refs++;
        x->next = src->xfers;
        src->xfers = x;
        x = nullptr;
        if (src->submitted >= srcPoint && dstPoint > dst->submitted) dst->submitted = dstPoint;
    }
    wakeAll();
    IOLockUnlock(gs);
    if (x) IOFree(x, sizeof(*x));
    return rc;
}

GFenceCtx *gsync_fence_ctx_create(void) { return (GFenceCtx *)IOMallocZero(sizeof(GFenceCtx)); }

static void dropBinds(GFenceCtx *c)
{
    while (GBind *b = c->binds) {
        c->binds = b->next;
        unrefLocked(b->s);
        IOFree(b, sizeof(*b));
    }
}

void gsync_fence_ctx_destroy(GFenceCtx *c)
{
    if (!c) return;
    IOLockLock(gs);
    dropBinds(c);
    c->lost = true;
    wakeAll();
    IOLockUnlock(gs);
    IOFree(c, sizeof(*c));
}

uint64_t gsync_fence_next(GFenceCtx *c) { IOLockLock(gs); uint64_t v = ++c->next; IOLockUnlock(gs); return v; }
uint64_t gsync_fence_completed(GFenceCtx *c) { IOLockLock(gs); uint64_t v = c->completed; IOLockUnlock(gs); return v; }
bool gsync_fence_is_lost(GFenceCtx *c) { IOLockLock(gs); bool v = c->lost; IOLockUnlock(gs); return v; }

void gsync_fence_complete(GFenceCtx *c, uint64_t seq)
{
    IOLockLock(gs);
    if (seq > c->completed && !c->lost) {
        c->completed = seq;
        while (GBind *b = c->binds) {
            if (b->seq > seq) break;
            c->binds = b->next;
            signalLocked(b->s, b->point);
            unrefLocked(b->s);
            IOFree(b, sizeof(*b));
        }
        wakeAll();
    }
    IOLockUnlock(gs);
}

void gsync_fence_lost(GFenceCtx *c)
{
    IOLockLock(gs);
    c->lost = true;
    while (GBind *b = c->binds) {
        c->binds = b->next;
        signalLocked(b->s, b->point);
        unrefLocked(b->s);
        IOFree(b, sizeof(*b));
    }
    wakeAll();
    IOLockUnlock(gs);
}

bool gsync_bind(GSync *s, uint64_t point, GFenceCtx *c, uint64_t seq)
{
    GBind *b = (GBind *)IOMallocZero(sizeof(GBind));
    if (!b) return false;
    b->s = s; b->point = point; b->seq = seq;
    IOLockLock(gs);
    if (c->lost) {              // signalled at once, as gsync_fence_lost does with the points it held
        signalLocked(s, point);
        wakeAll();
        IOLockUnlock(gs);
        IOFree(b, sizeof(*b));
        return true;
    }
    if (seq <= c->completed) {
        signalLocked(s, point);
        wakeAll();              // a waiter on s must see it (was missing; found by AnathemaNouveau, their 7f1348e)
        IOLockUnlock(gs);
        IOFree(b, sizeof(*b));
        return true;
    }
    s->refs++;
    if (point > s->submitted) s->submitted = point;
    GBind **pp = &c->binds;
    while (*pp && (*pp)->seq <= seq) pp = &(*pp)->next;
    b->next = *pp;
    *pp = b;
    wakeAll();                  // WAIT_SUBMITTED waiters
    IOLockUnlock(gs);
    return true;
}

static int sleepUntil(uint64_t deadline)
{
    if (deadline == UINT64_MAX) return IOLockSleep(gs, &gsEvent, THREAD_ABORTSAFE);
    return IOLockSleepDeadline(gs, &gsEvent, deadline, THREAD_ABORTSAFE);
}

static uint64_t deadlineOf(uint64_t timeout_ns)
{
    uint64_t d;
    if (timeout_ns == UINT64_MAX) return UINT64_MAX;
    clock_interval_to_deadline((uint32_t)(timeout_ns / 1000 > 0xffffffffULL ? 0xffffffffULL : timeout_ns / 1000),
                               1000, &d);
    return d;
}

IOReturn gsync_fence_wait(GFenceCtx *c, uint64_t seq, uint64_t timeout_ns)
{
    uint64_t deadline = deadlineOf(timeout_ns);
    IOReturn rc = kIOReturnSuccess;
    IOLockLock(gs);
    while (c->completed < seq) {
        if (c->lost) { rc = kIOReturnAborted; break; }
        if (!timeout_ns) { rc = kIOReturnTimeout; break; }
        int w = sleepUntil(deadline);
        if (w == THREAD_TIMED_OUT) { rc = c->completed >= seq ? kIOReturnSuccess : kIOReturnTimeout; break; }
        if (w == THREAD_INTERRUPTED) { rc = kIOReturnAborted; break; }
    }
    IOLockUnlock(gs);
    return rc;
}

IOReturn gsync_wait(const GSyncWaitPoint *p, uint32_t n, uint32_t flags, uint64_t timeout_ns, uint32_t *first,
                    volatile bool *closing)
{
    uint64_t deadline = deadlineOf(timeout_ns);
    IOReturn rc;
    IOLockLock(gs);
    for (;;) {
        uint32_t reached = 0, firstHit = n;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t have = (flags & GSYNC_WAIT_SUBMITTED) ? p[i].s->submitted : p[i].s->value;
            if (have >= p[i].value) { reached++; if (firstHit == n) firstHit = i; }
        }
        if ((flags & GSYNC_WAIT_ALL) ? reached == n : reached > 0 || n == 0) {
            if (first) *first = firstHit == n ? 0 : firstHit;
            rc = kIOReturnSuccess;
            break;
        }
        if (closing && *closing) { rc = kIOReturnNotAttached; break; }
        if (!timeout_ns) { rc = kIOReturnTimeout; break; }
        int w = sleepUntil(deadline);
        if (w == THREAD_TIMED_OUT) deadline = 0, timeout_ns = 0;     // one last check, then the timeout
        else if (w == THREAD_INTERRUPTED) { rc = kIOReturnAborted; break; }
    }
    IOLockUnlock(gs);
    return rc;
}

void gsync_kick(void) { IOLockLock(gs); wakeAll(); IOLockUnlock(gs); }

void gsync_export(GSync *s, uint8_t token[16])
{
    IOLockLock(gs);
    if (!s->exported) {
        bool unique;
        do {    // 128 random bits; a repeat is never expected, but a token must name exactly one object
            mk_random(s->token, sizeof(s->token));
            unique = true;
            for (GSync *e = exportedList; e; e = e->nextExported)
                if (!memcmp(e->token, s->token, 16)) unique = false;
        } while (!unique);
        s->exported = true;
        s->nextExported = exportedList;
        exportedList = s;
    }
    memcpy(token, s->token, 16);
    IOLockUnlock(gs);
}

GSync *gsync_import(const uint8_t token[16])
{
    GSync *found = nullptr;
    IOLockLock(gs);
    for (GSync *e = exportedList; e; e = e->nextExported)
        if (!memcmp(e->token, token, 16)) { found = e; found->refs++; break; }
    IOLockUnlock(gs);
    return found;
}
