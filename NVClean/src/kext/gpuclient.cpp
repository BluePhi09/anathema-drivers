// gpuclient.cpp: the GPU user client (AnathemaGPU.h, docs/GPU-INTERFACE.md) on NVCleanGPU.
//
// One connection = one device context: its own RM client and VA space (src/nvos/accel.c), its own handles for buffer
// objects, channels and sync objects. This file checks arguments, keeps the handle tables and the lifetime rules,
// owns the sync objects (gpusync.cpp) and the CPU mappings; the RM work is behind accel.h.
//
// Locks: one per connection (tables), none device-wide on the submit path. Waits never hold a connection's lock.
// Order: a channel's lock, the connection's, scanpipe.cpp's pipeLock, the card copy's (cardcopy.cpp), pollLock, then gpusync.cpp's and
// gpulimit.cpp's. The card copy asks who is on the card with its own lock held (nvc_card_busy): so nothing under pollLock may call
// into scanpipe.cpp or cardcopy.cpp.
// A connection's lock may be held for as long as its program's work runs (VM_BIND waits for it). So nobody waits for one while
// holding a lock that other programs need, and clientsLock, which every open and close takes, is never held while taking another.
//
// Handles: IOKit runs a program's calls side by side, so any object can lose its handle in the middle of another call that uses
// it. What a call keeps after it lets go of the connection's lock it holds: sync objects by reference, channels by Chan::users,
// buffers' pages by the descriptor's reference. Everything else about them is done under that lock.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/errno.h>
#include <libkern/libkern.h>
#include <sys/systm.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#ifdef AGPU_USER_MEMORY
#include <mach/vm_region.h>
#endif
#include "kext.h"
#include "gpusync.h"
#include "losttime.h"
#include "strikes.h"
#include "longturns.h"
#include "gpulimit.h"
#include "surffence.h"
#include "scantwin.h"
#include "accelstate.h"
#include "../accel.h"
#ifndef AGPU_THIS_DRIVER            // AnathemaHSW builds this file too
#define AGPU_THIS_DRIVER AGPU_DRIVER_NVCLEAN
#endif


static_assert(sizeof(IOUserClient) == 0xd8, "IOUserClient size differs from the 27.3 KDK");

static const uint64_t kSurfaceFenceBudgetNs = 50000000ULL;   // the display's wait per frame (AnathemaNouveau's)
static const uint32_t kSyncMax = 256, kPushMax = 512, kBindOpsMax = 4096, kHandlesMax = 1u << 20,
                      kPendingMax = 4096;       // a channel's points that wait for its work, about: 32 bytes of kernel memory each

// What one object costs the kernel besides its pages, RM's own objects for it included: an estimate that errs upwards. It is what
// keeps small objects from being free of charge.
// Whether a program may say that its work writes a surface: nobody checks yet that it has that surface. A driver whose display waits for nothing leaves it out
#ifdef AGPU_NO_SURFACE_FENCES
static const uint64_t kSurfaceFences = 0;
#else
static const uint64_t kSurfaceFences = AGPU_FEATURE_SURFACE_WRITE_FENCE;
#endif
static const uint64_t kObjectCost = 4096;

struct Cost { uint64_t system, video; };
static bool takeCost(GAccount *a, Cost c)
{
    if (!glimit_take(a, GL_SYSTEM, c.system)) return false;
    if (glimit_take(a, GL_VIDEO, c.video)) return true;
    glimit_give(a, GL_SYSTEM, c.system);
    return false;
}
static void giveCost(GAccount *a, Cost c) { glimit_give(a, GL_SYSTEM, c.system); glimit_give(a, GL_VIDEO, c.video); }
// A range of addresses. RM reserves its page tables in video memory when the range is made (gvaspaceAlloc): for every 2 MiB of it
// 4 KiB of small pages' entries and 256 bytes of big pages', and up to three levels above. A sparse range has none for its middle.
static Cost rangeCost(uint64_t va, uint64_t size, bool sparse)
{
    uint64_t n = ((va + size - 1) >> 21) - (va >> 21) + 1;
    if (sparse && n > 2) n = 2;
    return { kObjectCost, n * 8192 + 3 * 4096 };
}

static bool clientLog(void) { static int on = -1; if (on < 0) on = mk_boot_arg("nvc_clientlog", 0) != 0; return on; }
// nvc_worklog=S: every S seconds, for each channel with news, whose it is and how much of its work the card has finished.
// The number is the one the card itself writes at the end of each EXEC, so it tells who draws: a desktop drawn by the
// processor leaves WindowServer's channels at 0.
static uint32_t workLog(void) { static int s = -1; if (s < 0) s = (int)(mk_boot_arg("nvc_worklog", 0) & 0xfff); return (uint32_t)s; }
static IOReturn toIOReturn(int e)
{
    switch (e) {
    case AGPU_OK: return kIOReturnSuccess;
    case AGPU_EINVAL: return kIOReturnBadArgument;
    case AGPU_ENOMEM: return kIOReturnNoMemory;
    case AGPU_ENOSPC: return kIOReturnNoResources;
    case AGPU_ENODEV: return kIOReturnNoDevice;
    case AGPU_ENOSYS: return kIOReturnUnsupported;
    case AGPU_EBUSY: return kIOReturnBusy;
    case AGPU_ENOTREADY: return kIOReturnNotReady;
    default: return kIOReturnIOError;
    }
}

// ---- channel completion: one thread for the whole device ----------------------------------------------------------
// Each EXEC ends with a semaphore release and a non-stall interrupt the kernel appends (accel.c). RM's non-stall event
// wakes this thread (nvc_accel_set_notify); it reads the released values and the channels' error notifiers. While
// work is out it also wakes every 2 ms on its own, which bounds a wakeup lost between its check and its sleep (the
// event comes from the interrupt thread, which may not take this lock) and covers a GPU that never interrupts.
class NVCleanGPUClient;
struct Bo;
struct Chan {
    uint32_t users;             // EXEC calls that hold it (the connection's lock)
    volatile bool gone;         // CHANNEL_FREE took its handle: the last EXEC that holds it frees it
    nvc_accel_chan *nv;
    GFenceCtx *fence;
    uint64_t submitted;     // last completion value pushed
    IOLock *lock;           // pushes are in order per channel
    Chan *nextLive;         // the poller's list
    bool lost, dumped;      // dumped: nvc_accel_chan_dump ran, once a channel
    uint64_t told;          // nvc_worklog: the finished value last logged
    uint32_t id;            // and whose channel this is
    int pid;
    uint32_t uid;
    Program program;
    char name[32];
    // nvc_worklog: where the time goes, since the last line; pollLock. busyFrom: work is out since then (0: none is)
    uint64_t busyFrom, busyNs, toldAt, heldNs;
    // a job that keeps the card (chanYield); pollLock, but yields: its thread's
    NVCleanGPUClient *client;
    uint64_t jobDone, jobSince; // the finished value last seen, and since when
    uint64_t yieldNext;         // not looked at before then; ~0: never (again)
    bool yielding;              // a thread is at it: pollRemove waits for it
    Bo *yields;                 // the memory the card saves its state in, freed after the channel
    uint64_t early;             // so much of it from the start (earlyLocked); 0: only once a job keeps the card
    // a job that keeps WindowServer waiting (shareThread); pollLock
    bool blocks, off, paid;     // it is one of those that take turns; it is off the runlist; its first time is in the account
    uint64_t owes;              // ns: WindowServer waited so long for the job it is at, whose end isn't seen yet
    uint64_t paidJob;           // the last job that is in the account, counted from 1: one job, one charge, whoever sees its end first
    bool sharing;               // the thread is at it: pollRemove waits for it
    bool leaving;               // chanDestroy waits for its last job: neither buffers nor turns any more, but still asked who is on the card
    uint64_t turnAt;            // when it was last let on
};

static IOLock *pollLock;
static Chan *liveChans;
static volatile int serverLostPid;
int nvc_server_lost(void) { return serverLostPid; }
static uint64_t serverJobs;     // accelJobsPack; written by the poller alone, read without the lock
uint64_t nvc_server_jobs(void) { return __atomic_load_n(&serverJobs, __ATOMIC_RELAXED); }
static uint64_t cardAt;         // pollLock: when the card last finished a job of anyone
void yieldThread(void *);
static IOLock *leftLock;
static uint32_t leftCount;
static Bo *leftBos, *leftEnd;   // freed, but a program still has their pages mapped (boFree)
static void reapThread(void *);
static bool pollRunning;
static int pollEvent;
static uint32_t chanIds;
static const uint32_t kWindowServer = 88;
static LostTime lostTime;       // pollLock, as limitNow
static uint32_t limitNow;       // ms, what the card has; 0: the usual one, set by accel.c
static Strikes strikes;         // pollLock
static volatile bool anyOut;    // some program is out: only then EXEC looks

// a channel that the card ended because its job kept others off: its user pays (pollLock)
static void chargeLocked(Chan *c, uint64_t ns)
{
    if (c->uid == kWindowServer || !ns) return;
    lostTime.add(c->uid, ns, mk_now_ns());
    const Strikes::Verdict v = strikes.add(c->program, mk_now_ns());
    if (v != Strikes::kGoesOn) anyOut = true;
    mk_log("work: %s[%d] of user %u kept the card from others for %llu ms%s", c->name, c->pid, c->uid, (unsigned long long)(ns / 1000000),
           v == Strikes::kProgramOut ? ": too often, this program gets no more work onto the card until the next start"
           : v == Strikes::kProcessOut ? ": the third time, this process gets no more work onto the card" : "");
}
static bool programOut(const Program &p)
{
    if (!anyOut) return false;
    IOLockLock(pollLock);
    const bool out = strikes.out(p);
    IOLockUnlock(pollLock);
    return out;
}
static uint64_t limitNs(void);
// The card ended c's job at its limit: one job, one charge, also if chanDestroy was first. A job after one that is paid for costs again.
static void chargeEndedLocked(Chan *c, uint64_t done)
{
    c->paid = true;
    if (c->paidJob == done + 1) return;
    c->paidJob = done + 1;
    chargeLocked(c, limitNs());
}

// ---- jobs that can't be interrupted (NVC_RULE_SHARE) ------------------------------------------------------------------
// One large draw can't be left, buffers or not. A program that queues draws of 900 ms stays under the time limit and leaves
// WindowServer one job a second. So whose job made WindowServer wait takes turns with all others like it: after a job that kept it
// waiting for H, they all stay off the runlist for H, from 100 ms on for three times H, and for ten times H once such jobs come again
// and again (LongTurns). One of them is on at a time, and leaves the group after half a second without a wait. Nothing is lost, and
// while WindowServer has no work nobody waits.
static const uint64_t kMsec = 1000000ull;
static uint64_t wsBusyAt;       // when WindowServer last had work out
static uint64_t holdFrom;       // it waits since then, and the card has finished nobody's job since; 0: it doesn't
static Chan *holder;            // the channel seen on the card meanwhile,
static uint32_t holderSeen;     // so many times in a row,
static uint64_t holderFrom;     // and since when: what came before is not its doing
static bool looked;            // one round of questions is through
static uint64_t killedAt;       // when a channel was last ended with its job on the card, by RM or with its program,
static uint32_t killing;        // and so many are just being ended
static bool holdSure;           // it is that one: no more questions
static bool holdBlind;          // this card doesn't show who is on it
static uint64_t offUntil;       // the group is off until then
static LongTurns longTurns;
static SlowPrograms slowPrograms;
static Chan *onTurn;            // the one of it that is on
static bool shareRunning;
static int shareEvent;

static bool workOut(const Chan *c) { return !c->lost && c->busyFrom && c->jobDone < c->submitted; }
void nvc_card_busy(char *out, size_t n)
{
    size_t at = 0;
    uint32_t more = 0;
    *out = 0;
    if (!pollLock || !n) return;
    IOLockLock(pollLock);
    const uint64_t now = mk_now_ns();
    for (int round = 0; round < 2; round++)
        for (const Chan *c = liveChans; c; c = c->nextLive) {
            if ((c == holder) != !round || !workOut(c)) continue;
            if (at + 40 > n) { more++; continue; }
            at += snprintf(out + at, n - at, "%s%s[%d] %llu ms", at ? ", " : "", c->name, c->pid, (unsigned long long)((now - c->busyFrom) / 1000000));
            if (at >= n) at = n - 1;
        }
    IOLockUnlock(pollLock);
    if (more && at + 12 < n) snprintf(out + at, n - at, ", %u more", more);
    if (!at) strlcpy(out, "nobody", n);
}
static void blocksLocked(Chan *c)
{
    if (!c->blocks) mk_log("work: %s[%d] of user %u keeps WindowServer waiting: takes turns from now on", c->name, c->pid, c->uid);
    c->blocks = true;
    if (onTurn == c) onTurn = nullptr;
}
// the programs that take turns and have work, c's among them
static uint32_t takeTurns(const Chan *c)
{
    uint32_t n = 1;
    for (const Chan *x = liveChans; x; x = x->nextLive) {
        if (!x->blocks || x->leaving || x->pid == c->pid || !workOut(x)) continue;
        const Chan *y = liveChans;
        while (y != x && (!y->blocks || y->leaving || y->pid != x->pid || !workOut(y))) y = y->nextLive;
        n += y == x;                    // the first of that program's
    }
    return n;
}
// A long job that came to its end is no offence: it pays with its turns. The first one of a program also with a quarter of its time in the
// user's account, or a chain of ever new programs could hold the desktop with one job each. No strike.
static void finishedLocked(Chan *c, uint64_t ns)
{
    const uint64_t now = mk_now_ns();
    if (slowPrograms.add(c->program.id, now)) lostTime.add(c->uid, ns / 4, now);
}
// the card has finished a job, at end. ended: the only channel but WindowServer's that did, if it was only one
static void holdOver(uint64_t end, Chan *ended)
{
    const uint64_t from = holdSure ? holderFrom : holdFrom, ns = end > from ? end - from : 0;
    Chan *c = holdSure ? holder : holdBlind && ns >= NVC_SHARE_LONG_MS * kMsec && !killing && killedAt < holdFrom ? ended : nullptr;
    if (c && !c->lost && ns >= NVC_SHARE_MS * kMsec) {
        const bool dear = ns >= NVC_SHARE_LONG_MS * kMsec;
        if (dear && c->jobSince > from) finishedLocked(c, ns);
        else if (dear) c->owes = ns;    // its end isn't seen yet: it was interrupted, or the card has ended it, which its error will say
        if (!c->yielding) { blocksLocked(c); offUntil = end + (dear ? longTurns.pause(ns, end, takeTurns(c)) : ns); }    // yielding: it is about to get buffers
    }
    holdFrom = 0; holder = nullptr; holderSeen = 0; holdSure = holdBlind = looked = false;
}
static uint64_t limitNs(void) { return (limitNow ? limitNow : nvc_accel_limit_ms()) * 1000000ull; }

