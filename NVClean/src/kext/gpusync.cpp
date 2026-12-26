// gpusync.cpp: timeline sync objects and fences (gpusync.h).
//
// One lock for the module. A thread that waits hangs on the objects whose points it still needs, and is woken when one of them is
// reached, or when its connection closes: never for what others signal. (With one channel for all, a program with two thousand
// waiting threads and one that signals kept everybody from the lock: each of them looked through its 256 points each time.) There is
// no lost-wakeup window: a waiter checks, hangs itself up and sleeps under the lock that the signaller takes.
//
// What hangs on one signal is a program's choice and can be millions of transfers, while every EXEC, wait and finished job of
// every program needs the lock. So nobody keeps it for more than kStep of them: a call does its own first, and what is left
// over then is done piece by piece on a thread of this module (laterThread), the programs in turn, with room for others between two pieces.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <libkern/OSAtomic.h>
#include "gpusync.h"
#include "../mk.h"

struct GXfer { GXfer *next; GSync *dst; uint64_t dstPoint, srcPoint; };
struct GBind { GBind *next; GSync *s; uint64_t point, seq; };

struct GSyncWaiter {        // a thread asleep, on its stack
    GSyncWaiter *next, **at;
    volatile bool *closing;
    bool submitted, woken;  // GSYNC_WAIT_SUBMITTED; it has been woken: once is enough
};

struct GSync {
    int32_t refs;
    uint64_t value;         // reached
    uint64_t submitted;     // highest point a signal is known to come for
    GXfer *xfers;           // points of other syncs waiting for this one
    GSyncWaitPoint *waiting;    // points of this one that threads sleep for
    GSync *nextExported, **atExported;      // its list, and what points to it there
    bool exported;
    bool foreign;           // a transfer from another program's object leads here
    uint8_t token[16];
    uint32_t nxfers;
    GSync *work;            // the list it is on: signals to pass on (onWork), or objects to free
    GSync *look;            // reaches' list
    bool onWork, seen;
    void (*freed)(void *);  // for whoever counts the memory
    void *freedArg;
};

struct GFenceCtx {
    uint64_t next, completed;
    bool lost;
    GBind *binds, *last;    // ascending seq
    uint32_t pending;       // how many
};
enum { kStep = 512, kStepFew = 64 };     // few: on the completion thread, for each channel

static IOLock *gs;
static GSyncWaiter *waiters;
#ifndef GSYNC_FOREIGN_NS        // tests: shorter
#define GSYNC_FOREIGN_NS 1000000000ull, 10000000000ull
#endif
static const uint64_t kForeign[2] = { GSYNC_FOREIGN_NS };       // gsync_wait_work
// Exported objects by token. The list depends on a secret too: else a program could keep only those of its tokens that share a list,
// and make everybody's lookup long.
static const uint32_t kExportedLists = 4096;
static GSync *exportedLists[kExportedLists];
static uint64_t tokenSecret[2];

// Signals to pass on and objects to free. A call puts its own into now and does up to kStep of them before it lets the lock go. What
// is left then goes behind what the same program (GSync::freedArg) already has in rests, and the thread gives each program a turn of
// kStep: whatever one leaves over, the others' chains come to their end.
struct GRest { void *who; GSync *sig, *sigEnd, *dead, *deadEnd; };
static GRest now;
static const uint32_t kRests = 256;            // more programs than have connections at once share
static GRest rests[kRests];
static uint32_t restsUsed, restsTurn;
static int laterEvent;
static void laterThread(void *);

bool gsync_init(void)
{
    static bool runs;
    if (!gs) {
        mk_random(tokenSecret, sizeof(tokenSecret));
        gs = IOLockAlloc();
    }
    if (gs && !runs) runs = mk_thread_start(laterThread, nullptr) == 0;
    return runs;
}

// value or submitted has gone up: wakes those that sleep for a point which is reached now. all: whatever they sleep for
static void tell(GSync *s, bool all = false)
{
    for (GSyncWaitPoint *p = s->waiting; p; p = p->next) {
        if (p->w->woken || (!all && (p->w->submitted ? s->submitted : s->value) < p->value)) continue;
        p->w->woken = true;
        IOLockWakeup(gs, p->w, true);
    }
}


