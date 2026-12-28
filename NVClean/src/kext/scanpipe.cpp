// scanpipe.cpp: copies the accelerator's frames onto the lit surface (scanpipe.h), on a thread of its own.
//
// The accelerator hands a frame over inside the family's transaction handling, where nothing may wait. The frame's
// content may still be on its way from the GPU: the surface fence registry (surffence.h) knows which writes are to be
// waited for, so the waiting and the copy happen here. The copy is the processor's, through BAR1 (write-combined),
// or with nvc_pipecopy=1 the card's (cardcopy.cpp).
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "../mk.h"
#include "../accel.h"
#include "kext.h"
#include "scanpipe.h"
#include "scanq.h"
#include "scanflip.h"
#include "cardcopy.h"
#include "surffence.h"
#include "bootpic.h"
#include "../../../AnathemaFB/AnaBusyMarks.h"

// At 60 Hz three frames. A writer that has not finished by then is not waited for again for a while (sfr_penalize), so
// one that never signals cannot stop the desktop.
static const uint64_t kHoldNs = 60000000000ULL;     // a screen that stays black longer is meant to be
static const uint64_t kFenceWaitNs = 50000000ULL, kSayNs = 10000000000ULL;

struct ScanFrame {
    AnaScanoutFrame f;                                  // f.surface is retained
    SfrSnapshot fence;
};

struct ScanPipe {
    int head;                                           // the screen, nvc_head_*
    char who[16];                                       // in front of its lines in the log: "", "screen 1: "
    IOLock *lock;
    uint8_t *va;
    uint32_t w, h, pitch;
    ScanQ<ScanFrame> q;
    ScanFrame cur;                                      // the copy thread's
    AnaScanoutEventFn *fn;
    void *arg;
    uint32_t calling;                                   // event calls under way
    bool quit, ended;
    bool log;                                           // nvc_pipelog=1
    // since the last summary in the log
    uint64_t saidAt, copied, dropped, waited, gaveUp, copyNs, copyMaxNs, waitNs;
    // mapNs: the part of the copy that maps the surface's pages. restNs: from a finished frame to the next one handed over,
    // i.e. WindowServer's own work, its drawing on the card and the wait for the vertical blank
    uint64_t mapNs, restNs, rests, finishedAt;
    uint64_t refused;
    ScanLate late;
    const char *doing;                  // what the copy thread is at, since when; for the log
    uint64_t doingAt;
    CardCopy *card;                                     // the copy thread's; nvc_pipecopy
    uint64_t shownAll;                                  // atomic: scan_shown takes no lock
    bool dark;                                          // nvc_accel_fault=1, a test: no picture ever comes
    bool cardAsked;
    uint64_t second;                    // offset of the second lit surface; 0: there is none
    bool near;                          // the processor can reach that one too (nvc_head_second_near)
    bool saidFirst, saidBad;
    bool goHome, home;                  // scan_home, scan_rest: asked for, and done (atSecond says how it went)
    bool over;                          // scan_home: for good
    bool atSecond;                      // which is shown; pictures are made in the other one
    ScanFlip flip;
    uint64_t asks, askedAgain;          // flips asked for again on a quiet desktop: since the last frame, since the start
    uint64_t flips, blankNs, blankMaxNs;
    // WindowServer's first frames are black, for up to 10 s before its login screen (seen: RTX 3070): until one shows something
    // they are made, counted and answered as ever, but the surface with the picture from the start stays on the screen
    bool begun;                         // the copy thread sets it once, scan_begun looks from others: atomic
    uint64_t heldSince, held;
    uint64_t byCard, byTwin, kept;      // kept: frames not shown because their pages were stale
    uint64_t borrowed;                  // twins taken over from another screen's pipe
    uint32_t cant;                      // the surface whose twin could not be: its owner is told that no screen shows it (twinLocked)
    struct { uint32_t sid; uint64_t at; } shown[8];     // the surfaces shown last
    AnaBusyMarks busy;                  // the server's command buffers that still draw into surfaces (AGPU_TWIN_BUSY)
};

// Calls about twins come from the GPU's connections, which know nothing of the framebuffer's life: they hold pipeLock from
// looking at these two to the end, and scan_destroy takes its pipe away under it. Made once and kept. Order: pipeLock, a pipe's, a card copy's.
static IOLock *pipeLock;
static bool pipeLockMade(void)
{
    if (pipeLock) return true;
    IOLock *l = IOLockAlloc();
    if (l && !__sync_bool_compare_and_swap(&pipeLock, (IOLock *)nullptr, l)) IOLockFree(l);
    return pipeLock != nullptr;
}
static ScanPipe *pipes[SCAN_PIPES];                     // by screen
static task_t theServer;                                // referenced: no later task has its address