// busy: the time with work of this channel out, from the EXEC to the moment the kernel sees it finished. held: the time
// its EXECs waited in the kernel for earlier work.
static void chanTell(Chan *c, uint64_t done, const char *end)
{
    const uint64_t now = mk_now_ns(), busy = c->busyNs + (c->busyFrom ? now - c->busyFrom : 0);
    mk_log("work: %s[%d] channel %u: the card finished %llu of %llu%s; %llu in %llu ms, busy %llu us, held %llu us",
           c->name, c->pid, c->id, (unsigned long long)done, (unsigned long long)c->submitted, end,
           (unsigned long long)(done - c->told), (unsigned long long)(c->toldAt ? (now - c->toldAt) / 1000000 : 0),
           (unsigned long long)(busy / 1000), (unsigned long long)(c->heldNs / 1000));
    if (c->busyFrom) c->busyFrom = now;
    c->busyNs = c->heldNs = 0;
    c->toldAt = now;
}

static void pollThread(void *)
{
    uint64_t nextTell = 0;
    IOLockLock(pollLock);
    for (;;) {
        bool busy = false, untold = false, more = false;        // more: a channel has further points to signal, after the others' turn
        bool tell = workLog() && mach_absolute_time() >= nextTell;
        Chan *keeps = nullptr, *ended = nullptr;
        int ends = 0;
        const uint64_t now = mk_now_ns();
        uint64_t wsFrom = 0;            // WindowServer's oldest job is out since then
        uint64_t wsSubmitted = 0, wsDone = 0;
        for (Chan *c = liveChans; c; c = c->nextLive) {
            uint64_t done = nvc_accel_chan_completed(c->nv);
            if (gsync_fence_complete(c->fence, done)) more = true;
            if (!c->lost && nvc_accel_chan_error(c->nv)) {
                c->lost = true;
                if (c->uid == kWindowServer) serverLostPid = c->pid;
                if (gsync_fence_lost(c->fence)) more = true;
                if (nvc_accel_chan_timed_out(c->nv)) chargeEndedLocked(c, done);     // once, not again when it ends (pollRemove)
                cardAt = killedAt = now;
                if (c->uid != kWindowServer) ends++;        // so that one whose job came to its end just after isn't taken for it
            }
            if (done != c->jobDone) {
                c->jobDone = done; c->jobSince = cardAt = now;
                if (c->owes && !c->lost) { finishedLocked(c, c->owes); c->owes = 0; }
                if (c->uid != kWindowServer) { ended = c; ends++; }
            }
            if (c->uid == kWindowServer) { wsSubmitted += c->submitted; wsDone += done; }
            if (c->uid == kWindowServer && workOut(c)) {
                const uint64_t since = c->jobSince > c->busyFrom ? c->jobSince : c->busyFrom;
                if (!wsFrom || since < wsFrom) wsFrom = since;
                wsBusyAt = now;
            }
            if (!c->lost && done < c->submitted && c->busyFrom && !c->yielding && !c->sharing && !c->off && !c->leaving && now >= c->yieldNext) {
                // out for long is not enough: with many programs every job is. The card must have finished nobody's meanwhile
                uint64_t since = c->jobSince > c->busyFrom ? c->jobSince : c->busyFrom;
                if (since < cardAt) since = cardAt;
                if (now > since + NVC_LONG_JOB_MS * 1000000ull) keeps = c;
            }
            if (!c->lost && done < c->submitted) busy = true;
            else if (c->busyFrom) { c->busyNs += mk_now_ns() - c->busyFrom; c->busyFrom = 0; }
            if (done == c->told) continue;
            if (tell) { chanTell(c, done, ""); c->told = done; }
            else untold = true;
        }
        // for so long the card has finished nothing: behind other programs' jobs every one of WindowServer's is out for long
        const uint64_t still = wsFrom > cardAt ? wsFrom : cardAt;
        __atomic_store_n(&serverJobs, accelJobsPack(wsFrom != 0, now > still ? now - still : 0, wsSubmitted, wsDone), __ATOMIC_RELAXED);
        if (tell) clock_interval_to_deadline(workLog(), kSecondScale, &nextTell);
        if (holdFrom && (cardAt > holdFrom || !wsFrom)) holdOver(cardAt > holdFrom ? cardAt : now, ends == 1 ? ended : nullptr);
        if (shareRunning && wsFrom && !holdFrom) {
            const uint64_t from = wsFrom > cardAt ? wsFrom : cardAt;
            if (now > from + NVC_SHARE_LOOK_MS * kMsec) { holdFrom = from; IOLockWakeup(pollLock, &shareEvent, false); }
        }
        if (keeps) {
            keeps->yielding = true;     // from here it stays until its thread is done
            IOLockUnlock(pollLock);
            const bool started = !mk_thread_start(yieldThread, keeps);
            IOLockLock(pollLock);
            if (!started) { keeps->yielding = false; keeps->yieldNext = now + 1000000000ull; IOLockWakeup(pollLock, &keeps->yielding, false); }
            continue;                   // there may be another
        }
        const bool shorter = nvc_accel_rule(NVC_RULE_ACCOUNT) && nvc_accel_rule(NVC_RULE_LIMIT) && lostTime.over(mk_now_ns());
        const uint32_t want = shorter && NVC_LIMIT_SHORT_MS < nvc_accel_limit_ms() ? NVC_LIMIT_SHORT_MS : 0;
        if (want != limitNow) {
            limitNow = want;
            IOLockUnlock(pollLock);     // RM may take its time
            nvc_accel_time_limit(want ? want : nvc_accel_limit_ms());
            IOLockLock(pollLock);
            continue;
        }
        if (more) {                     // at once, but whoever waits for this lock first
            IOLockUnlock(pollLock);
            IOLockLock(pollLock);
        } else if (busy || shorter) {   // shorter: comes back to look whether it has worn off
            uint64_t deadline;
            clock_interval_to_deadline(busy ? 2 : 100, kMillisecondScale, &deadline);
            IOLockSleepDeadline(pollLock, &pollEvent, deadline, THREAD_UNINT);
        } else if (untold && workLog()) {
            IOLockSleepDeadline(pollLock, &pollEvent, nextTell, THREAD_UNINT);
        } else {
            IOLockSleep(pollLock, &pollEvent, THREAD_UNINT);
        }
    }
}

// Who is on the card while WindowServer waits, and the turns. Each question and each switch takes RM's locks, so without pollLock;
// the channel is held by sharing meanwhile.
static int shareAsk(Chan *c, int on)
{
    c->sharing = true;
    IOLockUnlock(pollLock);
    const int r = on < 0 ? nvc_accel_chan_on_card(c->nv) : nvc_accel_chan_run(c->nv, on);
    IOLockLock(pollLock);
    c->sharing = false;
    IOLockWakeup(pollLock, &c->sharing, false);
    return r;
}
static void shareLook(void)
{
    Chan *seen = nullptr, *next = nullptr;      // at work; at work or the next one
    int works = 0, waits = 0;
    bool own = false, ownNext = false;
    uint32_t below = ~0u;               // the list is in the order of the ids, and may change at each question
    const uint64_t hold = holdFrom;
    while (holdFrom == hold && !holdBlind) {
        Chan *c = liveChans;
        while (c && (c->id >= below || !workOut(c))) c = c->nextLive;
        if (!c) break;
        below = c->id;
        const bool ws = c->uid == kWindowServer;
        const int r = shareAsk(c, -1);
        if (holdFrom != hold) return;   // over meanwhile, and c may be gone
        if (r < 0) holdBlind = true;
        else if ((r & 3) == 1) { works++; if (ws) own = true; else seen = c; }
        else if ((r & 3) == 3) { waits++; if (ws) ownNext = true; else next = c; }
    }
    if (holdFrom != hold) return;
    if (holdBlind) {            // then the one whose turn it is: it did so before
        if (!onTurn || !workOut(onTurn) || mk_now_ns() < holdFrom + NVC_SHARE_MS * kMsec) return;
        holder = onTurn; holderFrom = holdFrom; holdSure = true;
        blocksLocked(holder);
        return;
    }
    // nobody is at work and one claims to be next: then it is this one. Not while a job that was ended may still be on its way off the card
    if (!works && waits == 1 && !killing && mk_now_ns() > killedAt + 1000 * kMsec) { own = ownNext; seen = next; }
    if (own || works > 1) seen = nullptr;                       // WindowServer's own long job; more than one: the card is changing over
    Chan *there = liveChans;            // it may have gone while the later ones were asked
    while (there && there != seen) there = there->nextLive;
    seen = there;
    if (seen && seen == holder) holderSeen++;
    else { holderFrom = looked ? mk_now_ns() : holdFrom; holder = seen; holderSeen = seen ? 1 : 0; }
    looked = true;
    if (!holder || holderSeen < 3 || mk_now_ns() < holdFrom + NVC_SHARE_MS * kMsec) return;
    holdSure = true;
    if (!holder->yielding) blocksLocked(holder);        // off already now: its next job, queued behind this one, must not start
}
static void shareThread(void *)
{
    IOLockLock(pollLock);
    for (;;) {
        if (holdFrom && !holdSure) shareLook();
        const uint64_t now = mk_now_ns();
        if (now < offUntil && now < wsBusyAt + longTurns.idle()) onTurn = nullptr;
        else if (!holdFrom) {               // else it may be this one's job: wait and see
            if (onTurn && onTurn->leaving) onTurn = nullptr;
            if (onTurn && now > onTurn->turnAt + 500 * kMsec) { onTurn->blocks = false; onTurn = nullptr; }
            if (!onTurn) {
                for (Chan *c = liveChans; c; c = c->nextLive)
                    if (c->blocks && !c->leaving && workOut(c) && (!onTurn || c->turnAt < onTurn->turnAt)) onTurn = c;
                if (onTurn) onTurn->turnAt = now;
            }
        }
        Chan *c = liveChans;
        bool some = false, wait = false;
        for (Chan *x = c; x; x = x->nextLive) if (x->blocks && !x->leaving) { some = true; if (workOut(x)) wait = true; }
        while (c && (c->yielding || c->lost || c->leaving || c->off == (c->blocks && c != onTurn))) c = c->nextLive;
        if (c) {
            const bool off = !c->off;
            if (!shareAsk(c, !off)) { c->off = off; continue; }
        }
        uint64_t deadline;
        clock_interval_to_deadline(c || wait || holdFrom ? 5 : 100, kMillisecondScale, &deadline);
        if (c || some || holdFrom) IOLockSleepDeadline(pollLock, &shareEvent, deadline, THREAD_UNINT);
        else IOLockSleep(pollLock, &shareEvent, THREAD_UNINT);
    }
}

// from the GPU's interrupt thread at each non-stall interrupt: wake the thread above, nothing else
static void pollNotify(void) { if (pollLock) IOLockWakeup(pollLock, &pollEvent, false); }

static bool pollInit(void)
{
    nvc_accel_set_notify(pollNotify);
    IOLockLock(pollLock);
    bool start = !pollRunning;
    pollRunning = true;
    IOLockUnlock(pollLock);
    if (start && mk_thread_start(pollThread, nullptr)) {
        IOLockLock(pollLock);
        pollRunning = false;
        IOLockUnlock(pollLock);
        return false;
    }
    if (start && nvc_accel_rule(NVC_RULE_SHARE) && !shareRunning) shareRunning = !mk_thread_start(shareThread, nullptr);     // without it the time limit has to do
    return true;
}

// Interrupting from a channel's first job on. Else that job, however easy to interrupt, keeps the desktop waiting until it ends or the
// limit ends it: on a 3070 a compute job of 0.9 s cost 969 ms, one of 2 s its channel; with the buffers there 83 ms and nothing. They take
// 22 MiB and 22 ms a channel, so all of them together get a sixteenth of the video memory and one program a quarter of that (nvc_early=MiB
// in all, 0: none), and only while as much as all of them may take is still free after it: with the memory full to the last page a fresh
// program's buffers left it none for its own page tables, and it got no device. Channels beyond that get theirs as before, once a job
// keeps the card (chanYield)
static uint64_t earlyMost;
static uint64_t earlyLocked(const Program &p, uint64_t size, uint64_t left)
{
    if (left < size || left - size < earlyMost) return 0;
    uint64_t all = size, own = size;
    for (Chan *x = liveChans; x; x = x->nextLive) { all += x->early; if (!memcmp(x->program.id, p.id, sizeof(p.id))) own += x->early; }
    return all <= earlyMost && own <= earlyMost / 4 ? size : 0;
}

static void pollAdd(Chan *c, uint64_t interruptible, uint64_t videoLeft)
{
    c->pid = proc_selfpid();
    c->uid = kauth_cred_getuid(kauth_cred_get());
    proc_selfname(c->name, sizeof(c->name));
    program_id(c->program.id, &c->program.process);
    IOLockLock(pollLock);
    c->id = ++chanIds;
    // WindowServer's jobs are short, and to interrupt it helps nobody
    if (c->uid == kWindowServer || !nvc_accel_rule(NVC_RULE_PREEMPT)) c->yieldNext = ~0ull;
    else if (interruptible) c->early = earlyLocked(c->program, interruptible, videoLeft);
    c->blocks = shareRunning && c->uid != kWindowServer && slowPrograms.has(c->program.id, mk_now_ns());
    c->nextLive = liveChans;
    liveChans = c;
    IOLockUnlock(pollLock);
}