static GSync **listOf(const uint8_t token[16])
{
    uint64_t t[2];
    memcpy(t, token, sizeof(t));
    t[0] = (t[0] ^ tokenSecret[0]) * (tokenSecret[1] | 1);
    t[0] = (t[0] ^ t[0] >> 32 ^ t[1]) * 0x9e3779b97f4a7c15ull;
    return &exportedLists[t[0] >> 52];
}

// Transfers make chains of any length, which a program chooses: every walk through them uses a list, never the stack (16 KiB).
// An object nobody refers to any more: no token finds it, and it waits for freeSome.
static void dying(GSync *s)
{
    if (s->exported) {
        *s->atExported = s->nextExported;
        if (s->nextExported) s->nextExported->atExported = s->atExported;
        s->exported = false;
    }
    if (!(s->work = now.dead)) now.deadEnd = s;
    now.dead = s;
}
static void unrefLocked(GSync *s) { if (--s->refs <= 0) dying(s); }

// Frees what is dying, *left steps of it at most
static void freeSome(uint32_t *left)
{
    while (GSync *s = now.dead) {
        for (GXfer *x; (x = s->xfers); (*left)--) {
            if (!*left) return;         // s stays first in the list
            s->xfers = x->next;
            if (--x->dst->refs <= 0) {  // behind s: the list's head is the one that is being taken apart
                if (!(now.dead = s->work)) now.deadEnd = nullptr;
                dying(x->dst);
                s->work = now.dead;
                now.dead = s;
            }
            IOFree(x, sizeof(*x));
        }
        if (!*left) return;
        --*left;
        if (!(now.dead = s->work)) now.deadEnd = nullptr;
        if (s->freed) s->freed(s->freedArg);
        IOFree(s, sizeof(*s));
    }
}

static bool raiseTo(GSync *s, uint64_t v)
{
    if (v <= s->value) return false;
    s->value = v;
    if (v > s->submitted) s->submitted = v;
    tell(s);
    return true;
}

// The value is there at once; what it sets off is for passOn. The list holds a reference on each object in it.
static void signalLocked(GSync *s, uint64_t v)
{
    if (!raiseTo(s, v) || !s->xfers || s->onWork) return;
    s->refs++;
    s->onWork = true;
    if (!(s->work = now.sig)) now.sigEnd = s;
    now.sig = s;
}
static void passOn(uint32_t *left)
{
    while (GSync *s = now.sig) {
        GXfer **pp = &s->xfers;
        for (GXfer *x; (x = *pp); (*left)--) {
            if (!*left) return;         // s stays first; those it has passed on are gone from its list
            if (x->srcPoint > s->value) { pp = &x->next; continue; }
            *pp = x->next;
            s->nxfers--;
            GSync *d = x->dst;          // with the transfer's reference
            if (raiseTo(d, x->dstPoint) && !d->onWork && d->xfers) {
                if (!(d->work = s->work)) now.sigEnd = d;
                s->work = d;
                d->onWork = true;
            } else unrefLocked(d);
            IOFree(x, sizeof(*x));
        }
        if (!(now.sig = s->work)) now.sigEnd = nullptr;
        s->onWork = false;
        unrefLocked(s);
    }
}

static bool any(const GRest *r) { return r->sig || r->dead; }
static void append(GSync **first, GSync **last, GSync *f, GSync *l)
{
    if (!f) return;
    if (*first) (*last)->work = f; else *first = f;
    *last = l;
}
static void putAside(void)
{
    void *who = (now.sig ? now.sig : now.dead)->freedArg;
    GRest *to = nullptr;
    for (GRest &r : rests)
        if (any(&r) ? r.who == who : !to) { to = &r; if (any(&r)) break; }
    if (!to) to = &rests[(uintptr_t)who / 64 % kRests];
    if (!any(to)) { to->who = who; restsUsed++; }
    append(&to->sig, &to->sigEnd, now.sig, now.sigEnd);
    append(&to->dead, &to->deadEnd, now.dead, now.deadEnd);
    now = GRest();
    IOLockWakeup(gs, &laterEvent, false);
}