static void drop(ScanFrame *f)
{
    sfr_release(&f->fence);
    OSSafeReleaseNULL(f->f.surface);
}

// Tells the accelerator. Not under the lock: it may ask done() at once.
static void tell(ScanPipe *p, uint64_t seq)
{
    IOLockLock(p->lock);
    AnaScanoutEventFn *fn = p->fn;
    void *arg = p->arg;
    if (fn) p->calling++;
    IOLockUnlock(p->lock);
    if (!fn) return;
    fn(arg, kAnaScanoutEventFrameDone, seq);
    IOLockLock(p->lock);
    if (!--p->calling) IOLockWakeup(p->lock, &p->calling, false);
    IOLockUnlock(p->lock);
}

// Asked for and not reported: either surface may be on the screen.
static bool flipOpen(ScanPipe *p) { return p->second && nvc_head_flip_pending(p->head) == 1; }

// Waits until the last flip has happened, 100 ms at most. 1: it has not, 0: it has, -1: there is no second surface.
static int blank(ScanPipe *p, uint64_t *took)
{
    const uint64_t t0 = mk_now_ns();
    int pending;
    while ((pending = nvc_head_flip_pending(p->head)) == 1 && mk_now_ns() - t0 < kFlipWaitNs) IOSleep(1);
    const uint64_t t = *took = mk_now_ns() - t0;
    p->blankNs += t;
    if (t > p->blankMaxNs) p->blankMaxNs = t;
    return pending;
}

// The other surface is free as soon as the last flip has happened. true: make the picture there.
static bool hiddenFree(ScanPipe *p, uint64_t *took)
{
    const uint64_t t0 = mk_now_ns();
    const bool rested = p->flip.resting;
    bool forget;
    if (!p->flip.use(t0, nvc_head_flip_pending(p->head), &forget)) return false;
    if (forget) nvc_head_flip_forget(p->head);
    if (rested && p->flip.resumed == 1)
        mk_log("%sdisplay pipe: pictures are made in the surface that is not shown again after %llu ms%s", p->who, (t0 - p->flip.since) / 1000000, forget ? " (the late flip was never reported)" : "");
    const int pending = blank(p, took);
    if (pending == 1) {
        p->flip.hold(mk_now_ns(), false);
        if (p->flip.late == 1) mk_log("%sdisplay pipe: flip did not happen in %llu ms: the pictures go into the surface it shows for a while (counted from now on)", p->who, kFlipWaitNs / 1000000);
    }
    return !pending;
}

// What does not fit is cut, what the frame does not cover is black.
// The surface is mapped a window at a time: its pages are mapped by WindowServer already, and every further mapping of a
// page takes an entry from a small reserve of the kernel (nvos/nv.c, nv_alloc_pages). A whole 2560x1440 frame would take
// 3600 of the about 4000 a machine with 4 GB has; a window takes 257 at most and gives them back.
static bool copy(ScanPipe *p, const AnaScanoutFrame &f, uint64_t to)
{
    const uint64_t size = f.md->getLength(), max = 1024 * 1024;
    const uint32_t px = f.w < p->w ? f.w : p->w;
    uint32_t rows = f.mdOffset < size ? scan_rows(px, f.h, f.stride, size - f.mdOffset) : 0;
    if (rows > p->h) rows = p->h;
    if (!rows) return false;
    const bool ten = scan_ten(f.format), wired = f.md->prepare() == kIOReturnSuccess;
    for (uint32_t y = 0; y < rows;) {
        uint64_t start, len;
        const uint64_t off = f.mdOffset + (uint64_t)y * f.stride;
        const uint32_t n = scan_window(off, px, f.stride, rows - y, max, &start, &len);
        const uint64_t t0 = mk_now_ns();
        // kIOMapPrefault: the pages (wired for it) are entered with the mapping, not one by one by a page fault in the copy
        const IOOptionBits opt = kIOMapAnywhere | kIOMapReadOnly | kIOMapUnique;
        IOMemoryMap *map = wired ? f.md->createMappingInTask(kernel_task, 0, opt | kIOMapPrefault, start, len) : nullptr;
        if (!map) map = f.md->createMappingInTask(kernel_task, 0, opt, start, len);
        if (!map) {
            if (wired) f.md->complete();
            return false;
        }
        const uint64_t t1 = mk_now_ns();
        const uint8_t *src = (const uint8_t *)map->getVirtualAddress() + (off - start);
        for (uint32_t k = 0; k < n; k++, y++) {
            uint8_t *out = p->va + to + (size_t)y * p->pitch;
            scan_line((uint32_t *)out, (const uint32_t *)(src + (size_t)k * f.stride), px, ten);
            if (px < p->w) bzero(out + (size_t)px * 4, (size_t)(p->w - px) * 4);
        }
        const uint64_t t2 = mk_now_ns();
        map->release();
        p->mapNs += t1 - t0 + (mk_now_ns() - t2);
    }
    if (wired) f.md->complete();
    for (uint32_t y = rows; y < p->h; y++) bzero(p->va + to + (size_t)y * p->pitch, (size_t)p->w * 4);
    __asm__ volatile("sfence" ::: "memory");
    return true;
}