// its last jobs may still run: it stays in the list, so that what keeps the card isn't taken for the doing of whoever comes next
static void pollLeave(Chan *c)
{
    IOLockLock(pollLock);
    c->leaving = true;
    while (c->yielding) IOLockSleep(pollLock, &c->yielding, THREAD_UNINT);
    while (c->sharing) IOLockSleep(pollLock, &c->sharing, THREAD_UNINT);
    IOLockUnlock(pollLock);
}

// true: it was c's job that WindowServer waited for
static bool pollRemove(Chan *c)
{
    IOLockLock(pollLock);
    const bool held = holder == c;
    for (Chan **pp = &liveChans; *pp; pp = &(*pp)->nextLive)
        if (*pp == c) { *pp = c->nextLive; break; }
    while (c->yielding) IOLockSleep(pollLock, &c->yielding, THREAD_UNINT);
    while (c->sharing) IOLockSleep(pollLock, &c->sharing, THREAD_UNINT);
    if (holder == c) {          // a program that ends to get away with it pays all the same
        const uint64_t ns = mk_now_ns() - holderFrom;
        if (holdSure && ns >= NVC_SHARE_LONG_MS * kMsec) {
            if (nvc_accel_chan_completed(c->nv) >= c->submitted) finishedLocked(c, ns);
            else if (!c->paid) chargeLocked(c, ns);
        }
        holder = nullptr; holderSeen = 0;
    } else if (c->owes) {       // let on already, by the job's end or because the card ended it: who closes before that can be read pays as well
        if (!c->lost && nvc_accel_chan_completed(c->nv) >= c->submitted) finishedLocked(c, c->owes);
        else if (!c->paid) chargeLocked(c, c->owes);
    }
    if (onTurn == c) onTurn = nullptr;
    IOLockUnlock(pollLock);
    return held;
}

static void pollKick(Chan *c, uint64_t from, uint64_t held)
{
    IOLockLock(pollLock);
    if (!c->busyFrom) c->busyFrom = from;       // finished already: the poller, woken here, closes it at once
    c->heldNs += held;
    IOLockWakeup(pollLock, &pollEvent, false);
    if (c->blocks) IOLockWakeup(pollLock, &shareEvent, false);
    IOLockUnlock(pollLock);
}

// ---- per-connection objects ------------------------------------------------------------------------------------------
struct Bo {
    nvc_accel_bo *nv;
    // System memory: the pages, and the only CPU view there is. A mapping a program leaves behind, or copies, keeps these pages
    // (they are a VM object of their own), so they never become anyone else's. A range of BAR1 would: it shows whatever
    // buffer is there next, and IOKit does not tell a driver when the last copy of a mapping is gone. So VRAM has no CPU view.
    IOBufferMemoryDescriptor *buf;
#ifdef AGPU_USER_MEMORY
    IOMemoryDescriptor *user;       // BO_FROM_USER: the program's pages, wired from the import until nothing reaches them
    bool import;                    // counted in GL_IMPORTS
#endif
    uint64_t size;
    uint32_t domain, tileMode, tileFlags;
    uint32_t binds;                 // VA mappings of it: freed only when 0 and closed
    bool closed;
    uint32_t mapId;                 // its map handle (mapIdFor)
    GAccount *account;
    Cost cost;                      // taken from it
    int refs;                       // the descriptor's when nobody has it mapped
    Bo *next;                       // leftBos
};

static void boGone(Bo *b)
{
    // A device that couldn't be stopped may still use them: they stay wired for good, and in the account, or a program could take more and more
    const bool keep = nvc_accel_keep_pages();
    if (b->buf && keep) b->cost.system = 0;
    else if (b->buf) { b->buf->complete(); b->buf->release(); }
#ifdef AGPU_USER_MEMORY
    if (b->user && keep) b->cost.system = 0;
    else if (b->user) { b->user->complete(); b->user->release(); }
    if (b->import && !(b->user && keep)) glimit_give(b->account, GL_IMPORTS, 1);     // before the cost: with that the account can go
#endif
    giveCost(b->account, b->cost);
    IOFree(b, sizeof(*b));
}

static void leaveLocked(Bo *b)
{
    b->next = nullptr;
    if (leftBos) leftEnd->next = b; else leftBos = b;
    leftEnd = b;
    leftCount++;
}
static bool boMapped(Bo *b) { return b->buf && b->buf->getRetainCount() > b->refs; }

// Nothing but the caller reaches b any more. Its pages stay wired for as long as the program has them mapped, so for that long
// they also stay in the account: else "allocate, map, close" would get round every limit.
static void boFree(nvc_accel_conn *conn, Bo *b)
{
    nvc_accel_bo_free(conn, b->nv);
    b->nv = nullptr;
    if (!boMapped(b)) { boGone(b); return; }
    IOLockLock(leftLock);
    leaveLocked(b);
    IOLockWakeup(leftLock, &leftBos, false);
    IOLockUnlock(leftLock);
}

// Their own thread and lock: a program can have hundreds of thousands of them, and to free a large one takes a while. A look at some
// of them at a time, in turn: those still mapped go to the end.
static void reapThread(void *)
{
    IOLockLock(leftLock);
    for (;;) {
        while (!leftBos) IOLockSleep(leftLock, &leftBos, THREAD_UNINT);
        const bool many = leftCount > 1024;
        for (uint32_t i = many ? 1024 : leftCount; i--;) {
            Bo *b = leftBos;
            leftCount--;
            if (!(leftBos = b->next)) leftEnd = nullptr;
            if (boMapped(b)) { leaveLocked(b); continue; }
            IOLockUnlock(leftLock);
            boGone(b);
            IOLockLock(leftLock);
        }
        IOLockUnlock(leftLock);
        IOSleep(many ? 10 : 50);
        IOLockLock(leftLock);
    }
}

// A buffer's map handle (the memory type of IOConnectMapMemory64) is its handle's slot with a number of its own, never that of
// a later buffer in the same slot: IOConnectUnmapMemory64 asks the client for the memory of that type again and takes a mapping
// of it at whatever address, so an unmap that comes after the close would take a new buffer's mapping from under the program.
static const uint32_t kMapSlotBits = 20;            // kHandlesMax
static_assert(kHandlesMax <= 1u << kMapSlotBits, "map handles hold the slot");
static uint32_t mapIdFor(uint32_t h, uint32_t gen) { return (h - 1) | gen << kMapSlotBits; }
static uint32_t mapSlot(uint32_t id) { return (id & ((1u << kMapSlotBits) - 1)) + 1; }

struct Bind { uint64_t va, size, boOffset; Bo *bo; uint32_t kind; };

template <typename T> struct Table {
    T **v = nullptr;
    uint32_t cap = 0;
    T *get(uint64_t h) const { return h && h <= cap ? v[h - 1] : nullptr; }
    uint32_t put(T *p, GAccount *a)
    {
        for (uint32_t i = 0; i < cap; i++) if (!v[i]) { v[i] = p; return i + 1; }
        uint32_t ncap = cap ? cap * 2 : 64;
        if (ncap > kHandlesMax || !glimit_take(a, GL_SYSTEM, (ncap - cap) * sizeof(T *))) return 0;
        T **n = IONew(T *, ncap);
        if (!n) { glimit_give(a, GL_SYSTEM, (ncap - cap) * sizeof(T *)); return 0; }
        bzero(n, ncap * sizeof(T *));
        if (v) { memcpy(n, v, cap * sizeof(T *)); IODelete(v, T *, cap); }
        v = n;
        uint32_t h = cap + 1;
        cap = ncap;
        v[h - 1] = p;
        return h;
    }
    T *take(uint64_t h) { T *p = get(h); if (p) v[h - 1] = nullptr; return p; }
    void destroy(GAccount *a) { if (v) { IODelete(v, T *, cap); glimit_give(a, GL_SYSTEM, cap * sizeof(T *)); } v = nullptr; cap = 0; }
};

// The syncs a call names, up to kSyncMax of them: on the heap, as everything here that grows with a count. The kernel
// stack is 16 KiB, and RM's calls need most of it (the first VM_BIND on a card overflowed it: 16 KiB of arrays in one
// frame). build.sh refuses large frames in this directory.
struct SyncRefs {
    uint32_t n;
    GSync **s;              // referenced
    GSyncWaitPoint *p;      // the same objects with their points
    static size_t bytes(uint32_t n) { return n * (sizeof(GSync *) + sizeof(GSyncWaitPoint)); }
    bool alloc(uint32_t count)
    {
        n = 0; s = nullptr; p = nullptr; cap = count;
        if (!count) return true;
        p = (GSyncWaitPoint *)IOMallocZero(bytes(count));
        s = (GSync **)(p + count);
        return p != nullptr;
    }
    void add(GSync *o, uint64_t value) { gsync_ref(o); s[n] = o; p[n].s = o; p[n].value = value; n++; }
    void drop()
    {
        for (uint32_t i = 0; i < n; i++) gsync_unref(s[i]);
        if (p) IOFree(p, bytes(cap));
        n = cap = 0; s = nullptr; p = nullptr;
    }
private:
    uint32_t cap;
};

static IOLock *clientsLock;
class NVCleanGPUClient;
static NVCleanGPUClient *openClients;

static bool limitsKnown(void);

class NVCleanGPUClient : public IOUserClient {
    OSDeclareDefaultStructors(NVCleanGPUClient)
    task_t task;
    IOLock *lock;
    nvc_accel_conn *conn;
    GAccount *account;              // the program's
    bool vmReady;
    Table<GSync> syncs;
    Table<Bo> bos;
    uint32_t mapGen;                // lock
    Table<Chan> chans;
    Bind *binds;
    uint32_t nbinds, bindCap;
    Cost sparse;                    // of its sparse ranges, which go with the VA space
    uint32_t active;
    volatile bool closing;
    uint64_t closeBy;           // teardown: channels are waited for until then
    uint64_t sfrOwner;              // this connection in the surface fence registry
    NVCleanGPUClient *nextClient;   // every open connection (clientsLock)
    uint32_t pins;                  // surfaceTwin calls that look into this one (clientsLock): teardown waits for them
    bool drew;                      // it had a VA space: closing it takes the task's twins away
    uint32_t calls[AGPU_SELECTOR_LIMIT];    // nvc_clientlog: how often each was called

    GSync *newSync(uint64_t initial);
    bool growBinds(void);
    IOReturn dispatch(uint32_t sel, IOExternalMethodArguments *a);
    IOReturn dispatchLarge(uint32_t sel, IOExternalMethodArguments *a);
    IOReturn getParam(uint64_t p, uint64_t *v);
    IOReturn syncWait(const agpu_sync_wait *w, const agpu_sync_point *p, uint64_t *first);
    IOReturn syncTransfer(const agpu_sync_transfer *t);
    IOReturn syncExport(uint64_t h, agpu_token *out);
    IOReturn syncImport(const agpu_token *t, uint64_t *h);
    IOReturn vmInit(const agpu_vm_init *a);
    int boMake(uint64_t size, uint64_t align, uint32_t kind, uint32_t domain, Bo **out);
    IOReturn boNew(agpu_bo_new *a);
#ifdef AGPU_USER_MEMORY
    IOReturn boFromUser(const agpu_bo_from_user *u, agpu_bo_info *i);
#endif
    IOReturn boInfo(uint64_t h, agpu_bo_info *out);
    IOReturn boClose(uint64_t h);
    IOReturn vmBind(const agpu_vm_bind *a);
    IOReturn bindOne(const agpu_vm_bind_op *op);
    IOReturn unmapRange(uint64_t va, uint64_t size);
    IOReturn surfaceWriteFence(const agpu_surface_write_fence *f, uint32_t n);
    IOReturn surfaceTwin(const agpu_surface_twin *t, uint64_t *state);
    friend void yieldThread(void *);
    uint64_t chanYield(Chan *c, bool fresh);
    IOReturn chanAlloc(agpu_channel_alloc *a);
    IOReturn chanFree(uint64_t h);
    void chanDrop(Chan *c);
    IOReturn execOn(Chan *c, const agpu_exec *e);
    void chanDestroy(Chan *c);
    static void dump(Chan *c, const char *why) { if (!c->dumped) { c->dumped = true; nvc_accel_chan_dump(c->nv, why); } }
    IOReturn exec(const agpu_exec *e);
    IOReturn getSyncs(uint64_t ptr, uint32_t n, SyncRefs *out);
    IOReturn waitWork(SyncRefs *w);
    IOReturn syncMany(uint32_t sel, const void *in, uint32_t n, uint64_t *values);
    void teardown();

public:
    bool overLimit() const { return lock && limitsKnown() && !account; }
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
    IOReturn clientClose() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
};
OSDefineMetaClassAndStructors(NVCleanGPUClient, IOUserClient)

// The locks of everything here. From the driver's start, before the service can be found, and so from one thread only: two
// programs may open at once.
#ifdef AGPU_USER_MEMORY
static IOLock *importLock;               // one import at a time is wired and looked at: see kImports
#endif
static bool ready;
bool gpuclient_init(void)
{
    static bool reaps;
    if (!pollLock) pollLock = IOLockAlloc();
    if (!leftLock) leftLock = IOLockAlloc();
    if (leftLock && !reaps) reaps = !mk_thread_start(reapThread, nullptr);
#ifdef AGPU_USER_MEMORY
    if (!importLock) importLock = IOLockAlloc();
    if (!importLock) return ready = false;
#endif
    return ready = reaps && pollLock && gsync_init() && sfr_init() && glimit_init();
}