// Ends a call that signalled or dropped something, and lets the lock go
static void finish(uint32_t left = kStep)
{
    passOn(&left);
    freeSome(&left);
    if (any(&now)) putAside();
    IOLockUnlock(gs);
}

// The next program's turn. True: something is left.
bool gsync_rest(void)
{
    IOLockLock(gs);
    if (restsUsed) {
        while (!any(&rests[restsTurn % kRests])) restsTurn++;
        GRest *r = &rests[restsTurn++ % kRests];
        now = *r;
        *r = GRest();
        restsUsed--;
    }
    finish();
    IOLockLock(gs);
    const bool more = restsUsed != 0;
    IOLockUnlock(gs);
    return more;
}
static void laterThread(void *)
{
    for (;;) {
        if (gsync_rest()) { IOSleep(1); continue; }     // else it would have the lock again before those who wait for it
        IOLockLock(gs);
        while (!restsUsed) IOLockSleep(gs, &laterEvent, THREAD_UNINT);
        IOLockUnlock(gs);
    }
}

static void dropXfers(GSync *s)
{
    while (GXfer *x = s->xfers) {       // kGSyncTransfersMax at most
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
    from->look = nullptr; from->seen = true;
    for (GSync *s = from; s && !yes; s = s->look) {
        if (s == to) yes = true;
        for (GXfer *x = s->xfers; x && !yes; x = x->next) {
            if (x->dst->seen) continue;
            if (n++ == kReachMax) { yes = true; break; }
            x->dst->seen = true; x->dst->look = nullptr;
            last->look = x->dst;
            last = x->dst;
        }
    }
    for (GSync *s = all; s; s = s->look) s->seen = false;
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
void gsync_unref(GSync *s) { if (!s) return; IOLockLock(gs); unrefLocked(s); finish(); }

uint64_t gsync_value(GSync *s) { IOLockLock(gs); uint64_t v = s->value; IOLockUnlock(gs); return v; }
uint64_t gsync_submitted(GSync *s) { IOLockLock(gs); uint64_t v = s->submitted; IOLockUnlock(gs); return v; }

void gsync_note_submitted(GSync *s, uint64_t v)
{
    IOLockLock(gs);
    if (v > s->submitted) { s->submitted = v; tell(s); }
    IOLockUnlock(gs);
}

void gsync_signal(GSync *s, uint64_t v)
{
    IOLockLock(gs);
    signalLocked(s, v);
    finish();
}

void gsync_reset(GSync *s)
{
    IOLockLock(gs);
    if (s->onWork) for (GXfer *x = s->xfers; x; x = x->next) if (x->srcPoint <= s->value) signalLocked(x->dst, x->dstPoint);    // reached before, not yet passed on
    s->value = s->submitted = 0;
    dropXfers(s);
    finish();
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
        if (!dst->foreign && (src->foreign || src->freedArg != dst->freedArg)) { dst->foreign = true; tell(dst, true); }       // gsync_wait_work: from now on not for ever
        x->dst = dst; x->dstPoint = dstPoint; x->srcPoint = srcPoint;
        dst->refs++;
        x->next = src->xfers;
        src->xfers = x;
        x = nullptr;
        if (src->submitted >= srcPoint && dstPoint > dst->submitted) { dst->submitted = dstPoint; tell(dst); }
    }
    finish();
    if (x) IOFree(x, sizeof(*x));
    return rc;
}

GFenceCtx *gsync_fence_ctx_create(void) { return (GFenceCtx *)IOMallocZero(sizeof(GFenceCtx)); }

// The points whose work is finished (all of them once the context is lost), so many at most; with all, the others go too, unsignalled.
// True: there are more.
static bool drain(GFenceCtx *c, uint32_t most, bool all)
{
    for (uint32_t i = 0; GBind *b = c->binds; i++) {
        const bool due = c->lost || b->seq <= c->completed;
        if (!due && !all) return false;
        if (i == most) return true;
        c->binds = b->next;
        c->pending--;
        if (!c->binds) c->last = nullptr;
        if (due) signalLocked(b->s, b->point);
        unrefLocked(b->s);
        IOFree(b, sizeof(*b));
    }
    return false;
}

void gsync_fence_ctx_destroy(GFenceCtx *c)
{
    if (!c) return;
    for (bool more = true; more;) {     // nobody else has c any more
        IOLockLock(gs);
        more = drain(c, kStep, true);
        finish();
    }
    IOFree(c, sizeof(*c));
}

uint64_t gsync_fence_next(GFenceCtx *c) { IOLockLock(gs); uint64_t v = ++c->next; IOLockUnlock(gs); return v; }
uint64_t gsync_fence_completed(GFenceCtx *c) { IOLockLock(gs); uint64_t v = c->completed; IOLockUnlock(gs); return v; }
bool gsync_fence_is_lost(GFenceCtx *c) { IOLockLock(gs); bool v = c->lost; IOLockUnlock(gs); return v; }
uint32_t gsync_fence_pending(GFenceCtx *c) { IOLockLock(gs); uint32_t v = c->pending; IOLockUnlock(gs); return v; }

bool gsync_fence_complete(GFenceCtx *c, uint64_t seq)
{
    IOLockLock(gs);
    if (seq > c->completed && !c->lost) { c->completed = seq; IOLockWakeup(gs, c, false); }     // gsync_fence_wait
    else if (!c->binds || !(c->lost || c->binds->seq <= c->completed)) { IOLockUnlock(gs); return false; }      // nothing new
    const bool more = drain(c, kStepFew, false);
    finish(kStepFew);
    return more;
}

bool gsync_fence_lost(GFenceCtx *c)
{
    IOLockLock(gs);
    c->lost = true;
    IOLockWakeup(gs, c, false);
    const bool more = drain(c, kStepFew, false);
    finish(kStepFew);
    return more;
}

bool gsync_bind(GSync *s, uint64_t point, GFenceCtx *c, uint64_t seq)
{
    GBind *b = (GBind *)IOMallocZero(sizeof(GBind));
    if (!b) return false;
    b->s = s; b->point = point; b->seq = seq;
    IOLockLock(gs);
    if (c->lost) {              // signalled at once, as gsync_fence_lost does with the points it held
        signalLocked(s, point);
        finish();
        IOFree(b, sizeof(*b));
        return true;
    }
    if (seq <= c->completed) {
        signalLocked(s, point);
        finish();
        IOFree(b, sizeof(*b));
        return true;
    }
    s->refs++;
    c->pending++;
    if (point > s->submitted) { s->submitted = point; tell(s); }     // GSYNC_WAIT_SUBMITTED
    if (c->last && c->last->seq <= seq) { c->last->next = b; c->last = b; }     // as good as always: there can be a million before it
    else {                      // two threads' EXECs crossed on their way here
        GBind **pp = &c->binds;
        while (*pp && (*pp)->seq <= seq) pp = &(*pp)->next;
        b->next = *pp;
        *pp = b;
        if (!b->next) c->last = b;
    }
    IOLockUnlock(gs);
    return true;
}

static int sleepUntil(void *event, uint64_t deadline)
{
    if (deadline == UINT64_MAX) return IOLockSleep(gs, event, THREAD_ABORTSAFE);
    return IOLockSleepDeadline(gs, event, deadline, THREAD_ABORTSAFE);
}

// Sleeps until one of the points that aren't reached yet is, closing is told to gsync_kick, or the time is over. The caller holds a reference on each object
static int sleepFor(GSyncWaitPoint *p, uint32_t n, bool submitted, volatile bool *closing, uint64_t deadline)
{
    GSyncWaiter w = { waiters, &waiters, closing, submitted, false };
    if (w.next) w.next->at = &w.next;
    waiters = &w;
    for (uint32_t i = 0; i < n; i++) {
        GSync *s = p[i].s;
        p[i].at = nullptr;
        if ((submitted ? s->submitted : s->value) >= p[i].value) continue;
        p[i].w = &w;
        p[i].next = s->waiting;
        p[i].at = &s->waiting;
        if (p[i].next) p[i].next->at = &p[i].next;
        s->waiting = &p[i];
    }
    const int rc = sleepUntil(&w, deadline);
    for (uint32_t i = 0; i < n; i++) if (p[i].at) {
        *p[i].at = p[i].next;
        if (p[i].next) p[i].next->at = p[i].at;
    }
    *w.at = w.next;
    if (w.next) w.next->at = w.at;
    return rc;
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
        int w = sleepUntil(c, deadline);
        if (w == THREAD_TIMED_OUT) { rc = c->completed >= seq ? kIOReturnSuccess : kIOReturnTimeout; break; }
        if (w == THREAD_INTERRUPTED) { rc = kIOReturnAborted; break; }
    }
    IOLockUnlock(gs);
    return rc;
}