// The picture by the processor. Where the second surface is out of its reach the first one gets it and is shown, whichever was before: nobody
// sees more of that than a picture that comes from top to bottom.
static bool copyShown(ScanPipe *p, const AnaScanoutFrame &f, uint64_t shown, uint64_t other)
{
    if (!p->second || p->near) return copy(p, f, shown) && (!flipOpen(p) || copy(p, f, other));
    if (!copy(p, f, 0)) return false;
    if (!p->atSecond) return true;
    uint64_t t;
    blank(p, &t);
    if (nvc_head_flip(p->head, 0)) return false;
    p->atSecond = false;
    return true;
}

// With several screens a surface may come to one that has not shown it lately, while its picture is in a twin (AGPU_TWIN_SET) that only the
// others know: windows moved to another screen take none along, a mirrored desktop does. 0: no twin anywhere else, 1: this pipe has it now too,
// -1: it can't have it, so the surface's pages are older than the picture.
static int borrow(ScanPipe *p, uint32_t sid)
{
    int r = 0;
    IOLockLock(pipeLock);
    for (ScanPipe *o : pipes) {
        if (!o || o == p || r) continue;
        IOLockLock(o->lock);
        CardCopy *from = o->card;
        IOLockUnlock(o->lock);
        // the first look without the other copy's lock: it is held for a whole copy
        if (!from || !card_twin_known(from, sid) || !card_twin_stale(from, sid)) continue;
        r = p->card && !card_copy_dead(p->card) && !card_twin_share(p->card, from, sid) ? 1 : -1;
        IOLockLock(p->lock);
        p->cant = r < 0 ? sid : 0;
        IOLockUnlock(p->lock);
    }
    IOLockUnlock(pipeLock);
    return r;
}

static void doing(ScanPipe *p, const char *what)
{
    __atomic_store_n(&p->doingAt, mk_now_ns(), __ATOMIC_RELAXED);
    __atomic_store_n(&p->doing, what, __ATOMIC_RELAXED);
}

static void say(ScanPipe *p, uint64_t now)              // under the lock
{
    if (!p->copied || now - p->saidAt < kSayNs) return;
    // only when asked for: the copy thread waits while a line goes out, on a serial port 87 us a character
    const bool log = p->log;
    if (log) mk_log("%sdisplay pipe: %llu frames in %llu ms, copy %llu us (worst %llu), %llu waited for the GPU (%llu us each), "
           "%llu not waited for any longer, %llu replaced by a newer one; mapping %llu us of the copy, %llu us from a shown "
           "frame to the next (%llu); %llu by the card, %llu of them from video memory", p->who, p->copied, (now - p->saidAt) / 1000000,
           p->copyNs / p->copied / 1000, p->copyMaxNs / 1000, p->waited, p->waited ? p->waitNs / p->waited / 1000 : 0,
           p->gaveUp, p->dropped, p->mapNs / p->copied / 1000, p->rests ? p->restNs / p->rests / 1000 : 0, p->rests, p->byCard, p->byTwin);
    if (log && p->flips) mk_log("%sdisplay pipe: %llu flips, waited %llu us each for the one before (worst %llu); since the start %llu late, %llu refused, %llu never reported, %llu times resumed, %llu asked for again",
                         p->who, p->flips, p->blankNs / p->flips / 1000, p->blankMaxNs / 1000, p->flip.late, p->flip.refused, p->flip.lost, p->flip.resumed, p->askedAgain);
    p->flips = p->blankNs = p->blankMaxNs = 0;
    p->mapNs = p->restNs = p->rests = p->byCard = p->byTwin = 0;
    p->copied = p->dropped = p->waited = p->gaveUp = p->copyNs = p->copyMaxNs = p->waitNs = 0;
    p->saidAt = now;
}