// The limits, from the machine and the card, at the first connection that can ask RM. Video memory is RM's heap: what is left
// of it above the total is for the driver and RM (the screen, channels' own state). Counts: RM's own memory for a channel or a
// connection is in no account, so their number is what bounds it.
#ifndef AGPU_CONNECTIONS                 // of one program, and of all
#define AGPU_CONNECTIONS 32, 256
#endif
// Points that threads wait for: a few for each thread, 256 a call at most
static const uint64_t kHooks[2] = { 4096, 16384 };
// Buffers over programs' own memory, by all of them. xnu counts the wirings of a page in 16 bits and panics when they run over. Each
// buffer has a page in it once (pageTwice), and one more, up to its largest size, is being wired while that is looked at.
static const uint64_t kImports = 16384;
#ifdef AGPU_USER_MEMORY
static_assert(kImports + AGPU_USER_MEMORY / 4096 <= 49152, "a program could wire one page 65536 times");
#endif
static bool limitsKnown(void) { uint64_t program, total; glimit_get(GL_CLIENTS, &program, &total); return total != 0; }
static bool setLimits(nvc_accel_conn *conn)
{
    uint64_t heap = 0, ram = mk_memory_size();
    if (conn && nvc_accel_heap_size(conn, &heap)) return false;
    // Channels: WindowServer has 3 and each app with our Metal device 2 (card rounds land-c-3, d30), so 64 in all would stop the
    // desktop at about 30 apps; 256 is a few MiB of RM's own state each at most. Boot args (MiB for memory, 0 = the default):
    // nvc_lim_sys, nvc_lim_vram, nvc_lim_chan, nvc_lim_conn, nvc_lim_hook for one program, the same with _all for all programs.
    static const char *const one[GL_KINDS] = { "nvc_lim_sys", "nvc_lim_vram", "nvc_lim_chan", "nvc_lim_conn", "nvc_lim_hook", "nvc_lim_import" };
    static const char *const all[GL_KINDS] = { "nvc_lim_sys_all", "nvc_lim_vram_all", "nvc_lim_chan_all", "nvc_lim_conn_all", "nvc_lim_hook_all", "nvc_lim_import_all" };
    const uint64_t def[GL_KINDS][2] = { { ram / 4, ram / 2 }, { heap / 4 * 3, heap / 8 * 7 }, { 16, 256 }, { AGPU_CONNECTIONS }, { kHooks[0], kHooks[1] }, { kImports / 4, kImports } };
    uint64_t lim[GL_KINDS][2];
    earlyMost = mk_boot_arg("nvc_early", heap / 16 >> 20) << 20;
    for (int k = 0; k < GL_KINDS; k++) {
        const uint64_t unit = k == GL_SYSTEM || k == GL_VIDEO ? 1ull << 20 : 1;
        lim[k][0] = mk_boot_arg(one[k], 0) * unit; if (!lim[k][0]) lim[k][0] = def[k][0];
        lim[k][1] = mk_boot_arg(all[k], 0) * unit; if (!lim[k][1]) lim[k][1] = def[k][1];
        if (k == GL_IMPORTS && lim[k][1] > kImports) lim[k][1] = kImports;     // no boot arg goes over what the kernel stands
        // the last part is WindowServer's alone: programs that take all they get must not keep it from drawing, or a login from starting
        const uint64_t keep = k == GL_SYSTEM ? lim[k][1] / 16 : lim[k][1] / 8;
        glimit_set((GLimit)k, lim[k][0], lim[k][1], nvc_accel_rule(NVC_RULE_RESERVE) ? lim[k][1] - keep : UINT64_MAX);
    }
    mk_log("client: limits of a program / in total: system memory %llu / %llu MiB, video memory %llu / %llu MiB, channels %llu / %llu, connections %llu / %llu",
           (unsigned long long)(lim[0][0] >> 20), (unsigned long long)(lim[0][1] >> 20), (unsigned long long)(lim[1][0] >> 20),
           (unsigned long long)(lim[1][1] >> 20), (unsigned long long)lim[2][0], (unsigned long long)lim[2][1],
           (unsigned long long)lim[3][0], (unsigned long long)lim[3][1]);
    return true;
}

// Root, WindowServer's user (88) and every program of a user who is logged in at the machine, as AnathemaVirtGPU: AnathemaMetal
// opens this inside each app (owner's decision, 2026-12-21). Only root and WindowServer: with nvc_gpuclient=0, with nvc_accel=0,
// and in a start in which the desktop was taken back from the card (accelOff). nvc_gpuclient=1: the user's programs in any case.
static bool mayOpen(task_t task)
{
    uid_t uid = kauth_cred_getuid(kauth_cred_get());
    if (uid == 0 || uid == 88) return true;
    return mk_boot_arg("nvc_gpuclient", (nvc_desktop_card() && !mk_desktop_offered()) || !mk_boot_arg("nvc_accel", 1) ? 0 : 1) != 0 && IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeLocalUser) == kIOReturnSuccess;
}

IOReturn NVCleanGPU::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                   IOUserClient **handler)
{
    if (type != AGPU_CLIENT_TYPE) return IOService::newUserClient(owningTask, securityID, type, properties, handler);
    if (!up || ended || noClients || !ready || (!nvc_accel_ready() && !nvc_accel_mock())) return kIOReturnNotReady;
    if (!mayOpen(owningTask)) return kIOReturnNotPrivileged;
    if (!pollInit()) return kIOReturnNoMemory;
    if (anyOut && kauth_cred_getuid(kauth_cred_get()) != kWindowServer) {
        Program p;
        program_id(p.id, &p.process);
        if (programOut(p)) return kIOReturnNotPermitted;
    }
    if (!clientsLock) {
        IOLock *l = IOLockAlloc();
        if (l && !__sync_bool_compare_and_swap(&clientsLock, (IOLock *)nullptr, l)) IOLockFree(l);
        if (!clientsLock) return kIOReturnNoMemory;
    }
    NVCleanGPUClient *c = OSTypeAlloc(NVCleanGPUClient);
    if (!c) return kIOReturnNoMemory;
    if (!c->initWithTask(owningTask, securityID, type, properties) || !c->attach(this)) {
        IOReturn rc = c->overLimit() ? kIOReturnNoResources : kIOReturnError;
        c->release();
        return rc;
    }
    if (!c->start(this)) { c->detach(this); c->release(); return kIOReturnError; }
    *handler = c;
    return kIOReturnSuccess;
}

bool NVCleanGPUClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
    // Without these the family holds one lock over every call, and maps a buffer only when no call runs: a program that waits in
    // SYNC_WAIT for what its other thread signals after mapping a buffer would hang for good. This class has its own locks: `lock`
    // for the tables, `active` for calls that run while the connection closes, `closing` in clientMemoryForType. (Public xnu, iokit/IOKit/IOKitKeys.h; not in the SDK's headers.)
    setProperty("IOUserClientDefaultLocking", kOSBooleanFalse);
    setProperty("IOUserClientDefaultLockingSetProperties", kOSBooleanFalse);
    setProperty("IOUserClientDefaultLockingSingleThreadExternalMethod", kOSBooleanFalse);
    task = owningTask;
    if (task) task_reference(task);
    lock = IOLockAlloc();
    if (!lock) return false;
    sfrOwner = sfr_owner_new();
    // the account before RM is asked for anything; the first connection of all, which finds the limits, is the exception
    bool first = !limitsKnown();
    if (first) {
        if (!nvc_accel_mock() && nvc_accel_open(&conn) != AGPU_OK) return false;
        if (!setLimits(conn)) return false;
    }
    account = glimit_open(owningTask, kauth_cred_getuid(kauth_cred_get()) == kWindowServer);
    if (!account) return false;
    if (nvc_accel_mock()) return true;     // no RM: conn stays null, only parameters and syncs work
    if (!first && nvc_accel_open(&conn) != AGPU_OK) return false;
    IOLockLock(clientsLock);
    nextClient = openClients;
    openClients = this;
    IOLockUnlock(clientsLock);
    return true;
}

IOReturn NVCleanGPUClient::getParam(uint64_t p, uint64_t *v)
{
    switch (p) {
    case AGPU_PARAM_ABI_VERSION: *v = AGPU_ABI_VERSION; return kIOReturnSuccess;
    case AGPU_PARAM_DRIVER: *v = AGPU_THIS_DRIVER; return kIOReturnSuccess;
    case AGPU_PARAM_EXEC_PUSH_MAX: *v = kPushMax; return kIOReturnSuccess;
    case AGPU_PARAM_SYNC_MAX: *v = kSyncMax; return kIOReturnSuccess;
    case AGPU_PARAM_BIND_OPS_MAX: *v = kBindOpsMax; return kIOReturnSuccess;
    case AGPU_PARAM_BIND_ALIGN: *v = 4096; return kIOReturnSuccess;
    case AGPU_PARAM_SURFACE_FENCE_BUDGET_NS: *v = kSurfaceFenceBudgetNs; return kIOReturnSuccess;
    case AGPU_PARAM_SURFACE_FENCE_PENALTY_NS: *v = kSfrPenaltyNs; return kIOReturnSuccess;
    case AGPU_PARAM_FEATURES: *v = nvc_accel_features() | kSurfaceFences; return kIOReturnSuccess;
    default: return toIOReturn(nvc_accel_getparam(conn, p, v));
    }
}

// ---- syncs ---------------------------------------------------------------------------------------------------------
IOReturn NVCleanGPUClient::syncWait(const agpu_sync_wait *w, const agpu_sync_point *p, uint64_t *first)
{
    SyncRefs r;
    IOReturn rc = kIOReturnSuccess;
    uint32_t hit = 0;
    if (!r.alloc(w->count)) return kIOReturnNoMemory;
    IOLockLock(lock);
    for (uint32_t i = 0; !rc && i < w->count; i++) {
        GSync *s = syncs.get(p[i].handle);
        if (s) r.add(s, p[i].value); else rc = kIOReturnNotFound;
    }
    IOLockUnlock(lock);
    if (!rc) {
        uint32_t f = (w->flags & AGPU_SYNC_WAIT_ALL ? GSYNC_WAIT_ALL : 0) |
                     (w->flags & AGPU_SYNC_WAIT_SUBMITTED ? GSYNC_WAIT_SUBMITTED : 0);
        const uint32_t hooks = w->timeout_ns ? r.n : 0;
        if (hooks && !glimit_take(account, GL_HOOKS, hooks)) rc = kIOReturnNoResources;
        else { rc = gsync_wait(r.p, r.n, f, w->timeout_ns, &hit, &closing); glimit_give(account, GL_HOOKS, hooks); }
        *first = hit;
    }
    r.drop();
    // nvc_clientlog: a program waited a second and more for work that is still out
    if (rc == kIOReturnTimeout && clientLog() && w->timeout_ns >= 1000000000ull) {
        IOLockLock(lock);       // keeps every channel in the table alive
        for (uint32_t i = 0; i < chans.cap; i++)    // CHANNEL_FREE takes one out of it first and frees it later
            if (Chan *c = chans.get(i + 1); c && nvc_accel_chan_completed(c->nv) < c->submitted) dump(c, "a wait timed out");
        IOLockUnlock(lock);
    }
    return rc;
}

// SYNC_SIGNAL, SYNC_RESET and SYNC_QUERY: all the objects named, or none
IOReturn NVCleanGPUClient::syncMany(uint32_t sel, const void *in, uint32_t n, uint64_t *values)
{
    const agpu_sync_point *pt = (const agpu_sync_point *)in;
    const uint32_t *hs = (const uint32_t *)in;
    SyncRefs r;
    IOReturn rc = kIOReturnSuccess;
    if (!r.alloc(n)) return kIOReturnNoMemory;
    IOLockLock(lock);
    for (uint32_t i = 0; !rc && i < n; i++) {
        GSync *s = syncs.get(sel == AGPU_SYNC_SIGNAL ? pt[i].handle : hs[i]);
        if (s) r.add(s, sel == AGPU_SYNC_SIGNAL ? pt[i].value : 0); else rc = kIOReturnNotFound;
    }
    IOLockUnlock(lock);
    for (uint32_t i = 0; !rc && i < n; i++) {
        if (sel == AGPU_SYNC_SIGNAL) gsync_signal(r.s[i], r.p[i].value);
        else if (sel == AGPU_SYNC_RESET) gsync_reset(r.s[i]);
        else values[i] = gsync_value(r.s[i]);
    }
    r.drop();
    return rc;
}

IOReturn NVCleanGPUClient::syncTransfer(const agpu_sync_transfer *t)
{
    IOLockLock(lock);
    GSync *src = syncs.get(t->src_handle), *dst = syncs.get(t->dst_handle);
    if (!src || !dst || t->flags) { IOLockUnlock(lock); return src && dst ? kIOReturnBadArgument : kIOReturnNotFound; }
    gsync_ref(src); gsync_ref(dst);
    IOLockUnlock(lock);
    uint64_t dp = t->dst_point ? t->dst_point : 1, sp = t->src_point ? t->src_point : 1;
    if (!t->dst_point) gsync_reset(dst);        // a binary destination takes the new payload alone
    IOReturn rc = gsync_transfer(dst, dp, src, sp);
    gsync_unref(src); gsync_unref(dst);
    return rc;
}

// A sync object lives on in transfers, surface fences and other programs after its handle is gone: its cost is given back with
// its last reference. What else hangs on it is bounded: kGSyncTransfersMax.
static void syncFreed(void *a) { glimit_give((GAccount *)a, GL_SYSTEM, kObjectCost); }
GSync *NVCleanGPUClient::newSync(uint64_t initial)
{
    if (!glimit_take(account, GL_SYSTEM, kObjectCost)) return nullptr;
    GSync *s = gsync_create(initial, syncFreed, account);
    if (!s) syncFreed(account);
    return s;
}

IOReturn NVCleanGPUClient::syncExport(uint64_t h, agpu_token *out)
{
    IOLockLock(lock);
    GSync *s = syncs.get(h);
    if (s) gsync_export(s, out->bytes);
    IOLockUnlock(lock);
    return s ? kIOReturnSuccess : kIOReturnNotFound;
}

IOReturn NVCleanGPUClient::syncImport(const agpu_token *t, uint64_t *h)
{
    GSync *s = gsync_import(t->bytes);
    if (!s) return kIOReturnNotFound;
    IOLockLock(lock);
    uint32_t n = syncs.put(s, account);
    IOLockUnlock(lock);
    if (!n) { gsync_unref(s); return kIOReturnNoResources; }
    *h = n;
    return kIOReturnSuccess;
}