IOReturn gsync_wait(GSyncWaitPoint *p, uint32_t n, uint32_t flags, uint64_t timeout_ns, uint32_t *first,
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
        int w = sleepFor(p, n, flags & GSYNC_WAIT_SUBMITTED, closing, deadline);
        if (w == THREAD_TIMED_OUT) deadline = 0, timeout_ns = 0;     // one last check, then the timeout
        else if (w == THREAD_INTERRUPTED) { rc = kIOReturnAborted; break; }
    }
    IOLockUnlock(gs);
    return rc;
}

IOReturn gsync_wait_work(GSyncWaitPoint *p, uint32_t n, const void *mine, volatile bool *closing)
{
    const uint64_t until[2] = { deadlineOf(kForeign[0]), deadlineOf(kForeign[1]) };
    uint32_t late = 0;          // how many of the two have passed
    IOReturn rc = kIOReturnSuccess;
    IOLockLock(gs);
    for (;;) {
        bool own = false, foreign = false;
        for (uint32_t i = 0; i < n; i++) {
            GSync *s = p[i].s;
            if (s->value >= p[i].value) continue;
            if (!s->foreign && s->freedArg == mine) own = true;
            else if (!late || (late == 1 && s->submitted >= p[i].value)) foreign = true;
        }
        if (!own && !foreign) break;
        if (closing && *closing) { rc = kIOReturnNotAttached; break; }
        int w = sleepFor(p, n, false, closing, foreign ? until[late] : UINT64_MAX);
        if (w == THREAD_TIMED_OUT) late++;
        else if (w == THREAD_INTERRUPTED) { rc = kIOReturnAborted; break; }
    }
    IOLockUnlock(gs);
    return rc;
}