static void worker(void *ctx)
{
    ScanPipe *p = (ScanPipe *)ctx;
    IOLockLock(p->lock);
    while (!p->quit) {
        if (p->goHome && !p->home) {
            IOLockUnlock(p->lock);
            uint64_t t;
            if (p->atSecond && p->flip.on) blank(p, &t);
            if ((p->atSecond || flipOpen(p)) && nvc_head_flip(p->head, 0) == 0) p->atSecond = false;
            IOLockLock(p->lock);
            p->home = p->goHome;                        // scan_resume may have been quicker: scan_rest had waited long enough
            IOLockWakeup(p->lock, &p->home, false);
            continue;
        }
        if (p->home && !p->over) { IOLockSleep(p->lock, &p->q, THREAD_UNINT); continue; }     // scan_rest: the newest frame waits
        if (!p->q.take(&p->cur)) {
            // The desktop may stay quiet from here: if the last picture's flip never happens, nobody would see that picture. Asked for again
            // after a second, three times at most
            uint64_t until;
            clock_interval_to_deadline(1000, 1000000, &until);
            if (p->home || p->asks == 3 || !flipOpen(p)) { IOLockSleep(p->lock, &p->q, THREAD_UNINT); continue; }
            if (IOLockSleepDeadline(p->lock, &p->q, until, THREAD_UNINT) != THREAD_TIMED_OUT || p->quit || p->goHome || !flipOpen(p)) continue;
            p->asks++;
            p->askedAgain++;
            IOLockUnlock(p->lock);
            nvc_head_flip_forget(p->head);
            nvc_head_flip(p->head, p->atSecond);
            IOLockLock(p->lock);
            continue;
        }
        p->asks = 0;
        const bool home = p->home;                      // a frame begun before scan_rest ends as it began
        IOLockUnlock(p->lock);
        ScanFrame &c = p->cur;
        const uint64_t t0 = mk_now_ns();
        doing(p, "waiting for its drawing");
        const bool wait = c.fence.n != 0, before = p->begun;
        bool gaveUp = false;
        if (wait && sfr_wait(&c.fence, kFenceWaitNs) != kIOReturnSuccess) {
            sfr_penalize(&c.fence, mk_now_ns());
            gaveUp = true;
        }
        const uint64_t t1 = mk_now_ns();
        doing(p, "copying it");
        if (!p->cardAsked && !home) {
            p->cardAsked = true;
            if (mk_boot_arg("nvc_pipecopy", 1) == 1) {
                CardCopy *cc = card_copy_create(p->head, p->w, p->h, p->pitch);
                p->second = cc ? nvc_head_second(p->head) : 0;
                p->near = nvc_head_second_near(p->head);
                p->flip.on = p->second != 0;
                if (p->flip.on) mk_log("%sdisplay pipe: pictures are made in the surface that is not shown%s", p->who, p->near ? "" : "; the second one is only for the card");
                IOLockLock(p->lock);
                p->card = cc;
                IOLockUnlock(p->lock);
            }
        }
        bool twin = false, unseen = false;
        uint64_t blanked = 0;
        const int lent = !home && (!p->card || !card_twin_stale(p->card, c.f.sid)) ? borrow(p, c.f.sid) : 0;
        if (lent > 0 && !p->borrowed++) mk_log("%sdisplay pipe: surface %u is on another screen too, from video memory there: here as well", p->who, c.f.sid);
        bool card = p->card && !home && c.f.w >= p->w && c.f.h >= p->h && !scan_ten(c.f.format) && !card_copy_dead(p->card);
        const uint64_t shown = p->atSecond ? p->second : 0, other = p->second - shown;     // the same without a second one: 0
        if (lent < 0) card = false;
        if (card) {
            const bool hidden = hiddenFree(p, &blanked);
            card = card_copy(p->card, c.f.sid, c.f.md, c.f.mdOffset, c.f.stride, hidden ? other : shown, &twin);
            // The flip to "shown" is late, and may never happen: until then the other one is on the screen. It gets the picture too, or the
            // screen would stand still
            if (card && !hidden && flipOpen(p)) card = card_copy(p->card, c.f.sid, c.f.md, c.f.mdOffset, c.f.stride, other, &twin);
            const PicScreen made = { (volatile uint32_t *)(p->va + (p->atSecond ? 0 : p->second)), p->pitch, p->w, p->h };
            // black or not can be told only where the processor sees it: the first picture in the other one is shown as it is
            unseen = hidden && !p->begun && !p->near && !p->atSecond;
            if (card && hidden && !p->begun && !unseen && picDark(made) && (!p->heldSince || t1 - p->heldSince < kHoldNs)) {
                if (!p->held++) p->heldSince = t1;
            } else if (card && hidden) {
                if (!unseen) __atomic_store_n(&p->begun, true, __ATOMIC_RELAXED);
                if (nvc_head_flip(p->head, !p->atSecond) == 0) {
                    p->atSecond = !p->atSecond;
                    p->flips++;
                } else {
                    p->flip.hold(mk_now_ns(), true);
                    if (p->flip.refused == 1) mk_log("%sdisplay pipe: flip refused: the pictures go into the surface that is shown for a while (counted from now on)", p->who);
                    card = card_copy(p->card, c.f.sid, c.f.md, c.f.mdOffset, c.f.stride, shown, &twin);
                }
            }
        }
        const bool stale = !card && (lent < 0 || (p->card && card_twin_stale(p->card, c.f.sid)));      // the last picture stays instead
        const bool ok = !p->dark && !home && (card || (!stale && copyShown(p, c.f, shown, other)));
        const uint64_t t2 = mk_now_ns();
        const bool hold = card && !p->begun && (p->held || unseen);
        uint64_t awayNs = 0;
        char who[96] = "";
        const uint64_t longNs = p->card ? card_copy_long(p->card, &awayNs, who, sizeof(who)) : 0;
        doing(p, "between two frames");
        if (ok && !hold && !p->begun) __atomic_store_n(&p->begun, true, __ATOMIC_RELAXED);
        drop(&c);
        IOLockLock(p->lock);
        const uint64_t seq = p->q.finish(), cameAt = p->q.copyAt;
        const bool late = p->late.show(t2 - cameAt), sayLate = late && p->late.say(t2);
        const ScanLate lates = p->late;
        const uint64_t dropped = p->dropped;
        p->finishedAt = t2;
        const bool sayFirst = ok && !hold && !p->saidFirst, sayBad = !ok && !stale && !p->saidBad, sayKept = stale && !p->kept;
        if (ok) {
            p->saidFirst |= !hold;
            p->copied++;
            __atomic_add_fetch(&p->shownAll, 1, __ATOMIC_RELAXED);
            p->byCard += card;
            p->byTwin += card && twin;
            const uint64_t took = t2 - t1 - blanked;
            p->copyNs += took;
            if (took > p->copyMaxNs) p->copyMaxNs = took;
        } else if (stale) {
            p->kept++;
        } else {
            p->saidBad = true;
        }
        if (wait) { p->waited++; p->waitNs += t1 - t0; }
        p->gaveUp += gaveUp;
        say(p, t2);
        IOLockUnlock(p->lock);
        if (p->begun && !before && !p->head) picture_over();
        if (p->begun && !before && p->held) mk_log("%sdisplay pipe: %llu black frames in %llu ms were not shown", p->who, p->held, (t1 - p->heldSince) / 1000000);
        if (sayFirst) mk_console("nvclean: %sthe first frame of the display pipe is on the screen (%llu us)", p->who, (t2 - t1) / 1000);
        if (sayBad) mk_log("%sdisplay pipe: frame %llu could not be read: not shown", p->who, seq);
        if (sayLate) {
            uint32_t gen, lanes;
            nvc_link_now(&gen, &lanes);
            mk_log("%sdisplay pipe: frame %llu came late, after %llu ms: %llu ms until the thread took it, %llu for its drawing, %llu for the flip before, %llu for the rest; "
                   "%s copy of %llu ms (its thread away for %llu at most; on the card: %s); link gen %u x%u",
                   p->who, seq, (t2 - cameAt) / 1000000, (t0 - cameAt) / 1000000, (t1 - t0) / 1000000, blanked / 1000000, (t2 - t1 - blanked) / 1000000,
                   card ? "the card's" : "no", longNs / 1000000, awayNs / 1000000, longNs ? who : "not asked", gen, lanes);
            mk_log("%sdisplay pipe: since the start %llu frames late, the worst %llu ms, %llu given up before they were shown; %llu replaced by a newer one since the last summary",
                   p->who, lates.shown, lates.worstNs / 1000000, lates.givenUp, dropped);
        }
        if (sayKept) mk_log("%sdisplay pipe: surface %u's pages are older than its picture: the last one stays on the screen", p->who, c.f.sid);
        tell(p, seq);
        IOLockLock(p->lock);
    }
    p->ended = true;
    IOLockWakeup(p->lock, &p->ended, false);
    IOLockUnlock(p->lock);
}