// ---- memory --------------------------------------------------------------------------------------------------------
IOReturn NVCleanGPUClient::vmInit(const agpu_vm_init *a)
{
    IOLockLock(lock);
    if (vmReady) { IOLockUnlock(lock); return kIOReturnBadArgument; }
    int e = nvc_accel_vm_init(conn, a->kernel_managed_addr, a->kernel_managed_size);
    if (!e) vmReady = drew = true;
    IOLockUnlock(lock);
    return toIOReturn(e);
}

// Memory for the program, charged to it: video memory, or system memory where that is asked for or allowed and the other is full
int NVCleanGPUClient::boMake(uint64_t size, uint64_t align, uint32_t kind, uint32_t domain, Bo **out)
{
    int e;
    Bo *b = (Bo *)IOMallocZero(sizeof(Bo));
    if (!b) return AGPU_ENOMEM;
    b->size = size;
    b->account = account;
    if (!glimit_take(account, GL_SYSTEM, kObjectCost)) { IOFree(b, sizeof(*b)); return AGPU_ENOSPC; }
    b->cost.system = kObjectCost;
    if ((domain & (AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_MAPPABLE)) == AGPU_BO_DOMAIN_VRAM) {
        // VRAM first, as nouveau's VRAM|GART: system memory only when VRAM is full
        const uint64_t takes = nvc_accel_vram_takes(size);
        e = glimit_take(account, GL_VIDEO, takes) ? AGPU_OK : AGPU_ENOSPC;
        if (!e) {
            b->cost.video = takes;
            if ((e = nvc_accel_bo_vram(conn, size, align, kind, &b->nv))) { glimit_give(account, GL_VIDEO, takes); b->cost.video = 0; }
        }
        b->domain = AGPU_BO_DOMAIN_VRAM;
        if (e == AGPU_ENOSPC && (domain & AGPU_BO_DOMAIN_GART)) e = AGPU_ENOSPC + 100;   // fall through below
    } else {
        e = AGPU_ENOSPC + 100;
    }
    if (e == AGPU_ENOSPC + 100 && !glimit_take(account, GL_SYSTEM, size)) e = AGPU_ENOSPC;
    if (e == AGPU_ENOSPC + 100) {
        b->cost.system += size;
        // System memory: wired pages of our own, described to RM page by page; the same pages are the CPU view
        b->buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                     kIODirectionInOut | kIOMemoryKernelUserShared, size, 0xFFFFFFFFFFFFF000ULL);
        e = AGPU_ENOMEM;
        b->refs = b->buf ? b->buf->getRetainCount() : 0;
        if (b->buf && b->buf->prepare() == kIOReturnSuccess) {
            uint64_t n = size / 4096, *pages = IONew(uint64_t, n);
            if (pages) {
                for (uint64_t k = 0; k < n; k++) pages[k] = b->buf->getPhysicalSegment(k * 4096, nullptr, kIOMemoryMapperNone);
                bzero(b->buf->getBytesNoCopy(), size);
                e = nvc_accel_bo_pages(conn, pages, n, 1, &b->nv);
                IODelete(pages, uint64_t, n);
            }
        }
        b->domain = AGPU_BO_DOMAIN_GART;
    }
    if (e) { boGone(b); return e; }
    *out = b;
    return AGPU_OK;
}

IOReturn NVCleanGPUClient::boNew(agpu_bo_new *a)
{
    agpu_bo_info *i = &a->info;
    uint64_t size = (i->size + 4095) & ~4095ULL, align = a->align ? a->align : 4096;
    uint32_t kind = (i->tile_flags >> 8) & 0xff;
    Bo *b;
    int e;
    if (!size || size > (1ULL << 40) || (align & (align - 1)) || !(i->domain & (AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_GART)))
        return kIOReturnBadArgument;
    if (!vmReady || (!nvc_accel_ready() && !nvc_accel_mock())) return kIOReturnNotReady;
    // no AGPU_FEATURE_VRAM_MAP: what the CPU maps is system memory
    if ((i->domain & AGPU_BO_DOMAIN_MAPPABLE) && !(i->domain & AGPU_BO_DOMAIN_GART)) return kIOReturnUnsupported;
    if ((e = boMake(size, align, kind, i->domain, &b))) return toIOReturn(e);
    b->tileMode = i->tile_mode; b->tileFlags = i->tile_flags;
    uint32_t domain = b->domain;
    bool map = b->buf != nullptr;
    IOLockLock(lock);
    uint32_t h = bos.put(b, account);
    if (h) { mapGen = mapGen % ((1u << (32 - kMapSlotBits)) - 1) + 1; b->mapId = mapIdFor(h, mapGen); }
    const uint32_t mapId = b->mapId;
    IOLockUnlock(lock);             // from here another thread of the program can close it
    if (!h) { boFree(conn, b); return kIOReturnNoResources; }
    i->handle = h;
    i->domain = domain | (i->domain & (AGPU_BO_DOMAIN_MAPPABLE | AGPU_BO_DOMAIN_NO_SHARE));
    i->size = size;
    i->offset = 0;
    i->map_handle = map ? mapId : 0;
    return kIOReturnSuccess;
}

#ifdef AGPU_USER_MEMORY                  // the largest range, in bytes; a driver that defines it has agpu_is_ram, too
bool agpu_is_ram(uint64_t phys);
// Public xnu, osfmk/mach/mach_vm.defs and osfmk/kern/kern_types.h: not in the SDK's headers for the kernel
extern "C" kern_return_t mach_vm_region(vm_map_t, mach_vm_address_t *, mach_vm_size_t *, vm_region_flavor_t, vm_region_info_t, mach_msg_type_number_t *, mach_port_t *);
extern "C" vm_map_t kernel_map;

// Is all of it memory that no pager stands behind? Pages of a file itself are not for the GPU (a private mapping of one passes once
// the program has written every page of it: those are copies of its own by then): the kernel tells by the CPU's page tables
// that a program's code was changed, and it lets nobody delete a file whose pages are held. Nor is what a driver shows by physical
// address, whose owner can't release it then. Asked about the kernel's own mapping of md, as another thread of the program could
// change what is at its addresses between this and prepare().
static bool ownMemory(IOMemoryDescriptor *md)
{
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly);
    if (!map) return false;
    mach_vm_address_t at = map->getAddress();
    const mach_vm_address_t end = at + md->getLength();
    bool own = true;
    while (own && at < end) {
        mach_vm_address_t from = at;
        mach_vm_size_t size = 0;
        vm_region_extended_info_data_t info;
        mach_msg_type_number_t count = VM_REGION_EXTENDED_INFO_COUNT;
        mach_port_t object;
        own = !mach_vm_region(kernel_map, &from, &size, VM_REGION_EXTENDED_INFO, (vm_region_info_t)&info, &count, &object) &&
              from <= at && size && !info.external_pager && info.share_mode != SM_EMPTY;
        at = from + size;
    }
    map->release();
    return own;
}

// Is a page in there twice, as when the program has one page mapped at many addresses? Puts them in order (heap sort: no recursion,
// no worst case that a program could choose).
static bool pageTwice(uint64_t *p, uint64_t n)
{
    for (uint64_t top = n / 2, end = n; end > 1;) {
        uint64_t v, i, c;
        if (top) v = p[--top];
        else { v = p[--end]; p[end] = p[0]; }
        for (i = top; (c = 2 * i + 1) < end; i = c) {
            if (c + 1 < end && p[c + 1] > p[c]) c++;
            if (p[c] <= v) break;
            p[i] = p[c];
        }
        p[i] = v;
    }
    for (uint64_t i = 1; i < n; i++) if (p[i] == p[i - 1]) return true;
    return false;
}

// BO_FROM_USER: memory the program has already, among it the pages of an IOSurface it has mapped. What it may give the GPU is
// what it could write itself: the range is looked up in its own address space, and prepare() fails for anything that isn't
// there or that it may only read. So an IOSurface is never named: a program that holds none has no mapping of it. The pages stay
// wired until the buffer is closed and unmapped (boFree comes after nvc_accel_unmap, which waits for the GPU), whatever the
// program does with its mapping or the surface meanwhile. Pitch, format and tiling are nothing the kernel uses: the GPU reaches
// these pages and no others, whatever a program says about them.
IOReturn NVCleanGPUClient::boFromUser(const agpu_bo_from_user *u, agpu_bo_info *i)
{
    const uint64_t size = u->size, n = size / 4096;
    if (!size || (size | u->address) & 4095 || size > AGPU_USER_MEMORY || u->address + size < u->address) return kIOReturnBadArgument;
    if (!vmReady) return kIOReturnNotReady;
    // The range is looked up in the memory of who opened the connection, so nobody else may ask. A second net: by the public source
    // (IKOT_IOKIT_CONNECT without iko_op_movable_send) macOS lets no program hand its connection on, so this is tested on the build
    // machine only.
    if (current_task() != task) return kIOReturnNotPrivileged;
    if (nvc_accel_keep_pages()) return kIOReturnNoDevice;       // they would be wired for good
    Bo *b = (Bo *)IOMallocZero(sizeof(Bo));
    if (!b) return kIOReturnNoMemory;
    b->size = size;
    b->domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_USER;
    b->account = account;
    // counted in full: the pages stay wired when the program has given them up
    if (!glimit_take(account, GL_SYSTEM, kObjectCost + size)) { IOFree(b, sizeof(*b)); return kIOReturnNoResources; }
    b->cost.system = kObjectCost + size;
    if (!glimit_take(account, GL_IMPORTS, 1)) { boGone(b); return kIOReturnNoResources; }
    b->import = true;
    // Persistent: it takes a reference on the memory at once. So prepare() gets what ownMemory saw, and the memory still has an
    // owner when the program has unmapped it: xnu has one thread for memory without one, and that waits for pages that are held.
    IOAddressRange range = { u->address, size };
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRanges(&range, 1, kIODirectionInOut | kIOMemoryPersistent, task);
    // twice as many: once in the buffer's order, once to look for a page that is there twice
    uint64_t *pages = md && ownMemory(md) ? IONew(uint64_t, 2 * n) : nullptr;
    // Under the lock until no page is known to be wired twice by it: else many calls at once wire one page as often as they like
    IOLockLock(importLock);
    if (!pages || md->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        IOLockUnlock(importLock);
        if (pages) IODelete(pages, uint64_t, 2 * n);
        if (md) md->release();
        boGone(b);
        return kIOReturnNotPermitted;
    }
    int e = AGPU_OK;
    for (uint64_t k = 0; !e && k < n; k++) {
        pages[k] = pages[n + k] = md->getPhysicalSegment(k * 4096, nullptr, kIOMemoryMapperNone);
        // Memory only: a program can have a device's registers mapped, too
        if (!pages[k] || pages[k] & 4095 || !agpu_is_ram(pages[k])) e = AGPU_EINVAL;
    }
    if (!e && pageTwice(pages + n, n)) e = AGPU_EINVAL;
    if (e) { md->complete(); md->release(); }       // the chip never had them
    else b->user = md;
    IOLockUnlock(importLock);
    if (!e) e = nvc_accel_bo_pages(conn, pages, n, 1, &b->nv);
    IODelete(pages, uint64_t, 2 * n);
    if (e) { boGone(b); return toIOReturn(e); }
    IOLockLock(lock);
    const uint32_t h = bos.put(b, account);
    IOLockUnlock(lock);             // from here another thread of the program can close it
    if (!h) { boFree(conn, b); return kIOReturnNoResources; }
    bzero(i, sizeof(*i));           // no map handle: the program has its mapping
    i->handle = h;
    i->domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_USER;
    i->size = size;
    return kIOReturnSuccess;
}
#endif

IOReturn NVCleanGPUClient::boInfo(uint64_t h, agpu_bo_info *out)
{
    IOLockLock(lock);
    Bo *b = bos.get(h);
    if (b) {
        bzero(out, sizeof(*out));
        out->handle = (uint32_t)h; out->domain = b->domain; out->size = b->size; out->map_handle = b->buf ? b->mapId : 0;
        out->tile_mode = b->tileMode; out->tile_flags = b->tileFlags;
    }
    IOLockUnlock(lock);
    return b ? kIOReturnSuccess : kIOReturnNotFound;
}

IOReturn NVCleanGPUClient::boClose(uint64_t h)
{
    IOLockLock(lock);
    Bo *b = bos.take(h);
    bool now = b && !b->binds;
    if (b) b->closed = true;
    IOLockUnlock(lock);
    if (!b) return kIOReturnNotFound;
    if (now) boFree(conn, b);   // else the last unmap of it frees it
    return kIOReturnSuccess;
}

// IOConnectMapMemory64(type = map_handle): system memory, cached. VRAM is refused whatever number a program passes.
IOReturn NVCleanGPUClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
    IOLockLock(lock);
    if (closing) { IOLockUnlock(lock); return kIOReturnNotAttached; }      // not among the active calls that teardown waits for
    Bo *b = bos.get(mapSlot(type));
    if (b && b->mapId != type) b = nullptr;
    IOMemoryDescriptor *md = b ? b->buf : nullptr;
    if (md) md->retain();
    IOLockUnlock(lock);
    if (clientLog()) mk_log("client: map buffer %u: %s", (unsigned)type, md ? "ok" : b ? "video memory: refused" : "no such buffer");
    if (!md) return b ? kIOReturnUnsupported : kIOReturnNotFound;
    *options = kIOMapDefaultCache;
    *memory = md;       // IOUserClient releases it after making the mapping
    return kIOReturnSuccess;
}

// ---- VM_BIND ---------------------------------------------------------------------------------------------------------
// Bindings are kept so that unmaps of part of one work (RM maps whole ranges: the rest is mapped again), overlaps are
// refused, and a closed BO is freed by its last unmap.
bool NVCleanGPUClient::growBinds(void)
{
    uint32_t ncap = bindCap ? bindCap * 2 : 256;
    Bind *n = IONew(Bind, ncap);
    if (!n) return false;
    if (binds) { memcpy(n, binds, nbinds * sizeof(Bind)); IODelete(binds, Bind, bindCap); }
    binds = n;
    bindCap = ncap;
    return true;
}