void gsync_kick(volatile bool *closing)
{
    IOLockLock(gs);
    for (GSyncWaiter *w = waiters; w; w = w->next)
        if (w->closing == closing && !w->woken) { w->woken = true; IOLockWakeup(gs, w, true); }
    IOLockUnlock(gs);
}

void gsync_export(GSync *s, uint8_t token[16])
{
    IOLockLock(gs);
    if (!s->exported) {
        bool unique;
        do {    // 128 random bits; a repeat is never expected, but a token must name exactly one object
            mk_random(s->token, sizeof(s->token));
            unique = true;
            for (GSync *e = *listOf(s->token); e; e = e->nextExported)
                if (!memcmp(e->token, s->token, 16)) unique = false;
        } while (!unique);
        s->exported = true;
        s->atExported = listOf(s->token);
        s->nextExported = *s->atExported;
        if (s->nextExported) s->nextExported->atExported = &s->nextExported;
        *s->atExported = s;
    }
    memcpy(token, s->token, 16);
    IOLockUnlock(gs);
}

GSync *gsync_import(const uint8_t token[16])
{
    GSync *found = nullptr;
    IOLockLock(gs);
    for (GSync *e = *listOf(token); e; e = e->nextExported)
        if (!memcmp(e->token, token, 16)) { found = e; found->refs++; break; }
    IOLockUnlock(gs);
    return found;
}