ScanPipe *scan_create(int head, void *va, uint32_t width, uint32_t height, uint32_t pitch)
{
    if (head < 0 || head >= SCAN_PIPES || !va || !width || !height || pitch < (uint64_t)width * 4) return nullptr;
    ScanPipe *p = (ScanPipe *)IOMallocZero(sizeof(ScanPipe));
    if (!p) return nullptr;
    p->head = head;
    if (head) snprintf(p->who, sizeof(p->who), "screen %d: ", head);
    p->va = (uint8_t *)va;
    p->w = width;
    p->h = height;
    p->pitch = pitch;
    p->dark = mk_boot_arg("nvc_accel_fault", 0) == 1;
    p->log = mk_boot_arg("nvc_pipelog", 0) != 0;
    p->saidAt = mk_now_ns();
    p->lock = IOLockAlloc();
    if (p->lock && pipeLockMade() && mk_thread_start(worker, p) == 0) {
        IOLockLock(pipeLock);
        pipes[head] = p;
        IOLockUnlock(pipeLock);
        return p;
    }
    if (p->lock) IOLockFree(p->lock);
    IOFree(p, sizeof(ScanPipe));
    return nullptr;
}

void scan_destroy(ScanPipe *p)
{
    if (!p) return;
    IOLockLock(pipeLock);
    if (pipes[p->head] == p) pipes[p->head] = nullptr;
    IOLockUnlock(pipeLock);
    scan_events(p, nullptr, nullptr);
    scan_release(p);
    IOLockLock(p->lock);
    p->quit = true;
    IOLockWakeup(p->lock, &p->q, false);
    // The thread copies with the card, inside NVIDIA's code. If that does not come back, the pipe stays: the kext is never
    // unloaded (gpu.cpp), so the thread finds everything where it was.
    const uint64_t end = mk_now_ns() + 10 * 1000000000ull;
    while (!p->ended && mk_now_ns() < end) {
        uint64_t until;
        clock_interval_to_deadline(100, kMillisecondScale, &until);
        IOLockSleepDeadline(p->lock, &p->ended, until, THREAD_UNINT);
    }
    const bool ended = p->ended;
    IOLockUnlock(p->lock);
    if (!ended) { mk_log("%sdisplay pipe: its thread has not ended in 10 s, it is left behind", p->who); return; }
    scan_release(p);                                    // one that came in between
    card_copy_destroy(p->card);
    IOLockFree(p->lock);
    IOFree(p, sizeof(ScanPipe));
}