IOReturn NVCleanGPUClient::unmapRange(uint64_t va, uint64_t size)
{
    uint64_t end = va + size;
    IOReturn rc = kIOReturnSuccess;
    for (uint32_t i = 0; i < nbinds;) {
        Bind b = binds[i];
        uint64_t bend = b.va + b.size;
        if (bend <= va || b.va >= end) { i++; continue; }
        // What is left of it on either side is mapped again (AGPU_UNMAP_PART: just stays, so that work which uses it goes on).
        // Room and cost of both first: a piece that is mapped but not recorded would let the GPU reach the buffer after it is freed.
        const Bind part[2] = { { b.va, va - b.va, b.boOffset, b.bo, b.kind }, { end, bend - end, b.boOffset + (end - b.va), b.bo, b.kind } };
        const bool want[2] = { b.va < va, bend > end };
        if (want[0] && want[1] && nbinds == bindCap && !growBinds()) return kIOReturnNoMemory;
        const Cost whole = rangeCost(b.va, b.size, false);
        Cost need = { 0, 0 }, more = { 0, 0 };
        for (uint32_t k = 0; k < 2; k++) if (want[k]) { Cost c = rangeCost(part[k].va, part[k].size, false); need.system += c.system; need.video += c.video; }
        if (need.system > whole.system) more.system = need.system - whole.system;
        if (need.video > whole.video) more.video = need.video - whole.video;
        if (!takeCost(account, more)) return kIOReturnNoResources;
#ifdef AGPU_UNMAP_PART               // RM unmaps only what was mapped as one
        const uint64_t from = want[0] ? va : b.va;
        int e = nvc_accel_unmap(conn, from, (want[1] ? end : bend) - from);
#else
        int e = nvc_accel_unmap(conn, b.va, b.size);
#endif
        if (e) { giveCost(account, more); return toIOReturn(e); }
        binds[i] = binds[--nbinds];
        Cost back = { whole.system + more.system, whole.video + more.video };
        for (uint32_t k = 0; k < 2; k++) {
            if (!want[k]) continue;
#ifndef AGPU_UNMAP_PART
            if (int e = nvc_accel_map(conn, b.bo->nv, part[k].boOffset, part[k].va, part[k].size, b.kind)) {
                // The program still counts on this piece, and its next access to it ends its channel. So it has to hear of
                // it; the rest of the range goes all the same. A program can bring this about as often as it likes.
                static uint32_t told;
                if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 8)
                    mk_log("client: unmap: what is left of a mapping (0x%llx, %llu bytes) could not be mapped again (%d): lost",
                           (unsigned long long)part[k].va, (unsigned long long)part[k].size, e);
                if (!rc) rc = toIOReturn(e);
                continue;
            }
#endif
            Cost c = rangeCost(part[k].va, part[k].size, false);
            binds[nbinds++] = part[k];
            b.bo->binds++;
            back.system -= c.system; back.video -= c.video;
        }
        giveCost(account, back);
        if (!--b.bo->binds && b.bo->closed) boFree(conn, b.bo);
    }
    return rc;
}

IOReturn NVCleanGPUClient::bindOne(const agpu_vm_bind_op *op)
{
    if ((op->addr | op->range | op->bo_offset) & 4095 || !op->range || op->addr + op->range < op->addr) return kIOReturnBadArgument;
    if (op->op == AGPU_VM_BIND_OP_UNMAP) {
        IOReturn rc = unmapRange(op->addr, op->range);
        if (!rc && (op->flags & AGPU_VM_BIND_SPARSE) && !(rc = toIOReturn(nvc_accel_sparse(conn, op->addr, op->range, 0)))) {
            Cost c = rangeCost(op->addr, op->range, true);
            sparse.system -= c.system; sparse.video -= c.video;
            giveCost(account, c);
        }
        return rc;
    }
    if (op->op != AGPU_VM_BIND_OP_MAP) return kIOReturnBadArgument;
    const Cost cost = rangeCost(op->addr, op->range, op->flags & AGPU_VM_BIND_SPARSE);
    if (op->flags & AGPU_VM_BIND_SPARSE) {
        if (!takeCost(account, cost)) return kIOReturnNoResources;
        int e = nvc_accel_sparse(conn, op->addr, op->range, 1);
        if (e) giveCost(account, cost); else { sparse.system += cost.system; sparse.video += cost.video; }
        return toIOReturn(e);
    }
    Bo *b = bos.get(op->handle);
    if (!b) return kIOReturnNotFound;
    if (op->bo_offset + op->range > b->size || op->bo_offset + op->range < op->bo_offset) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < nbinds; i++)
        if (binds[i].va < op->addr + op->range && op->addr < binds[i].va + binds[i].size) return kIOReturnExclusiveAccess;
    if (nbinds == bindCap && !growBinds()) return kIOReturnNoMemory;
    if (!takeCost(account, cost)) return kIOReturnNoResources;
    uint32_t kind = op->flags & AGPU_VM_BIND_KIND_MASK;
    int e = nvc_accel_map(conn, b->nv, op->bo_offset, op->addr, op->range, kind);
    if (e) { giveCost(account, cost); return toIOReturn(e); }
    binds[nbinds++] = { op->addr, op->range, op->bo_offset, b, kind };
    b->binds++;
    return kIOReturnSuccess;
}

IOReturn NVCleanGPUClient::vmBind(const agpu_vm_bind *a)
{
    if (!vmReady) return kIOReturnNotReady;
    if (a->op_count > kBindOpsMax || a->wait_count > kSyncMax || a->sig_count > kSyncMax) return kIOReturnBadArgument;
    // Asynchronous binds run in the caller, after their waits: in order with everything else this connection binds,
    // which is what Vulkan's sparse-binding queue needs. (A bind worker can take them later without a change here.)
    bool async = a->flags & AGPU_VM_BIND_RUN_ASYNC;
    if (!async && (a->wait_count || a->sig_count)) return kIOReturnBadArgument;
    SyncRefs wait, sig;
    IOReturn rc = getSyncs(a->wait_ptr, a->wait_count, &wait);
    if (rc) return rc;
    rc = getSyncs(a->sig_ptr, a->sig_count, &sig);
    if (rc) { wait.drop(); return rc; }
    const uint32_t chunk = a->op_count < 64 ? a->op_count : 64;
    agpu_vm_bind_op *ops = chunk ? IONew(agpu_vm_bind_op, chunk) : nullptr;
    if (chunk && !ops) rc = kIOReturnNoMemory;
    if (!rc && wait.n) rc = waitWork(&wait);
    for (uint32_t i = 0; !rc && i < a->op_count; i += chunk) {
        uint32_t n = a->op_count - i < chunk ? a->op_count - i : chunk;
        if (copyin((user_addr_t)(a->op_ptr + i * sizeof(agpu_vm_bind_op)), ops, n * sizeof(agpu_vm_bind_op))) { rc = kIOReturnBadArgument; break; }
        IOLockLock(lock);
        for (uint32_t k = 0; !rc && k < n; k++) rc = closing ? kIOReturnNotAttached : bindOne(&ops[k]);      // teardown takes out what is there
        IOLockUnlock(lock);
    }
    if (ops) IODelete(ops, agpu_vm_bind_op, chunk);
    for (uint32_t i = 0; !rc && i < sig.n; i++) gsync_signal(sig.s[i], sig.p[i].value);
    wait.drop();
    sig.drop();
    return rc;
}

IOReturn NVCleanGPUClient::waitWork(SyncRefs *w)
{
    if (!glimit_take(account, GL_HOOKS, w->n)) return kIOReturnNoResources;
    IOReturn rc = gsync_wait_work(w->p, w->n, account, &closing);
    glimit_give(account, GL_HOOKS, w->n);
    return rc;
}

// Reads n agpu_sync from the caller and references their objects. On any bad one an error, with nothing to drop.
IOReturn NVCleanGPUClient::getSyncs(uint64_t ptr, uint32_t n, SyncRefs *out)
{
    if (!out->alloc(n)) return kIOReturnNoMemory;
    if (!n) return kIOReturnSuccess;
    IOReturn rc = kIOReturnSuccess;
    agpu_sync *in = IONew(agpu_sync, n);
    if (!in) rc = kIOReturnNoMemory;
    else if (copyin((user_addr_t)ptr, in, n * sizeof(agpu_sync))) rc = kIOReturnBadArgument;
    if (!rc) {
        IOLockLock(lock);
        for (uint32_t i = 0; !rc && i < n; i++) {
            uint32_t t = in[i].flags & AGPU_SYNC_TYPE_MASK;
            GSync *s = syncs.get(in[i].handle);
            if (!s || (t != AGPU_SYNC_BINARY && t != AGPU_SYNC_TIMELINE) || (t == AGPU_SYNC_TIMELINE && !in[i].timeline_value))
                rc = kIOReturnBadArgument;
            else out->add(s, t == AGPU_SYNC_TIMELINE ? in[i].timeline_value : 1);
        }
        IOLockUnlock(lock);
    }
    if (in) IODelete(in, agpu_sync, n);
    if (rc) out->drop();
    return rc;
}

// ---- surface write fences (1.1) --------------------------------------------------------------------------------------
// NVClean's display shows no IOSurface yet (its framebuffer is its own surface), so nothing waits on these yet; the
// registry is kept so that the display path (AnathemaGA on NVClean) waits as AnathemaNouveau's does, unchanged here.
// The memory is found by its address in the connections of the same task: the one that asks is seldom the one that draws.
IOReturn NVCleanGPUClient::surfaceTwin(const agpu_surface_twin *t, uint64_t *state)
{
    *state = 0;
    if (!t->surface_id || t->op > AGPU_TWIN_IDLE || t->pad) return kIOReturnBadArgument;
    if (t->op == AGPU_TWIN_BUSY || t->op == AGPU_TWIN_IDLE) return scan_busy(task, t->surface_id, t->va, t->op == AGPU_TWIN_BUSY);
    if (!kSurfaceFences) return kIOReturnUnsupported;
    if (t->op != AGPU_TWIN_SET) return scan_twin(task, t->surface_id, t->op, nullptr, 0, 0, 0, state);
    // Every open and close of any program needs clientsLock, and a connection's own lock can be held for long (VM_BIND, a channel's
    // end): so never wait for the second with the first in hand. One connection after the other, from the newest to the oldest
    // (sfrOwner only goes up), each pinned while it is looked at and the next one found anew: the list may change meanwhile.
    IOReturn rc = kIOReturnNotFound;
    for (uint64_t below = ~0ull; rc == kIOReturnNotFound;) {
        NVCleanGPUClient *c = nullptr;
        IOLockLock(clientsLock);
        for (NVCleanGPUClient *x = openClients; x; x = x->nextClient)
            if (x->task == task && x->drew && x->sfrOwner < below && (!c || x->sfrOwner > c->sfrOwner)) c = x;
        if (c) c->pins++;
        IOLockUnlock(clientsLock);
        if (!c) break;
        below = c->sfrOwner;
        IOLockLock(c->lock);        // its mappings stay as they are
        if (!c->closing && nvc_accel_mapped(c->conn, t->va, t->size))
            rc = scan_twin(task, t->surface_id, t->op, c->conn, t->va, t->size, t->pitch, state);
        IOLockUnlock(c->lock);
        IOLockLock(clientsLock);
        if (!--c->pins) IOLockWakeup(clientsLock, &c->pins, false);
        IOLockUnlock(clientsLock);
    }
    return rc;
}

IOReturn NVCleanGPUClient::surfaceWriteFence(const agpu_surface_write_fence *f, uint32_t n)
{
    uint32_t i, sets = 0;
    IOReturn rc = kIOReturnSuccess;
    if (!kSurfaceFences) return kIOReturnUnsupported;
    for (i = 0; i < n; i++) {
        uint32_t t = f[i].sync.flags & AGPU_SYNC_TYPE_MASK;
        if (!f[i].surface_id || f[i].plane || (f[i].sync.flags & ~AGPU_SYNC_TYPE_MASK) ||
            (t != AGPU_SYNC_BINARY && t != AGPU_SYNC_TIMELINE) || (t == AGPU_SYNC_TIMELINE && f[i].sync.handle && !f[i].sync.timeline_value))
            return kIOReturnBadArgument;
        if (f[i].sync.handle) sets++;
    }
    // all or nothing: room is checked before anything is set
    if (sfr_owner_writers(sfrOwner) + sets > kSfrMaxPerOwner || sfr_entries() + sets > kSfrMaxEntries) return kIOReturnNoResources;
    GSync **refs = IONew(GSync *, n);
    if (!refs) return kIOReturnNoMemory;
    IOLockLock(lock);
    for (i = 0; i < n && !rc; i++) {
        refs[i] = nullptr;
        if (!f[i].sync.handle) continue;
        if (!(refs[i] = syncs.get(f[i].sync.handle))) rc = kIOReturnNotFound;
        else gsync_ref(refs[i]);
    }
    IOLockUnlock(lock);
    if (rc) { while (i--) if (refs[i]) gsync_unref(refs[i]); IODelete(refs, GSync *, n); return rc; }
    uint64_t now = mk_now_ns();
    for (i = 0; i < n; i++) {
        if (!refs[i]) { sfr_clear(sfrOwner, f[i].surface_id); continue; }
        uint64_t point = (f[i].sync.flags & AGPU_SYNC_TYPE_MASK) == AGPU_SYNC_TIMELINE ? f[i].sync.timeline_value : 1;
        IOReturn r = sfr_set(sfrOwner, f[i].surface_id, 0, refs[i], point, now);
        if (r && !rc) rc = r;
        gsync_unref(refs[i]);
    }
    IODelete(refs, GSync *, n);
    return rc;
}

// ---- channels and EXEC -------------------------------------------------------------------------------------------------
static void chanCostBack(GAccount *a) { glimit_give(a, GL_SYSTEM, NVC_ACCEL_CHAN_SYSTEM + kObjectCost); glimit_give(a, GL_CHANNELS, 1); }

IOReturn NVCleanGPUClient::chanAlloc(agpu_channel_alloc *a)
{
    uint32_t classes[8], subch[8], n = a->nr_subchan;
    if (!vmReady) return kIOReturnNotReady;
    if (n > 8) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < n; i++) { classes[i] = a->subchan[i].grclass; subch[i] = a->subchan[i].handle; }
    if (!glimit_take(account, GL_CHANNELS, 1)) return kIOReturnNoResources;
    if (!glimit_take(account, GL_SYSTEM, NVC_ACCEL_CHAN_SYSTEM + kObjectCost)) { glimit_give(account, GL_CHANNELS, 1); return kIOReturnNoResources; }
    Chan *c = (Chan *)IOMallocZero(sizeof(Chan));
    if (!c) { chanCostBack(account); return kIOReturnNoMemory; }
    c->lock = IOLockAlloc();
    c->fence = gsync_fence_ctx_create();
    IOLockLock(lock);           // a channel's block is mapped in the connection's VA space, as VM_BIND maps buffers
    int e = c->lock && c->fence ? nvc_accel_chan_alloc(conn, a->tt_ctxdma_handle, classes, subch, n, kauth_cred_getuid(kauth_cred_get()) == kWindowServer, &c->nv) : AGPU_ENOMEM;
    IOLockUnlock(lock);
    if (e) {
        if (c->fence) gsync_fence_ctx_destroy(c->fence);
        if (c->lock) IOLockFree(c->lock);
        IOFree(c, sizeof(*c));
        chanCostBack(account);
        return toIOReturn(e);
    }
    c->client = this;
    pollAdd(c, nvc_accel_chan_ctx_size(c->nv), glimit_left(account, GL_VIDEO));     // before it has a handle: from there on another thread can free it
    if (c->early) {
        const uint64_t next = chanYield(c, true);
        IOLockLock(pollLock);
        c->yieldNext = next;
        if (!c->yields) c->early = 0;
        IOLockUnlock(pollLock);
    }
    IOLockLock(lock);
    uint32_t h = chans.put(c, account);
    IOLockUnlock(lock);
    if (!h) { chanDestroy(c); return kIOReturnNoResources; }
    a->channel = (int32_t)h;
    return kIOReturnSuccess;
}

// A channel whose job keeps the card from the others gets the memory that lets the card interrupt it, unless it has it from the start (fresh:
// it has no job yet). In a thread of its own, since the job may take a while to end; the program's calls go on meanwhile. Returns when to look at the channel again. Without memory it stays as it is: the time limit is for that.
uint64_t NVCleanGPUClient::chanYield(Chan *c, bool fresh)
{
    const uint64_t kMs = 1000000ull, size = nvc_accel_chan_ctx_size(c->nv);
    if (!size) return ~0ull;
    int on = nvc_accel_chan_on_card(c->nv);
    if (on < 0) return mk_now_ns() + 10000 * kMs;       // a card that doesn't show when it is safe (Turing): the time limit alone
    if (!fresh && (on & 3) != 1) return mk_now_ns() + 50 * kMs;   // it only waits for another's job, or nobody waits for its
    Bo *b = nullptr;
    Cost tables = rangeCost(0, size, false);
    const uint64_t later = fresh ? 0 : mk_now_ns() + 10000 * kMs;      // none from the start: they may come as before
    if (!takeCost(account, tables)) return later;
    if (boMake(size, 4096, 0, AGPU_BO_DOMAIN_VRAM | (fresh ? 0 : AGPU_BO_DOMAIN_GART), &b)) { giveCost(account, tables); return later; }
    b->cost.system += tables.system;
    b->cost.video += tables.video;
    // Only between two jobs: off the runlist its next one doesn't start
    bool quiet = false;
    int e = nvc_accel_chan_run(c->nv, 0);
    const uint64_t until = mk_now_ns() + nvc_accel_limit_ms() * kMs;
    while (!e && !closing && !c->gone && !nvc_accel_chan_error(c->nv)) {
        if ((quiet = !nvc_accel_chan_on_card(c->nv)) || mk_now_ns() >= until) break;
        IOSleep(2);         // each look takes RM's locks
    }
    IOLockLock(lock);
    if (!e) e = quiet && !closing && !c->gone ? nvc_accel_chan_bind(conn, c->nv, b->nv) : AGPU_EBUSY;
    IOLockUnlock(lock);
    // on again whatever happened: what it has queued must run, also for a program that ends
    for (int i = 0; i < 100 && nvc_accel_chan_run(c->nv, 1) && !nvc_accel_chan_error(c->nv); i++) IOSleep(10);
    if (!e) { c->yields = b; return ~0ull; }
    boFree(conn, b);
    return mk_now_ns() + 1000 * kMs;
}

void yieldThread(void *p)
{
    Chan *c = (Chan *)p;
    const uint64_t next = c->client->chanYield(c, false);
    IOLockLock(pollLock);
    c->yieldNext = next;
    c->yielding = false;
    IOLockWakeup(pollLock, &c->yielding, false);
    IOLockUnlock(pollLock);     // from here it may be gone
}

// Work still out finishes first (bounded); a channel that does not finish is killed with its RM objects.
void NVCleanGPUClient::chanDestroy(Chan *c)
{
    c->gone = true;             // chanYield stops at it
    pollLeave(c);
    bool stuck = false;
    if (c->off && !closing) nvc_accel_chan_run(c->nv, 1);       // what it has queued still runs; a program that ends has no use for it
    if (c->submitted && !c->lost && !(c->off && closing)) {
        gsync_fence_complete(c->fence, nvc_accel_chan_completed(c->nv));
        // a program that ends: a second for all its channels, not five for each. Asked anew each time: teardown waits for a CHANNEL_FREE that
        // began before it
        const uint64_t from = mk_now_ns();
        auto until = [&] { return closing && nvc_accel_rule(NVC_RULE_CLOSE) ? closeBy : from + 5000000000ull; };
        while (nvc_accel_chan_completed(c->nv) < c->submitted && !nvc_accel_chan_error(c->nv) && mk_now_ns() < until()) IOSleep(1);
        const bool failed = nvc_accel_chan_error(c->nv);
        stuck = !failed && nvc_accel_chan_completed(c->nv) < c->submitted;
        // stuck: a program that ends before the card's own limit is up pays too, or it could start such a job, end, and come back for
        // ever. Only if it is the one on the card while WindowServer waits (holder, pollRemove); where that can't be seen, if the card has
        // finished nobody's job meanwhile and no other program had one out: else it may be one that only waited
        bool blind = stuck && nvc_accel_chan_on_card(c->nv) < 0;
        IOLockLock(pollLock);
        for (Chan *x = liveChans; x; x = x->nextLive) if (x != c && x->uid != kWindowServer && workOut(x)) blind = false;
        if (failed && !c->lost && nvc_accel_chan_timed_out(c->nv)) { c->lost = true; chargeEndedLocked(c, nvc_accel_chan_completed(c->nv)); }      // else the poller has seen it
        else if (blind && !c->paid && wsBusyAt > from && cardAt < from) { c->paid = true; c->paidJob = nvc_accel_chan_completed(c->nv) + 1; chargeLocked(c, mk_now_ns() - from); }
        IOLockUnlock(pollLock);
        gsync_fence_complete(c->fence, nvc_accel_chan_completed(c->nv));      // what ended meanwhile is reached, whatever becomes of the rest
    }
    const bool held = pollRemove(c);
    if (workLog() && c->id) chanTell(c, nvc_accel_chan_completed(c->nv), ", closed");
    if (stuck) { IOLockLock(pollLock); killing++; IOLockUnlock(pollLock); }
    IOLockLock(lock);
    if (nvc_accel_chan_error(c->nv)) dump(c, "killed");
    else if (nvc_accel_chan_completed(c->nv) < c->submitted) dump(c, "freed with work still out");
    nvc_accel_chan_free(conn, c->nv);
    IOLockUnlock(lock);
    if (stuck) {
        IOLockLock(pollLock);
        killing--;
        killedAt = mk_now_ns();
        if (held || !nvc_accel_shows_jobs()) cardAt = killedAt;     // what the card does from here on is somebody else's time
        IOLockUnlock(pollLock);
    }
    if (c->yields) boFree(conn, c->yields);
    gsync_fence_ctx_destroy(c->fence);
    IOLockFree(c->lock);
    IOFree(c, sizeof(*c));
    chanCostBack(account);
}

IOReturn NVCleanGPUClient::chanFree(uint64_t h)
{
    IOLockLock(lock);
    Chan *c = chans.take(h);
    bool now = c && !c->users;
    if (c) c->gone = true;
    IOLockUnlock(lock);
    if (!c) return kIOReturnNotFound;
    if (now) chanDestroy(c);    // else another thread is in EXEC on it, maybe asleep in a wait: chanDrop frees it
    return kIOReturnSuccess;
}

// the end of an EXEC's hold on its channel
void NVCleanGPUClient::chanDrop(Chan *c)
{
    IOLockLock(lock);
    bool last = !--c->users && c->gone;
    IOLockUnlock(lock);
    if (last) chanDestroy(c);
}

IOReturn NVCleanGPUClient::exec(const agpu_exec *e)
{
    if (e->push_count > kPushMax || e->wait_count > kSyncMax || e->sig_count > kSyncMax) return kIOReturnBadArgument;
    IOReturn rc;
    IOLockLock(lock);
    Chan *c = chans.get(e->channel);
    if (c) c->users++;
    IOLockUnlock(lock);         // another thread's CHANNEL_FREE leaves it to chanDrop
    if (!c) return kIOReturnNotFound;
    rc = execOn(c, e);
    chanDrop(c);
    return rc;
}

IOReturn NVCleanGPUClient::execOn(Chan *c, const agpu_exec *e)
{
    SyncRefs wait, sig;
    agpu_exec_push *push = nullptr;
    IOReturn rc = kIOReturnSuccess;
    uint64_t seq = 0;
    if (c->lost || nvc_accel_chan_error(c->nv)) return kIOReturnNoDevice;
    if (c->uid != kWindowServer && programOut(c->program)) return kIOReturnNoDevice;      // the channels it had left end here
    if (e->push_count) {
        push = IONew(agpu_exec_push, e->push_count);
        if (!push) return kIOReturnNoMemory;
        if (copyin((user_addr_t)e->push_ptr, push, e->push_count * sizeof(*push))) { IODelete(push, agpu_exec_push, e->push_count); return kIOReturnBadArgument; }
        for (uint32_t i = 0; i < e->push_count; i++)
            if ((push[i].va | push[i].va_len) & 3 || !push[i].va_len || push[i].va_len >= (1u << 23)) rc = kIOReturnBadArgument;
    }
    if (!rc && !(rc = getSyncs(e->wait_ptr, e->wait_count, &wait)) && (rc = getSyncs(e->sig_ptr, e->sig_count, &sig))) wait.drop();
    if (rc) { if (push) IODelete(push, agpu_exec_push, e->push_count); return rc; }

    // Waits: every fence a wait names exists already (NVK's submit thread holds back waits for unsubmitted points),
    // so this sleeps at most until earlier GPU work completes. Version 1 waits on the CPU; GPU semaphore acquires for
    // waits on this device's own channels come later without a change to the interface.
    const uint64_t t0 = mk_now_ns();
    if (wait.n) rc = waitWork(&wait);
    const uint64_t t1 = mk_now_ns();
    if (!rc && c->gone) rc = kIOReturnNoDevice;
    if (!rc) {
        IOLockLock(c->lock);
        // room in the ring: one entry per push plus the kernel's completion entry; and not too many points to signal behind it
        while (!rc && (nvc_accel_chan_room(c->nv) < e->push_count + 2 || gsync_fence_pending(c->fence) + sig.n > kPendingMax)) {
            if (nvc_accel_chan_error(c->nv) || closing || c->gone) { rc = kIOReturnNoDevice; break; }
            IOLockUnlock(c->lock);
            // A millisecond. A program that is killed gets out here. NVK doesn't ask again after EINTR, so a signal alone ends only a
            // wait that is long beyond everything a ring that moves needs.
            if (gsync_fence_wait(c->fence, UINT64_MAX, 1000000) == kIOReturnAborted && !gsync_fence_is_lost(c->fence)) {
                if (mk_now_ns() - t1 > 2000000000ull) rc = kIOReturnAborted;
                else IOSleep(1);
            }
            IOLockLock(c->lock);
        }
        if (!rc) {
            int err = nvc_accel_chan_push(c->nv, push, e->push_count, &seq);
            if (err) rc = toIOReturn(err);
            else c->submitted = seq;
        }
        IOLockUnlock(c->lock);
    }
    if (!rc) {
        for (uint32_t i = 0; i < sig.n; i++) if (!gsync_bind(sig.s[i], sig.p[i].value, c->fence, seq)) {     // no memory: then this call waits for the work
            gsync_fence_wait(c->fence, seq, UINT64_MAX);
            gsync_signal(sig.s[i], sig.p[i].value);
        }
        pollKick(c, t1, t1 - t0);
    }
    wait.drop();
    sig.drop();
    if (push) IODelete(push, agpu_exec_push, e->push_count);
    return rc;
}

// ---- dispatch ----------------------------------------------------------------------------------------------------------
// Structures may grow at their end in a minor version: a caller's shorter structure is taken with the rest zero, a
// longer one is refused. (Every structure here is in its first version: exactly its size.)
template <typename T> static bool fits(uint32_t len) { return len == sizeof(T); }