IOReturn scan_show(ScanPipe *p, AnaScanoutFrame *f)
{
    if (!p) return kIOReturnUnsupported;
    if (!scan_format(f->format) || f->addressFormat || f->compression || !f->w || !f->h ||
        f->stride < (uint64_t)f->w * 4 || !f->md || !f->surface) {
        IOLockLock(p->lock);
        const bool first = !p->refused++;
        IOLockUnlock(p->lock);
        if (first) mk_log("%sdisplay pipe: frame %ux%u, format %08x, layout %u/%u not taken: the accelerator copies it", p->who, f->w,
                          f->h, f->format, f->addressFormat, f->compression);
        return kIOReturnUnsupported;
    }
    ScanFrame n = {}, old = {};
    n.f = *f;
    const uint64_t now = mk_now_ns();
    sfr_snapshot(f->sid, 0, now, &n.fence);
    f->surface->retain();
    uint64_t oldSeq;
    IOLockLock(p->lock);
    f->seq = p->q.put(n, now, &old, &oldSeq);
    if (oldSeq) p->dropped++;
    uint32_t at = 0;
    for (uint32_t i = 0; i < 8; i++) if (p->shown[i].at < p->shown[at].at) at = i;
    for (uint32_t i = 0; i < 8; i++) if (p->shown[i].sid == f->sid) at = i;
    p->shown[at].sid = f->sid;
    p->shown[at].at = now;
    if (p->finishedAt && now - p->finishedAt < 100000000ULL) { p->restNs += now - p->finishedAt; p->rests++; }  // in motion
    p->finishedAt = 0;
    IOLockWakeup(p->lock, &p->q, true);
    IOLockUnlock(p->lock);
    if (oldSeq) drop(&old);
    return kIOReturnSuccess;
}

uint64_t scan_shown(ScanPipe *p) { return p ? __atomic_load_n(&p->shownAll, __ATOMIC_RELAXED) : 0; }

void scan_look(ScanPipe *p, uint32_t *points)
{
    IOLockLock(p->lock);
    const uint32_t w = p->w, h = p->h, pitch = p->pitch;        // of one size (scan_resize)
    IOLockUnlock(p->lock);
    for (uint32_t i = 0; i < SCAN_POINTS; i++) {
        const uint32_t x = (2 * (i % 32) + 1) * w / 64, y = (2 * (i / 32) + 1) * h / 36;
        points[i] = *(volatile const uint32_t *)((const uint8_t *)p->va + (uint64_t)y * pitch + x * 4) & 0xffffff;
    }
}

bool scan_begun(ScanPipe *p)
{
    return p && __atomic_load_n(&p->begun, __ATOMIC_RELAXED);
}

static bool goHome(ScanPipe *p, bool over)
{
    // Longer than the two copies the thread may have under way: a copy that waits behind a program's draw is no dead card, and the PC is
    // restarted when this fails (fb.cpp, cardLost).
    uint64_t until;
    clock_interval_to_deadline((uint32_t)(2 * card_copy_limit_ns() / 1000000) + 1000, 1000000, &until);
    IOLockLock(p->lock);
    p->goHome = true;
    p->over |= over;
    IOLockWakeup(p->lock, &p->q, false);
    while (!p->home && IOLockSleepDeadline(p->lock, &p->home, until, THREAD_UNINT) != THREAD_TIMED_OUT) { }
    const bool ok = p->home && !p->atSecond;
    IOLockUnlock(p->lock);
    return ok;
}

bool scan_rest(ScanPipe *p) { return !p || goHome(p, false); }

void scan_resize(ScanPipe *p, uint32_t width, uint32_t height, uint32_t pitch)
{
    if (!p) return;
    IOLockLock(p->lock);
    p->w = width; p->h = height; p->pitch = pitch;
    CardCopy *card = p->card;
    IOLockUnlock(p->lock);
    card_copy_resize(card, width, height, pitch);       // its lock isn't taken under the pipe's anywhere else either
}

void scan_resume(ScanPipe *p)
{
    if (!p) return;
    IOLockLock(p->lock);
    if (!p->over) p->goHome = p->home = false;
    IOLockWakeup(p->lock, &p->q, false);
    IOLockUnlock(p->lock);
}

bool scan_home(ScanPipe *p)
{
    if (!p) return true;
    const bool ok = goHome(p, true);
    mk_log("%sdisplay pipe: over; the framebuffer's own surface is %s", p->who, ok ? "on the screen" : "NOT on the screen");
    return ok;
}

bool scan_done(ScanPipe *p, uint64_t seq)
{
    if (!p) return true;
    bool late;
    IOLockLock(p->lock);
    const bool done = p->q.done(seq, mk_now_ns(), &late);
    const uint64_t now = mk_now_ns();
    const bool say = late && p->late.giveUp(seq) && p->late.say(now), waiting = p->q.waiting, copying = p->q.copying && seq == p->q.copySeq;
    const uint64_t n = p->late.givenUp, at = __atomic_load_n(&p->doingAt, __ATOMIC_RELAXED);
    const char *what = __atomic_load_n(&p->doing, __ATOMIC_RELAXED);
    IOLockUnlock(p->lock);
    if (say) mk_log("%sdisplay pipe: frame %llu not shown after %llu ms: given up (number %llu); the thread is at %s, %s for %llu ms, %s", p->who, seq, kScanGiveUpNs / 1000000, n,
                    copying ? "this one" : "an older one", what ? what : "nothing yet", at && now > at ? (now - at) / 1000000 : 0, waiting ? "a frame waits behind it" : "none waits");
    return done;
}

void scan_release(ScanPipe *p)
{
    if (!p) return;
    ScanFrame old = {};
    IOLockLock(p->lock);
    const uint64_t seq = p->q.clear(&old);
    IOLockUnlock(p->lock);
    if (!seq) return;
    drop(&old);
    tell(p, seq);
}

IOReturn scan_events(ScanPipe *p, AnaScanoutEventFn *fn, void *arg)
{
    if (!p) return kIOReturnNotReady;
    IOLockLock(p->lock);
    p->fn = nullptr;                                    // nobody is called with the old fn and the new arg
    // no limit: the caller frees arg after this. fn is the accelerator's and only signals (dp_frameEvent), the card isn't in it
    while (p->calling) IOLockSleep(p->lock, &p->calling, THREAD_UNINT);
    p->arg = arg;
    p->fn = fn;
    IOLockUnlock(p->lock);
    return kIOReturnSuccess;
}

void scan_server(const void *server)
{
    task_t task = (task_t)const_cast<void *>(server);
    if (!pipeLockMade()) return;
    task_reference(task);
    IOLockLock(pipeLock);
    task_t old = theServer;
    theServer = task;
    for (ScanPipe *p : pipes) {
        if (!p) continue;
        IOLockLock(p->lock);
        p->busy.reset();                                // a new server: the old one's marks mean nothing
        p->cant = 0;                                    // nor do its surfaces' numbers
        IOLockUnlock(p->lock);
    }
    IOLockUnlock(pipeLock);
    if (old) task_deallocate(old);
}