IOReturn NVCleanGPUClient::dispatch(uint32_t sel, IOExternalMethodArguments *a)
{
    const uint64_t *in = a->scalarInput;
    uint64_t *out = a->scalarOutput;
    uint32_t nin = a->scalarInputCount, nout = a->scalarOutputCount;
    const void *sin = a->structureInput;
    uint32_t sinLen = a->structureInputSize;
    void *sout = a->structureOutput;
    uint32_t soutLen = a->structureOutputSize;
    if (a->structureInputDescriptor || a->structureOutputDescriptor) return kIOReturnBadArgument;
    // without an RM connection (nvc_mock) only parameters, sync objects and taking the desktop off the card
    if (!conn && sel != AGPU_GETPARAM && !(sel >= AGPU_SYNC_CREATE && sel <= AGPU_SYNC_WAIT) &&
        !(sel >= AGPU_SYNC_TRANSFER && sel <= AGPU_SYNC_IMPORT) && sel != AGPU_SURFACE_WRITE_FENCE && sel != AGPU_METAL_OFF)
        return kIOReturnNoDevice;

    switch (sel) {
    case AGPU_GETPARAM:
        if (nin != 1 || nout != 1) return kIOReturnBadArgument;
        return getParam(in[0], &out[0]);
    case AGPU_DEVICE_INFO:
        if (!sout || !fits<agpu_device_info>(soutLen)) return kIOReturnBadArgument;
        return toIOReturn(nvc_accel_device_info(conn, (agpu_device_info *)sout));
    case AGPU_CLASS_LIST: {
        uint32_t n = 0;
        if (nin != 1 || !sout || soutLen % 4) return kIOReturnBadArgument;
        IOReturn rc = toIOReturn(nvc_accel_class_list(conn, (uint32_t)in[0], (uint32_t *)sout, soutLen / 4, &n));
        a->structureOutputSize = n * 4;
        return rc;
    }
    case AGPU_GET_ZCULL_INFO:
        if (!sout || !fits<agpu_zcull_info>(soutLen)) return kIOReturnBadArgument;
        return toIOReturn(nvc_accel_zcull_info(conn, (agpu_zcull_info *)sout));
    case AGPU_SYNC_CREATE: {
        if (nin != 1 || nout != 1) return kIOReturnBadArgument;
        GSync *s = newSync(in[0]);
        if (!s) return kIOReturnNoResources;
        IOLockLock(lock);
        uint32_t h = syncs.put(s, account);
        IOLockUnlock(lock);
        if (!h) { gsync_unref(s); return kIOReturnNoResources; }
        out[0] = h;
        return kIOReturnSuccess;
    }
    case AGPU_SYNC_DESTROY: {
        if (nin != 1) return kIOReturnBadArgument;
        IOLockLock(lock);
        GSync *s = syncs.take(in[0]);
        IOLockUnlock(lock);
        if (!s) return kIOReturnNotFound;
        gsync_unref(s);
        return kIOReturnSuccess;
    }
    case AGPU_SYNC_SIGNAL:
    case AGPU_SYNC_RESET:
    case AGPU_SYNC_QUERY: {
        uint32_t esz = sel == AGPU_SYNC_SIGNAL ? sizeof(agpu_sync_point) : 4, n = sinLen / esz;
        if (!sinLen || sinLen % esz || n > kSyncMax) return kIOReturnBadArgument;
        if (sel == AGPU_SYNC_QUERY && (!sout || soutLen != n * 8)) return kIOReturnBadArgument;
        return syncMany(sel, sin, n, (uint64_t *)sout);
    }
    case AGPU_SYNC_WAIT: {
        if (sinLen < sizeof(agpu_sync_wait) || nout != 1) return kIOReturnBadArgument;
        const agpu_sync_wait *w = (const agpu_sync_wait *)sin;
        if (w->count > kSyncMax || sinLen != sizeof *w + w->count * sizeof(agpu_sync_point) ||
            (w->flags & ~(AGPU_SYNC_WAIT_ALL | AGPU_SYNC_WAIT_SUBMITTED)))
            return kIOReturnBadArgument;
        out[0] = 0;
        return syncWait(w, (const agpu_sync_point *)(w + 1), &out[0]);
    }
    case AGPU_SYNC_TRANSFER:
        if (!fits<agpu_sync_transfer>(sinLen)) return kIOReturnBadArgument;
        return syncTransfer((const agpu_sync_transfer *)sin);
    case AGPU_SYNC_EXPORT:
        if (nin != 1 || !sout || !fits<agpu_token>(soutLen)) return kIOReturnBadArgument;
        return syncExport(in[0], (agpu_token *)sout);
    case AGPU_SYNC_IMPORT:
        if (!fits<agpu_token>(sinLen) || nout != 1) return kIOReturnBadArgument;
        return syncImport((const agpu_token *)sin, &out[0]);
    case AGPU_VM_INIT:
        if (!fits<agpu_vm_init>(sinLen)) return kIOReturnBadArgument;
        return vmInit((const agpu_vm_init *)sin);
    case AGPU_VM_BIND:
        if (!fits<agpu_vm_bind>(sinLen)) return kIOReturnBadArgument;
        return vmBind((const agpu_vm_bind *)sin);
    case AGPU_BO_NEW:
        if (!fits<agpu_bo_new>(sinLen) || !sout || !fits<agpu_bo_new>(soutLen)) return kIOReturnBadArgument;
        memcpy(sout, sin, sizeof(agpu_bo_new));
        return boNew((agpu_bo_new *)sout);
    case AGPU_BO_INFO:
        if (nin != 1 || !sout || !fits<agpu_bo_info>(soutLen)) return kIOReturnBadArgument;
        return boInfo(in[0], (agpu_bo_info *)sout);
    case AGPU_BO_CLOSE:
        if (nin != 1) return kIOReturnBadArgument;
        return boClose(in[0]);
    case AGPU_BO_CPU_PREP:
        // VM_BIND model: the kernel does not know which BOs a job uses (as nouveau with VM_BIND). Nothing to wait for.
        if (nin != 2) return kIOReturnBadArgument;
        IOLockLock(lock);
        nin = bos.get(in[0]) != nullptr;
        IOLockUnlock(lock);
        return nin ? kIOReturnSuccess : kIOReturnNotFound;
    case AGPU_CHANNEL_ALLOC:
        if (!fits<agpu_channel_alloc>(sinLen) || !sout || !fits<agpu_channel_alloc>(soutLen)) return kIOReturnBadArgument;
        memcpy(sout, sin, sizeof(agpu_channel_alloc));
        return chanAlloc((agpu_channel_alloc *)sout);
    case AGPU_CHANNEL_FREE:
        if (nin != 1) return kIOReturnBadArgument;
        return chanFree(in[0]);
    case AGPU_EXEC:
        if (!fits<agpu_exec>(sinLen)) return kIOReturnBadArgument;
        return exec((const agpu_exec *)sin);
    case AGPU_SURFACE_WRITE_FENCE:
        if (!sinLen || sinLen % sizeof(agpu_surface_write_fence) || sinLen / sizeof(agpu_surface_write_fence) > kSyncMax)
            return kIOReturnBadArgument;
        return surfaceWriteFence((const agpu_surface_write_fence *)sin, sinLen / sizeof(agpu_surface_write_fence));
    case AGPU_SURFACE_TWIN:
        if (!fits<agpu_surface_twin>(sinLen) || nout != 1) return kIOReturnBadArgument;
        return surfaceTwin((const agpu_surface_twin *)sin, &out[0]);
#ifdef AGPU_USER_MEMORY
    case AGPU_BO_FROM_USER:
        if (!fits<agpu_bo_from_user>(sinLen) || !sout || !fits<agpu_bo_info>(soutLen)) return kIOReturnBadArgument;
        return boFromUser((const agpu_bo_from_user *)sin, (agpu_bo_info *)sout);
#endif
    case AGPU_METAL_OFF: {
        const uid_t uid = kauth_cred_getuid(kauth_cred_get());
        if (nin != 1 || nout != 1 || in[0] > AGPU_METAL_NO_ANSWER) return kIOReturnBadArgument;
        if (uid != kWindowServer) return kIOReturnNotPrivileged;        // the desktop's own word; another program that finds no device says nothing about it
        bool did = false;
        const IOReturn rc = nvc_metal_off(in[0] == AGPU_METAL_NO_ANSWER, &did);
        out[0] = did;
        return rc;
    }
#ifndef AGPU_USER_MEMORY
    case AGPU_BO_FROM_USER:
#endif
    case AGPU_BO_EXPORT:
    case AGPU_BO_IMPORT:
    case AGPU_BO_FROM_IOSURFACE:
        return kIOReturnUnsupported;   // feature bits off in this driver
    default:
        return kIOReturnBadArgument;
    }
}

// IOKit passes an input structure of more than 4096 bytes as a descriptor of the caller's memory: 256 points to wait for
// or 256 surface fences are such. Nothing this interface takes is larger than kLargeMax.
IOReturn NVCleanGPUClient::dispatchLarge(uint32_t sel, IOExternalMethodArguments *a)
{
    const uint64_t kLargeMax = kSyncMax * sizeof(agpu_surface_write_fence);
    IOMemoryDescriptor *d = a->structureInputDescriptor;
    uint64_t n = d->getLength();
    if (!n || n > kLargeMax) return kIOReturnBadArgument;
    void *buf = IOMalloc(n);
    if (!buf) return kIOReturnNoMemory;
    IOReturn rc = d->prepare();
    if (!rc) {
        if (d->readBytes(0, buf, n) != n) rc = kIOReturnBadArgument;
        d->complete();
    }
    if (!rc) {
        a->structureInput = buf; a->structureInputSize = (uint32_t)n; a->structureInputDescriptor = nullptr;
        rc = dispatch(sel, a);
        a->structureInput = nullptr; a->structureInputSize = 0; a->structureInputDescriptor = d;    // IOKit releases it
    }
    IOFree(buf, n);
    return rc;
}

// nvc_clientlog=1: the first calls of each kind on a connection in the kernel log (the serial port, with serial=3) as they
// start and end, then only those that fail, with the kernel stack each left unused. Calls that only wait or ask are
// left out. After a panic the last line names the call.
static const char *callName(uint32_t sel)
{
    switch (sel) {
    case AGPU_DEVICE_INFO: return "DEVICE_INFO";
    case AGPU_CLASS_LIST: return "CLASS_LIST";
    case AGPU_VM_INIT: return "VM_INIT";
    case AGPU_VM_BIND: return "VM_BIND";
    case AGPU_BO_NEW: return "BO_NEW";
    case AGPU_BO_CLOSE: return "BO_CLOSE";
    case AGPU_CHANNEL_ALLOC: return "CHANNEL_ALLOC";
    case AGPU_CHANNEL_FREE: return "CHANNEL_FREE";
    case AGPU_EXEC: return "EXEC";
    default: return nullptr;
    }
}

IOReturn NVCleanGPUClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                          OSObject *, void *)
{
    if (selector >= AGPU_SELECTOR_LIMIT) return kIOReturnBadArgument;
    IOLockLock(lock);
    if (closing) { IOLockUnlock(lock); return kIOReturnNotAttached; }
    active++;
    uint32_t nth = ++calls[selector];
    IOLockUnlock(lock);
    const char *name = clientLog() ? callName(selector) : nullptr;
    bool tell = name && nth <= 8;
    if (tell) { mk_log("client: %s %u", name, nth); mk_stack_mark(); }
    IOReturn rc = args->structureInputDescriptor ? dispatchLarge(selector, args) : dispatch(selector, args);
    if (tell) { uint32_t left = mk_stack_low(); mk_log("client: %s %u -> 0x%x, %u bytes of stack never used", name, nth, rc, left); }
    else if (name && rc) mk_log("client: %s %u -> 0x%x", name, nth, rc);
    IOLockLock(lock);
    if (!--active && closing) IOLockWakeup(lock, &active, false);
    IOLockUnlock(lock);
    return rc;
}

// Channels first (their work finishes or is killed), then the VA space's bindings, BOs and syncs, then the RM client.
// Before anything else the driver hears that nobody waits for the results any more: a VM_BIND can hold the lock until the program's work has ended.
// So `closing` is set without the lock. Whoever saw it false under the lock counts in `active` or is done when teardown has had the lock below;
// conn and the tables go only after that.
void NVCleanGPUClient::teardown()
{
    if (closing) return;
    closeBy = mk_now_ns() + 1000000000ull;
    if (__atomic_exchange_n(&closing, true, __ATOMIC_SEQ_CST)) return;
#ifdef AGPU_LEAVES
    if (conn) nvc_accel_leave(conn);
#endif
    if (clientLog()) mk_log("client: closing");
    IOLockLock(clientsLock);        // from here no twin call finds this connection
    for (NVCleanGPUClient **pp = &openClients; *pp; pp = &(*pp)->nextClient)
        if (*pp == this) { *pp = nextClient; break; }
    while (pins) IOLockSleep(clientsLock, &pins, THREAD_UNINT);
    IOLockUnlock(clientsLock);
    if (drew) scan_twin_gone(task);
    gsync_kick(&closing);
    IOLockLock(lock);
    while (active) IOLockSleep(lock, &active, THREAD_UNINT);
    IOLockUnlock(lock);
    for (uint32_t i = 0; i < chans.cap; i++) if (Chan *c = chans.take(i + 1)) chanDestroy(c);
    while (nbinds) {
        Bind b = binds[--nbinds];
        nvc_accel_unmap(conn, b.va, b.size);
        giveCost(account, rangeCost(b.va, b.size, false));
        if (!--b.bo->binds && b.bo->closed) boFree(conn, b.bo);
    }
    for (uint32_t i = 0; i < bos.cap; i++) if (Bo *b = bos.take(i + 1)) boFree(conn, b);
    sfr_drop_owner(sfrOwner);
    for (uint32_t i = 0; i < syncs.cap; i++) if (GSync *s = syncs.take(i + 1)) gsync_unref(s);
    if (conn) { nvc_accel_close(conn); conn = nullptr; }
    if (account) giveCost(account, sparse);
    if (clientLog()) mk_log("client: closed");
}

IOReturn NVCleanGPUClient::clientClose()
{
    teardown();
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}

void NVCleanGPUClient::free()
{
    if (lock && !closing) teardown();
    chans.destroy(account); bos.destroy(account); syncs.destroy(account);
    if (binds) IODelete(binds, Bind, bindCap);
    if (account) glimit_close(account);
    if (lock) IOLockFree(lock);
    if (task) task_deallocate(task);
    IOUserClient::free();
}