static IOReturn twinLocked(const void *task, uint32_t sid, uint32_t op, nvc_accel_conn *from, uint64_t va, uint64_t size,
                           uint32_t pitch, uint64_t *state)
{
    if (!task || task != theServer) return kIOReturnNotPrivileged;
    const uint64_t now = mk_now_ns();
    CardCopy *on[SCAN_PIPES];                           // the copies of the screens that showed it lately, or have a twin of it
    uint32_t n = 0, cards = 0, set = 0;
    bool shown = false, can = true;
    for (ScanPipe *p : pipes) {
        if (!p) continue;
        bool here = false;
        IOLockLock(p->lock);
        CardCopy *card = p->card;
        for (uint32_t i = 0; i < 8; i++) here |= p->shown[i].sid == sid && now - p->shown[i].at < 10000000000ULL;
        if (op == AGPU_TWIN_CLEAR && p->cant == sid) p->cant = 0;
        const bool cant = p->cant == sid;
        IOLockUnlock(p->lock);
        cards += card && !card_copy_dead(card);
        if (card && op == AGPU_TWIN_CLEAR) card_twin_clear(card, task, sid);
        shown |= here;
        if (!here && !(card && card_twin_stale(card, sid))) continue;
        // one of them has no working copy: that screen gets its picture from the surface's pages, so they must hold it, for all
        if (!card || card_copy_dead(card) || (cant && here)) can = false;
        else on[n++] = card;
    }
    if (!can || !cards) return kIOReturnSuccess;
    if (op == AGPU_TWIN_SET) {
        if (!shown) return kIOReturnNotReady;
        for (uint32_t i = 0; i < n; i++) {
            if (!card_twin_set(on[i], task, sid, from, va, size, pitch)) continue;
            while (i) card_twin_clear(on[--i], task, sid);      // the same for every screen
            return kIOReturnNoResources;
        }
    }
    for (uint32_t i = 0; i < n; i++) set += card_twin_is_set(on[i], sid);
    *state = (shown ? AGPU_TWIN_SHOWN : 0) | (set ? AGPU_TWIN_IS_SET : 0);
    return kIOReturnSuccess;
}

IOReturn scan_twin(const void *task, uint32_t sid, uint32_t op, nvc_accel_conn *from, uint64_t va, uint64_t size, uint32_t pitch,
                   uint64_t *state)
{
    *state = 0;
    if (!pipeLock) return kIOReturnNotPrivileged;       // no server known either
    IOLockLock(pipeLock);
    const IOReturn rc = twinLocked(task, sid, op, from, va, size, pitch, state);
    IOLockUnlock(pipeLock);
    return rc;
}

void scan_twin_gone(const void *task)
{
    if (!pipeLock) return;
    IOLockLock(pipeLock);
    for (ScanPipe *p : pipes) {
        if (!p || !task || task != theServer) continue;
        IOLockLock(p->lock);
        CardCopy *card = p->card;
        IOLockUnlock(p->lock);
        if (card) card_twin_clear(card, task, 0);
    }
    IOLockUnlock(pipeLock);
}

// AGPU_TWIN_BUSY / IDLE: the display server reports a command buffer "scheduled" at submission and marks the surfaces it draws
// into with its submission number until it is done. The accelerator holds a frame of a marked surface back (it asks the
// framebuffer: "AnathemaFBSurfaceBusy"). A mark older than 1 s (a lost IDLE) is gone.
static const uint64_t kBusyStaleNs = 1000000000ULL;
IOReturn scan_busy(const void *task, uint32_t sid, uint64_t seq, bool start)
{
    if (!pipeLock) return kIOReturnNotPrivileged;       // no server known either
    IOReturn rc = kIOReturnSuccess;
    IOLockLock(pipeLock);
    if (!task || task != theServer) rc = kIOReturnNotPrivileged;
    else if (!seq) rc = kIOReturnBadArgument;
    else {
        // every screen gets the mark: which of them is handed the surface shows only later. But one of them must have shown it
        // lately (AnaBusyMarks.h: nothing holds back a program that reads any other surface); a window is mostly on one alone
        uint32_t n = 0, marked = 0;
        bool shown = !start;
        for (int i = 0; !shown && i < SCAN_PIPES; i++) {
            ScanPipe *p = pipes[i];
            if (!p) continue;
            IOLockLock(p->lock);
            shown = p->busy.isShown(sid, mk_now_ns(), kBusyStaleNs);
            IOLockUnlock(p->lock);
        }
        for (int i = 0; i < SCAN_PIPES; i++) {
            ScanPipe *p = pipes[i];
            if (!p) continue;
            n++;
            IOLockLock(p->lock);
            if (!start) p->busy.remove(sid, seq);
            else if (shown && p->busy.put(sid, seq, mk_now_ns(), kBusyStaleNs)) marked |= 1u << i;
            else rc = kIOReturnNoResources;
            IOLockUnlock(p->lock);
        }
        if (!n && start) rc = kIOReturnNoResources;     // nobody would hold the frame: the caller waits for the card
        for (int i = 0; rc && i < SCAN_PIPES; i++) {
            if (!(marked >> i & 1)) continue;
            IOLockLock(pipes[i]->lock);
            pipes[i]->busy.remove(sid, seq);
            IOLockUnlock(pipes[i]->lock);
        }
    }
    IOLockUnlock(pipeLock);
    return rc;
}

bool scan_surface_busy(ScanPipe *p, uint32_t sid, uint64_t *mark)
{
    if (!p) return false;
    IOLockLock(p->lock);
    const bool b = p->busy.busy(sid, mark, mk_now_ns(), kBusyStaleNs);
    IOLockUnlock(p->lock);
    return b;
}
