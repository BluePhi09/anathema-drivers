// persist.cpp: what survives a reset. Under Anathema NVRAM has no storage behind it, so the record is a file on the
// Data volume, /private/var/db/nvclean.state, 32 KiB of text rewritten in place with synchronous writes:
//
//   nvclean 2
//   build ID            a hash of the sources this kext was built from
//   result running|ok|failed|skipped|gsp-only
//   attempts N          consecutive starts that never finished (the machine hung or was reset during them)
//   stage <last stage reached>
//   boot_ms N           time since boot of this write
//   load_ms N           time since the driver loaded
//   sync_writes N M     record writes a tracing thread waited for, and the ms they took
//   flushes N M         how many of them also had the drive flush its cache (F_FULLFSYNC), and the ms that took
//   pinned:             lines the trace can never push out: BARs, host bridge windows, MCFG, the state after start
//   errors:             the first and the last error lines (RM's own and the OS layer's)
//   trace:              the last OS-layer calls, oldest first: "load-time  text  (xN, last at T)"
//
// While the GPU starts, a flusher thread rewrites the record every 250 ms. How much more is done depends on nvc_sync:
//
//   not given  A new stage or an error line is on the drive (F_FULLFSYNC) before the start goes on. In the window from the end
//              of rm_init_adapter to the end of the display start, a writer thread also keeps the file up with the trace:
//              it writes whenever there are new lines, one write after the other, and nobody waits for it. A hard reset
//              can lose the lines of the last write or two (about 10 ms on an SSD), never the stage.
//              When the last boot died in the start, or with nvc_pause, as with 1: then the exact step is wanted.
//   1          In that window every new line is on the drive before the thread that traced it goes on, so after a reset
//              the last line is the last step. On the test PC that was 9 of the 15.7 s until the picture; on a Blackwell
//              card 15 of 15.9 s.
//   2          The same for the whole start.
//   0          Nobody waits for the drive; stages and the flusher only.
//
// The writer thread does the file work in every mode: the file system needs about 4 KiB of stack, and the threads that
// trace are deep inside NVIDIA's calls. IO_SYNC alone does not make the drive empty its cache. A line that repeats one of
// the last few lines (a polling loop) only counts, and does not cause a write. A panic loses nothing: its screen shows the
// stage and the last lines from memory (panic.cpp). At the next start the previous record is copied to nvclean.prev.state.
//
// Waiting for the disk has limits: 5 s for one write and a third of the start's time limit for all of them. Past either
// nobody waits any more and the flusher alone writes. A full disk or an unusable file never stops the start.
//
// /private/var/db/nvclean.history has one line for each boot with this driver, oldest first, the last kHistMax boots:
// build, date (UTC, as the kernel's clock has it), result, time until lit, mode, time spent waiting for the record, last
// stage, reason of the restart before it. The line is there, as 'running', before the card is touched, and is rewritten in
// place at every stage; the next boot turns a 'running' it finds into 'DIED'.
//
// A start that finds "running" from the previous boot knows that boot died at that stage. After kMaxAttempts such
// boots in a row with the same build the card is left alone for one boot (the boot screen stays). The boot after that
// tries once more; if it dies too, the next one leaves the card alone again. nvc_force=1 always starts the card. A boot
// that died with another build counts as one.
//
// The files are held as xnu's accounting file is: a use count only, and vnode_getwithvid around each access. A shutdown can
// then unmount the volume while the record is open.
#ifndef NVC_BUILD_ID
#define NVC_BUILD_ID "unknown"
#endif
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/errno.h>
#include <sys/mount.h>
#include <kern/thread.h>
#include <i386/machine_routines.h>
#include "../mk.h"
#include "kext.h"
#include "accelstate.h"

extern "C" int vsnprintf(char *, size_t, const char *, va_list);

static const char kPath[] = "/private/var/db/nvclean.state";
static const char kPrevPath[] = "/private/var/db/nvclean.prev.state";
static const unsigned kRecord = 32768;
static const unsigned kMaxAttempts = 2;
static const char kHistPath[] = "/private/var/db/nvclean.history";
static const unsigned kHistLine = 192, kHistMax = 100;      // bytes in a line (padded), boots kept
static const unsigned kHistResult = 33;                     // where a line's result starts

static IOLock *lock;                    // the file and the header fields
static thread_t lockOwner;              // who holds lock (a trace made while writing must not write again)
struct RecFile { vnode_t v; uint32_t vid; int err; };
static RecFile state, hist;             // the record; the history
static vfs_context_t ctx;
static char stage[128] = "loaded";   // under traceLock, so that a new stage never waits for the disk to be set
static char result[16] = "running";
static unsigned attempts;
static bool bootDied;
static IOService *owner;
static char *recBuf;                    // kRecord bytes, composed under lock
static off_t histAt;                    // this boot's line in the history (all under lock)
static char histStage[128];             // the stage it shows
static char histDate[24], histMode[40], histRestart[64];
static uint64_t litMs;

// ---- the trace ring -------------------------------------------------------------------------------------------
struct TraceLine { uint64_t us, lastUs; const char *fmt; uint32_t repeat; char text[124]; };
static const unsigned kTraceLines = 320, kErrFirst = 12, kErrLast = 12, kPinned = 128, kLoopLook = 4;
static IOSimpleLock *traceLock;
static TraceLine ring[kTraceLines];
static unsigned ringHead, ringCount;    // next slot, lines held
static char errFirst[kErrFirst][160], errLast[kErrLast][160];
static unsigned nErrFirst, errLastHead, nErrLast, nErrDropped;
static char pinned[kPinned][168];
static unsigned nPinned, nPinDropped;
static volatile bool dirty;             // anything new since the last write; fresh: a whole new line
static volatile bool fresh;
static volatile int syncLines;          // MK_SYNC_*: which lines the tracing thread waits for
static volatile bool flushDrive;
static volatile bool follow;            // the writer keeps up with the trace by itself
static const uint64_t kFlushBudgetNs = 15000000000ULL;     // a slow drive must not use up the start's time limit
static uint64_t flushNs;
static uint32_t flushes, flushFailed;
static volatile uint32_t syncWrites;
static volatile uint64_t syncNs;
static const uint64_t kWaitNs = 5000000000ULL;             // the longest wait for one write
enum { LOG_NONE, LOG_LINES, LOG_ALL_LINES, LOG_STAGES };     // nvc_sync; LOG_STAGES when it is not given
static int mode = LOG_STAGES;
static const uint32_t kFollowMs = 2;                        // rest between two writes that follow the trace
static volatile bool slow;              // the disk is too slow to wait for: the flusher writes alone from then on

// flusher
static volatile bool flushRun, flushStop, watching;
static uint64_t watchStartNs;

void trace_init(void)
{
    if (!traceLock) traceLock = IOSimpleLockAlloc();
}

static void lockRec(void) { IOLockLock(lock); lockOwner = current_thread(); }
static void unlockRec(void) { lockOwner = nullptr; IOLockUnlock(lock); }
static void writeLocked(bool flush, bool must);
static void histUpdate(void);

// The writer: one thread that writes the record whenever a tracing thread asks, and tells it when the write is done. While
// `follow` is set it also writes by itself whenever the trace has a new line.
static IOLock *writerLock;
static thread_t writerThread;
static volatile bool writerRun, writerStop;
static uint64_t writeAsked, writeDone;      // under writerLock

static void writer(void *)
{
    IOLockLock(writerLock);
    writerThread = current_thread();
    while (!writerStop) {
        uint64_t upTo = writeAsked, until;
        bool asked = writeDone != upTo;
        if (!asked && !(follow && fresh)) {
            if (follow) {
                clock_interval_to_deadline(kFollowMs, NSEC_PER_MSEC, &until);
                IOLockSleepDeadline(writerLock, &writeAsked, until, THREAD_UNINT);
            } else {
                IOLockSleep(writerLock, &writeAsked, THREAD_UNINT);
            }
            continue;
        }
        IOLockUnlock(writerLock);
        lockRec();
        if (asked) histUpdate();
        writeLocked(flushDrive || (asked && mode == LOG_STAGES), asked);
        unlockRec();
        if (!asked) IOSleep(kFollowMs);         // lets the others at the record's lock
        IOLockLock(writerLock);
        writeDone = upTo;
        IOLockWakeup(writerLock, &writeDone, false);
    }
    writerRun = false;
    IOLockWakeup(writerLock, &writeDone, false);
    IOLockUnlock(writerLock);
}

// The synchronous window: the tracing thread has the record written and waits for it, unless it cannot block here (interrupts off,
// interrupt context) or is the writer already.
static void tooSlow(const char *why)
{
    if (slow) return;
    slow = true;
    syncLines = MK_SYNC_NONE;                   // first: the line below must not wait again
    follow = flushDrive = false;
    mk_trace_pin_error("record: %s (%u waits, %llu ms so far): not waiting for the disk any more", why, syncWrites,
                       syncNs / 1000000);
}

static void waited(uint64_t t0)
{
    syncWrites++;
    syncNs += mk_now_ns() - t0;
    if ((syncLines || mode == LOG_STAGES) && syncNs > mk_start_limit_s() * 1000000000ULL / 3) tooSlow("the disk is slow");
}

static void syncWrite(void)
{
    if (!lock || !ml_get_interrupts_enabled() || ml_at_interrupt_context() || lockOwner == current_thread()) return;
    uint64_t t0 = mk_now_ns();
    bool stuck = false;
    if (!writerRun || current_thread() == writerThread) {
        lockRec();
        histUpdate();
        writeLocked(flushDrive, false);
        unlockRec();
    } else {
        IOLockLock(writerLock);
        uint64_t mine = ++writeAsked;
        IOLockWakeup(writerLock, &writeAsked, true);
        uint64_t until;
        nanoseconds_to_absolutetime(t0 + kWaitNs, &until);
        while (writeDone < mine && writerRun && !stuck)
            stuck = IOLockSleepDeadline(writerLock, &writeDone, until, THREAD_UNINT) == THREAD_TIMED_OUT && writeDone < mine;
        IOLockUnlock(writerLock);
    }
    waited(t0);
    if (stuck) tooSlow("a write did not come back in 5 s");
}

enum { kMerge = 1, kError = 2, kPin = 4 };

static void traceAdd(unsigned how, const char *fmt, va_list ap)
{
    char text[160];
    bool added = true;
    mk_stack_probe("trace");
    if (!traceLock) return;
    vsnprintf(text, sizeof(text), fmt, ap);
    uint64_t us = mk_load_ns() / 1000;
    IOSimpleLockLock(traceLock);
    TraceLine *same = nullptr, *last = ringCount ? &ring[(ringHead + kTraceLines - 1) % kTraceLines] : nullptr;
    if ((how & kMerge) && !(how & kError)) {
        // a loop: the same text as one of the last few lines only counts there
        for (unsigned i = 1; i <= kLoopLook && i <= ringCount && !same; i++) {
            TraceLine *l = &ring[(ringHead + kTraceLines - i) % kTraceLines];
            if (l->fmt == fmt && !strncmp(l->text, text, sizeof(l->text) - 1)) same = l;
        }
        // the same call with other values right after itself: keep the newest values
        if (!same && last && last->fmt == fmt) {
            same = last;
            strlcpy(last->text, text, sizeof(last->text));
        }
    }
    if (same) {
        same->repeat++;
        same->lastUs = us;
        added = false;
    } else {
        TraceLine *l = &ring[ringHead];
        ringHead = (ringHead + 1) % kTraceLines;
        if (ringCount < kTraceLines) ringCount++;
        l->us = l->lastUs = us;
        l->fmt = fmt;
        l->repeat = 0;
        strlcpy(l->text, text, sizeof(l->text));
    }
    if (how & (kError | kPin)) {
        char line[168];
        snprintf(line, sizeof(line), "%llu.%03llu %s", us / 1000000, us / 1000 % 1000, text);
        if (how & kPin) {
            if (nPinned < kPinned) strlcpy(pinned[nPinned++], line, sizeof(pinned[0]));
            else nPinDropped++;
        }
        if (how & kError) {
            if (nErrFirst < kErrFirst) strlcpy(errFirst[nErrFirst++], line, sizeof(errFirst[0]));
            else {
                if (nErrLast == kErrLast) nErrDropped++;
                strlcpy(errLast[errLastHead], line, sizeof(errLast[0]));
                errLastHead = (errLastHead + 1) % kErrLast;
                if (nErrLast < kErrLast) nErrLast++;
            }
        }
    }
    dirty = true;
    if (added) fresh = true;
    IOSimpleLockUnlock(traceLock);
    if (added && (syncLines == MK_SYNC_ALL || (syncLines == MK_SYNC_ERRORS && (how & kError)))) syncWrite();
}

void mk_trace(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    traceAdd(kMerge, fmt, ap);
    va_end(ap);
}

void mk_trace_all(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    traceAdd(0, fmt, ap);
    va_end(ap);
}

void mk_trace_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    traceAdd(kError, fmt, ap);
    va_end(ap);
}

void mk_trace_pin(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    traceAdd(kPin, fmt, ap);
    va_end(ap);
}

void mk_trace_pin_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    traceAdd(kPin | kError, fmt, ap);
    va_end(ap);
}

void mk_trace_sync(int lines, int drive)
{
    if (mode == LOG_NONE || slow) lines = MK_SYNC_NONE, drive = 0;
    const bool was = syncLines != MK_SYNC_NONE;
    follow = lines == MK_SYNC_ERRORS;
    syncLines = lines;
    // what was traced so far goes out under the stricter of the old and the new setting; it also wakes the writer (`follow`)
    flushDrive = flushDrive || drive;
    if (was || lines) syncWrite();
    if (!slow) flushDrive = drive != 0;
}

// For the panic screen: the stage and the newest lines, oldest first. The other CPUs are stopped, perhaps with traceLock
// held, so nothing is locked; a line that was being written may be mixed up, but stays inside its buffer.
unsigned trace_panic_lines(char (*out)[200], unsigned max)
{
    unsigned n = 0, have = ringCount <= kTraceLines ? ringCount : 0, head = ringHead % kTraceLines;
    if (!max) return 0;
    snprintf(out[n++], sizeof(out[0]), "nvclean stage: %.120s. Last steps:", stage);
    unsigned k = have < max - 1 ? have : max - 1;
    for (unsigned i = k; i > 0; i--) {
        const TraceLine *l = &ring[(head + kTraceLines - i) % kTraceLines];
        unsigned at = (unsigned)snprintf(out[n], sizeof(out[0]), "%llu.%03llu %.120s", l->us / 1000000, l->us / 1000 % 1000, l->text);
        if (l->repeat && at < sizeof(out[0])) snprintf(out[n] + at, sizeof(out[0]) - at, " (x%u)", l->repeat + 1);
        n++;
    }
    return n;
}

int mk_start_died(void) { return attempts != 0; }
int mk_boot_died(void) { return bootDied; }

// The newest trace line as text, for the console progress line.
static void lastTrace(char *out, size_t size)
{
    out[0] = 0;
    if (!traceLock) return;
    IOSimpleLockLock(traceLock);
    if (ringCount) {
        TraceLine *l = &ring[(ringHead + kTraceLines - 1) % kTraceLines];
        if (l->repeat) snprintf(out, size, "%s (x%u)", l->text, l->repeat + 1);
        else strlcpy(out, l->text, size);
    }
    IOSimpleLockUnlock(traceLock);
}

// ---- the record -----------------------------------------------------------------------------------------------
// Appends to a fixed buffer, stopping quietly when it is full.
struct Out {
    char *b;
    size_t cap, n;
    void put(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
    {
        if (n >= cap) return;
        va_list ap;
        va_start(ap, fmt);
        int k = vsnprintf(b + n, cap - n + 1, fmt, ap);
        va_end(ap);
        if (k > 0) n += ((size_t)k > cap - n) ? cap - n : (size_t)k;
    }
};

static void getStage(char (&to)[sizeof(stage)])
{
    if (traceLock) IOSimpleLockLock(traceLock);
    memcpy(to, stage, sizeof(stage));
    if (traceLock) IOSimpleLockUnlock(traceLock);
}

// Composes the record into recBuf (lock held).
static void compose(void)
{
    Out o = { recBuf, kRecord - 1, 0 };
    char *b = recBuf, st[sizeof(stage)];
    size_t cap = o.cap;
    getStage(st);
    o.put("nvclean 2\nbuild %s\nresult %s\nattempts %u\nstage %s\nboot_ms %llu\nload_ms %llu\nsync_writes %u %llu\nflushes %u %llu failed %u\n",
        NVC_BUILD_ID, result, attempts, st, (unsigned long long)(mk_now_ns() / 1000000), (unsigned long long)(mk_load_ns() / 1000000),
        syncWrites, (unsigned long long)(syncNs / 1000000), flushes, (unsigned long long)(flushNs / 1000000), flushFailed);

    // copy the ring out under the spin lock, format outside it
    static TraceLine copy[kTraceLines];
    static char ef[kErrFirst][160], el[kErrLast][160], pin[kPinned][168];
    unsigned count = 0, head = 0, nf = 0, nl = 0, lh = 0, dropped = 0, np = 0, pd = 0;
    if (traceLock) {
        IOSimpleLockLock(traceLock);
        memcpy(copy, ring, sizeof(ring));
        count = ringCount; head = ringHead;
        memcpy(ef, errFirst, sizeof(ef)); memcpy(el, errLast, sizeof(el));
        nf = nErrFirst; nl = nErrLast; lh = errLastHead; dropped = nErrDropped;
        memcpy(pin, pinned, sizeof(pin)); np = nPinned; pd = nPinDropped;
        dirty = fresh = false;
        IOSimpleLockUnlock(traceLock);
    }
    o.put("pinned:\n");
    for (unsigned i = 0; i < np; i++) o.put("  %s\n", pin[i]);
    if (pd) o.put("  ... %u more not kept ...\n", pd);
    o.put("errors:\n");
    for (unsigned i = 0; i < nf; i++) o.put("  %s\n", ef[i]);
    if (dropped) o.put("  ... %u more ...\n", dropped);
    for (unsigned i = 0; i < nl; i++) o.put("  %s\n", el[(lh + kErrLast - nl + i) % kErrLast]);
    o.put("trace:\n");
    // newest lines matter most: if they do not all fit, drop the oldest
    unsigned first = 0;
    size_t room = cap > o.n ? cap - o.n : 0;
    if (count * 100 > room) first = count - (unsigned)(room / 100);
    for (unsigned i = first; i < count; i++) {
        const TraceLine &l = copy[(head + kTraceLines - count + i) % kTraceLines];
        if (l.repeat)
            o.put("%6llu.%03llu %s (x%u, last at %llu.%03llu)\n", l.us / 1000000, l.us / 1000 % 1000, l.text, l.repeat + 1,
                  l.lastUs / 1000000, l.lastUs / 1000 % 1000);
        else o.put("%6llu.%03llu %s\n", l.us / 1000000, l.us / 1000 % 1000, l.text);
    }
    memset(b + o.n, ' ', kRecord - o.n);
    b[kRecord - 1] = '\n';
}

static int openFile(RecFile *f, const char *path, int flags)
{
    vnode_t v;
    int e = vnode_open(path, flags | FREAD | FWRITE, 0644, 0, &v, ctx);
    if (e) return e;
    if (!vnode_isreg(v)) { vnode_close(v, FREAD | FWRITE, ctx); return EINVAL; }
    f->v = v; f->vid = vnode_vid(v); f->err = 0;
    vnode_put(v);               // the open's use count stays
    return 0;
}

static void closeFile(RecFile *f)
{
    if (f->v && !vnode_getwithvid(f->v, f->vid)) vnode_close(f->v, FREAD | FWRITE, ctx);
    f->v = nullptr;             // else: its volume is gone, and the vnode with it
}

static void flushFile(RecFile *f)
{
    uint64_t t0 = mk_now_ns();
    if (!f->v || vnode_getwithvid(f->v, f->vid)) return;
    if (VNOP_IOCTL(f->v, F_FULLFSYNC, nullptr, 0, ctx)) flushFailed++;
    vnode_put(f->v);
    flushNs += mk_now_ns() - t0;
    flushes++;
}

// A failure (a full disk, a volume that is gone) is said once, not at every write; the next write tries again.
static int writeAt(RecFile *f, const char *what, const char *buf, unsigned len, off_t at)
{
    if (!f->v) return ENOENT;
    int e = vnode_getwithvid(f->v, f->vid);
    if (!e) {
        uio_t u = uio_create(1, at, UIO_SYSSPACE, UIO_WRITE);
        if (u) {
            uio_addiov(u, CAST_USER_ADDR_T(buf), len);
            e = VNOP_WRITE(f->v, u, IO_SYNC, ctx);
            if (!e && uio_resid(u)) e = ENOSPC;
            uio_free(u);
        } else {
            e = ENOMEM;
        }
        vnode_put(f->v);
    }
    if (e != f->err) mk_log("%s: write %s (%d)", what, e ? "failed" : "works again", e);
    f->err = e;
    return e;
}

static unsigned readFile(RecFile *f, char *buf, unsigned len)
{
    unsigned n = 0;
    if (!f->v || vnode_getwithvid(f->v, f->vid)) return 0;
    uio_t u = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
    if (u) {
        uio_addiov(u, CAST_USER_ADDR_T(buf), len);
        if (!VNOP_READ(f->v, u, 0, ctx)) n = len - (unsigned)uio_resid(u);
        uio_free(u);
    }
    vnode_put(f->v);
    return n;
}

// ---- the history ----------------------------------------------------------------------------------------------
static void histCompose(char *l)
{
    char lit[16] = "-";
    if (litMs) snprintf(lit, sizeof(lit), "%llu.%03llu s", litMs / 1000, litMs % 1000);
    Out o = { l, kHistLine - 1, 0 };
    getStage(histStage);
    o.put("%-12s %-19s %-8s lit %-9s %-22s log %5llu ms | %.48s | before: %s", NVC_BUILD_ID, histDate, result, lit,
          histMode[0] ? histMode : "-", (unsigned long long)(syncNs / 1000000), histStage, histRestart[0] ? histRestart : "-");
    memset(l + o.n, ' ', kHistLine - o.n);
    l[kHistLine - 1] = '\n';
}

static void histUpdate(void)
{
    static char l[kHistLine + 1];
    if (!hist.v) return;
    histCompose(l);
    writeAt(&hist, "history file", l, kHistLine, histAt);
}

void mk_date(char *to, size_t size)
{
    uint32_t sec, usec;
    mk_wall_time(&sec, &usec);
    uint32_t days = sec / 86400, s = sec % 86400, z = days + 719468, era = z / 146097, doe = z - era * 146097;
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    snprintf(to, size, "%04u-%02u-%02u %02u:%02u:%02u", yoe + era * 400 + (m <= 2), m, d, s / 3600,
             s / 60 % 60, s % 60);
}

// Reads the history, keeps its last kHistMax - 1 boots, adds this one and writes it back (lock held). The file is only cut
// when it was longer than it ever gets from us: a crash here otherwise leaves the old lines.
static void histOpen(void)
{
    const unsigned cap = (kHistMax + 1) * kHistLine;        // a comment line and the boots
    char *in = (char *)IOMallocZero(cap + 1), *out = (char *)IOMallocZero(cap);
    int e = ENOMEM;
    mk_date(histDate, sizeof(histDate));
    if (in && out && !(e = openFile(&hist, kHistPath, O_CREAT))) {
        unsigned got = readFile(&hist, in, cap + 1), n = 0, skip, k = 0;
        if (got > cap) {
            closeFile(&hist);
            e = openFile(&hist, kHistPath, O_CREAT | O_TRUNC);
            got = cap;
        }
        // twice over the lines: count the boots, then copy the last ones
        for (int pass = 0; pass < 2 && hist.v; pass++) {
            skip = n > kHistMax - 1 ? n - (kHistMax - 1) : 0;
            if (pass) {
                int c = snprintf(out, kHistLine, "# nvclean, one line for each boot, oldest first: build, date (UTC), result, "
                                 "time until lit, mode, waiting for the log | last stage | why the PC restarted before it");
                memset(out + c, ' ', kHistLine - c);
                out[kHistLine - 1] = '\n';
                k = 1;
            }
            for (unsigned i = 0; i < got; ) {
                unsigned eol = i;
                while (eol < got && in[eol] != '\n') eol++;
                unsigned len = eol - i;
                while (len && (in[i + len - 1] == ' ' || !in[i + len - 1])) len--;
                if (len && len < kHistLine && in[i] != '#' && !memchr(in + i, 0, len)) {
                    if (!pass) n++;
                    else if (skip) skip--;
                    else {
                        char *l = out + k++ * kHistLine;
                        memset(l, ' ', kHistLine);
                        memcpy(l, in + i, len);
                        if (len > kHistResult + 7 && !strncmp(l + kHistResult, "running ", 8)) memcpy(l + kHistResult, "DIED   ", 7);
                        l[kHistLine - 1] = '\n';
                    }
                }
                i = eol + 1;
            }
        }
        if (hist.v) {
            histCompose(out + k * kHistLine);
            e = writeAt(&hist, "history file", out, (k + 1) * kHistLine, 0);
            histAt = k * kHistLine;
            if (e) closeFile(&hist);    // a later line alone would leave a hole in the file
            else flushFile(&hist);      // the new length too: the flushes of the record do not cover it
        }
    }
    if (!hist.v) mk_trace_error("no history line for this boot: %s could not be written (%d)", kHistPath, e);
    if (in) IOFree(in, cap + 1);
    if (out) IOFree(out, cap);
}

void persist_restart_reason(const char *why)
{
    if (!lock) return;
    lockRec();
    if (histRestart[0]) strlcat(histRestart, ", ", sizeof(histRestart));
    strlcat(histRestart, why, sizeof(histRestart));
    histUpdate();
    unlockRec();
}

void persist_lit(uint32_t w, uint32_t h, uint32_t mhz)
{
    if (!lock) return;
    lockRec();
    litMs = mk_load_ns() / 1000000;
    snprintf(histMode, sizeof(histMode), "%ux%u@%u.%03u", w, h, mhz / 1000, mhz % 1000);
    unlockRec();
}

// must: flush even when the flushes of the trace have used up their time
static void writeLocked(bool flush, bool must)
{
    if (!lock || !state.v || !recBuf) return;
    compose();
    if (!writeAt(&state, "state file", recBuf, kRecord, 0) && flush && (must || flushNs < kFlushBudgetNs)) flushFile(&state);
}

static void field(const char *rec, const char *key, char *out, size_t size)
{
    size_t k = strlen(key);
    for (const char *p = rec; *p; ) {
        if (!strncmp(p, key, k) && p[k] == ' ') {
            p += k + 1;
            size_t i = 0;
            while (*p && *p != '\n' && i + 1 < size) out[i++] = *p++;
            out[i] = 0;
            return;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    out[0] = 0;
}

void persist_init(IOService *svc)
{
    if (!lock) lock = IOLockAlloc();
    if (!recBuf) recBuf = (char *)IOMallocZero(kRecord);
    if (!writerLock) writerLock = IOLockAlloc();
    trace_init();
    uint64_t m = mk_boot_arg("nvc_sync", LOG_STAGES);
    mode = m <= LOG_ALL_LINES ? (int)m : LOG_STAGES;
    owner = svc;
}

// ---- the flusher ----------------------------------------------------------------------------------------------
static void flusher(void *)
{
    uint64_t lastConsole = mk_now_ns();
    while (!flushStop) {
        IOSleep(250);
        if (dirty) {
            lockRec();
            writeLocked(flushDrive, false);
            unlockRec();
        }
        if (watching && mk_now_ns() - lastConsole >= 2000000000ULL) {
            char st[128], last[200];
            lastConsole = mk_now_ns();
            getStage(st);
            lastTrace(last, sizeof(last));
            mk_console("nvclean: %s, %llu s; last: %s", st,
                       (unsigned long long)((mk_now_ns() - watchStartNs) / 1000000000ULL), last);
        }
    }
    flushRun = false;
}

void mk_trace_watch(int on)
{
    if (on) watchStartNs = mk_now_ns();
    watching = on != 0;
}

// Waits for the Data volume to take writes, then reads the previous boot's record. No time limit as long as nobody has asked for
// the screen: a slow disk or a busy machine may need more than 30 s (2026-12-24: the desktop then did without the card for the
// whole start), and WindowServer comes after the volume. If it is there without one (the installer), timeout_ms ends the wait.
// Returns 0 when the card may be started, -1 when repeated unfinished starts say it must not.
int persist_open(uint32_t timeout_ms)
{
    uint64_t t0 = mk_now_ns();
    int e = 0;
    ctx = vfs_context_create(nullptr);
    for (;;) {
        e = openFile(&state, kPath, O_CREAT);
        if (!e) break;
        // waiting helps while the volume is not mounted yet, not against a full disk or a wrong kind of file
        bool hopeless = e == ENOSPC || e == EDQUOT || e == EISDIR || e == EINVAL || e == ELOOP || e == EIO;
        const uint64_t ms = (mk_now_ns() - t0) / 1000000;
        if (hopeless || (ms >= timeout_ms && screen_wanted())) {
            mk_log("state file: %s not writable after %llu ms (error %d): no record across resets this boot", kPath,
                   (unsigned long long)((mk_now_ns() - t0) / 1000000), e);
            mk_trace_error("state file: %s not writable (error %d): no record across resets this boot", kPath, e);
            vfs_context_rele(ctx);
            ctx = nullptr;
            return 0;
        }
        IOSleep(250);
    }
    mk_log("state file ready after %llu ms", (unsigned long long)((mk_now_ns() - t0) / 1000000));
    mk_trace("state file ready after %llu ms", (unsigned long long)((mk_now_ns() - t0) / 1000000));

    // the previous record, kept whole in nvclean.prev.state before this boot overwrites it
    char *rec = (char *)IOMallocZero(kRecord + 1);
    if (rec) {
        readFile(&state, rec, kRecord);
        size_t len = strnlen(rec, kRecord);
        RecFile prevFile = {};
        if (len && !openFile(&prevFile, kPrevPath, O_CREAT | O_TRUNC)) {
            writeAt(&prevFile, "previous record", rec, (unsigned)len, 0);
            closeFile(&prevFile);
        }
    }
    char prevResult[16] = {}, prevStage[128] = {}, prevAttempts[16] = {}, prevBuild[32] = {};
    if (rec) {
        field(rec, "result", prevResult, sizeof(prevResult));
        field(rec, "stage", prevStage, sizeof(prevStage));
        field(rec, "attempts", prevAttempts, sizeof(prevAttempts));
        field(rec, "build", prevBuild, sizeof(prevBuild));
        IOFree(rec, kRecord + 1);
    }
    unsigned prev = 0;
    for (const char *p = prevAttempts; *p >= '0' && *p <= '9'; p++) prev = prev * 10 + (unsigned)(*p - '0');

    lockRec();
    bootDied = !strcmp(prevResult, "running");
    if (bootDied) {
        bool sameBuild = !strcmp(prevBuild, NVC_BUILD_ID);
        attempts = sameBuild ? prev + 1 : 1;
        if (!sameBuild)
            mk_console("nvclean: the previous boot (build %s) stopped while starting the card; counted once for this "
                       "build %s", prevBuild[0] ? prevBuild : "without an id", NVC_BUILD_ID);
        mk_console("nvclean: the previous boot stopped while starting the card, at: %s (%u such boot%s in a row)",
                   prevStage, attempts, attempts == 1 ? "" : "s");
    } else if (!strcmp(prevResult, "skipped")) {
        // the card has rested for a boot: one more try, and a new build gets all of its own
        attempts = !strcmp(prevBuild, NVC_BUILD_ID) ? kMaxAttempts - 1 : 0;
    } else {
        attempts = 0;
        if (prevResult[0]) mk_log("previous boot: %s at %s", prevResult, prevStage);
    }
    int rc = 0;
    if (attempts >= kMaxAttempts && !mk_boot_arg("nvc_force", 0)) {
        strlcpy(result, "skipped", sizeof(result));
        rc = -1;
    }
    histOpen();
    writeLocked(true, true);
    unlockRec();
    if (owner) owner->setProperty("NVCleanPreviousBoot", prevResult[0] ? prevStage : "none");

    writerStop = false;
    writerRun = true;
    if (!writerLock || mk_thread_start(writer, nullptr)) writerRun = false;
    flushStop = false;
    flushRun = true;
    if (mk_thread_start(flusher, nullptr)) flushRun = false;
    return rc;
}

void persist_result(const char *r)
{
    if (!lock) return;
    mk_trace("result: %s", r);
    mk_trace_pin("record: waited for %u times, %llu ms; %u drive flushes, %llu ms%s", syncWrites, syncNs / 1000000, flushes,
                 flushNs / 1000000, mode == LOG_NONE ? " (nvc_sync=0)" : syncLines == MK_SYNC_ALL ? " (every line)" : "");
    lockRec();
    strlcpy(result, r, sizeof(result));
    if (strcmp(r, "running")) attempts = 0;      // the start finished, whichever way
    histUpdate();
    writeLocked(true, true);
    unlockRec();
}

// ---- which program is this (strikes.h) ---------------------------------------------------------------------------------
extern "C" const uint8_t *cs_get_cdhash(proc_t p);
extern "C" uint64_t proc_uniqueid(proc_t p);
extern "C" vnode_t proc_getexecutablevnode(proc_t p);         // with an iocount

void program_id(uint8_t id[20], uint64_t *process)
{
    bzero(id, 20);
    proc_t const p = proc_self();
    *process = proc_uniqueid(p);
    if (const uint8_t *h = cs_get_cdhash(p)) { memcpy(id, h, 20); proc_rele(p); return; }
    if (vnode_t v = proc_getexecutablevnode(p)) {      // no signature: the file
        struct vnode_attr a;
        VATTR_INIT(&a);
        VATTR_WANTED(&a, va_fsid); VATTR_WANTED(&a, va_fileid);
        vfs_context_t c = vfs_context_create(nullptr);
        if (c && !vnode_getattr(v, &a, c)) { memcpy(id, &a.va_fsid, 4); memcpy(id + 4, &a.va_fileid, 8); }
        if (c) vfs_context_rele(c);
        vnode_put(v);
    }
    id[19] = 1;
    proc_rele(p);
}

// ---- nvclean.accel: whether the desktop may be drawn on the card (accelstate.h) ---------------------------------------
// Text of a fixed size in one sector, on the drive before anything is tried. The companion app reads it for its message.
// One thread writes it as long as the system runs: a failure may come hours after persist_close, and on WindowServer's own
// thread, whose user may not write there.
static const char kAccelPath[] = "/private/var/db/nvclean.accel";
static const unsigned kAccelSize = 512;
static IOLock *accelLock;
static AccelRecord accel;               // under accelLock, as the rest here
static char accelCard[32];              // the card it is about
static char accelWhy[160];
static uint32_t accelAsked, accelDone;
static bool accelKept;

static int accelFile(vfs_context_t c, char *t, bool write)
{
    vnode_t v = nullptr;
    int e = vnode_open(kAccelPath, O_CREAT | FREAD | FWRITE, 0644, 0, &v, c);
    if (e) return e;
    uio_t u = vnode_isreg(v) ? uio_create(1, 0, UIO_SYSSPACE, write ? UIO_WRITE : UIO_READ) : nullptr;
    if (!u) {
        e = EINVAL;
    } else {
        uio_addiov(u, CAST_USER_ADDR_T(t), kAccelSize);
        e = write ? VNOP_WRITE(v, u, IO_SYNC, c) : VNOP_READ(v, u, 0, c);
        if (write && !e && uio_resid(u)) e = ENOSPC;
        uio_free(u);
        if (write && !e) VNOP_IOCTL(v, F_FULLFSYNC, nullptr, 0, c);
    }
    vnode_close(v, FREAD | FWRITE, c);
    return e;
}

static void accelKeeper(void *)
{
    vfs_context_t c = vfs_context_create(nullptr);
    char *t = (char *)IOMallocZero(kAccelSize);
    IOLockLock(accelLock);
    for (;;) {
        while (accelAsked == accelDone) IOLockSleep(accelLock, &accelAsked, THREAD_UNINT);
        const uint32_t n = accelAsked;
        int e = ENOMEM;
        if (c && t) {
            memset(t, '\n', kAccelSize);
            const int len = snprintf(t, kAccelSize, "nvclean-accel 1\nbuild %s\ncard %s\nstate %s\nbad %u\nhung %u\nlate %u\nlost %u\nlostoff %u\nwhy %s\n",
                                     NVC_BUILD_ID, accelCard, kAccelName[accel.state], accel.bad, accel.hung, accel.late, accel.lostAt, accel.lostOff, accelWhy[0] ? accelWhy : "-");
            if (len > 0 && len < (int)kAccelSize) t[len] = '\n';
            IOLockUnlock(accelLock);
            e = accelFile(c, t, true);
            IOLockLock(accelLock);
        }
        if (e) mk_log("acceleration record: write failed (%d)", e);
        accelKept = !e;
        accelDone = n;
        IOLockWakeup(accelLock, &accelDone, false);
    }
}

// accelLock held. Written when it returns true; a disk that takes longer than five seconds is not waited for.
static bool accelKeep(const char *why)
{
    AbsoluteTime until;
    strlcpy(accelWhy, why ? why : "", sizeof(accelWhy));
    const uint32_t mine = ++accelAsked;
    IOLockWakeup(accelLock, &accelAsked, false);
    clock_interval_to_deadline(5, NSEC_PER_SEC, &until);
    while ((int32_t)(accelDone - mine) < 0)
        if (IOLockSleepDeadline(accelLock, &accelDone, until, THREAD_UNINT) == THREAD_TIMED_OUT) return false;
    return accelKept;
}

// On the start-up thread after persist_open, before the card is touched.
int persist_accel_start(bool want, bool force, const char *cardId, int *card, char *why, size_t size)
{
    char b[32] = {}, c[32] = {}, st[16] = {}, bad[8] = {}, hung[8] = {}, late[8] = {}, lost[16] = {}, lostOff[8] = {};
    *card = kCardStart;
    if (!ctx || accelLock) return kAccelNoRecord;       // no Data volume to write to; a second card has no record of its own
    char *t = (char *)IOMallocZero(kAccelSize + 1);
    if (!t || !(accelLock = IOLockAlloc()) || mk_thread_start(accelKeeper, nullptr)) {
        if (t) IOFree(t, kAccelSize + 1);
        return kAccelNoRecord;
    }
    accelFile(ctx, t, false);
    field(t, "build", b, sizeof(b));
    field(t, "state", st, sizeof(st));
    field(t, "card", c, sizeof(c));
    field(t, "bad", bad, sizeof(bad));
    field(t, "hung", hung, sizeof(hung));
    field(t, "late", late, sizeof(late));
    field(t, "lost", lost, sizeof(lost));
    field(t, "lostoff", lostOff, sizeof(lostOff));
    field(t, "why", why, size);
    IOFree(t, kAccelSize + 1);
    IOLockLock(accelLock);
    accel.state = accelStateOf(st);
    accel.bad = bad[0] >= '0' && bad[0] <= '9' ? (uint32_t)(bad[0] - '0') : 0;
    accel.hung = hung[0] >= '0' && hung[0] <= '9' ? (uint32_t)(hung[0] - '0') : 0;
    accel.late = late[0] == '1';
    accel.lostAt = 0;
    for (const char *p = lost; *p >= '0' && *p <= '9'; p++) accel.lostAt = accel.lostAt * 10 + (uint32_t)(*p - '0');
    accel.lostOff = lostOff[0] == '1';
    strlcpy(accelCard, cardId, sizeof(accelCard));
    const bool same = (!strcmp(b, NVC_BUILD_ID) || accel.lostOff) && !strcmp(c, cardId), any = b[0] != 0;
    const AccelRecord before = accel;
    *card = accelCardAtStart(accel, same, force, mk_boot_died());
    const bool stopped = same && accel.state == kAccelTrying;
    const bool leave = *card == kCardLeave;
    const bool use = !leave && want && !force && accelAtStart(accel, true, false);
    if (leave) strlcpy(why, "the card did not finish starting, twice in a row", size);
    else if (stopped && !use) strlcpy(why, "the last start stopped before the desktop had run for a while", size);
    const bool changed = !any || !same || force || use || accel.state != before.state || accel.bad != before.bad || accel.hung != before.hung || accel.late != before.late;
    // a card that never draws the desktop gets a file only when there is something to say
    const bool kept = !changed || (!want && !any && !accel.hung) || accelKeep(use ? "" : why);
    const int rc = leave ? kAccelStaysOff : force || !want ? kAccelNotWanted : !kept ? kAccelNoRecord : use ? kAccelUse
                 : accel.state == kAccelOff ? kAccelStaysOff : kAccelRests;
    IOLockUnlock(accelLock);
    return rc;
}

void persist_accel_result(bool good, const char *why)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    if (good) accelGood(accel); else accelFailed(accel);
    accelKeep(why);
    IOLockUnlock(accelLock);
}

void persist_accel_lost(const char *why, bool shown)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    uint32_t sec, usec;
    mk_wall_time(&sec, &usec);
    accelLost(accel, sec, shown);
    accelKeep(why);
    IOLockUnlock(accelLock);
}

void persist_accel_card(bool late, bool write)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    if (accelCardOver(accel, late) && write) accelKeep(accelWhy[0] ? accelWhy : late ? "the card did not finish starting" : "");
    IOLockUnlock(accelLock);
}

void persist_accel_server(bool there, bool some)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    if (accelServerThere(accel, there, some)) accelKeep("");
    IOLockUnlock(accelLock);
}

void persist_close(void)
{
    watching = false;
    flushStop = true;
    while (flushRun) IOSleep(10);
    if (writerLock) {
        IOLockLock(writerLock);
        writerStop = true;
        IOLockWakeup(writerLock, &writeAsked, true);
        IOLockUnlock(writerLock);
        while (writerRun) IOSleep(10);
    }
    if (lock) {
        lockRec();
        writeLocked(false, false);
        closeFile(&hist);
        closeFile(&state);
        unlockRec();
    }
    if (ctx) { vfs_context_rele(ctx); ctx = nullptr; }
}

// ---- the GPU test's file (src/nvos/gputest.c) -------------------------------------------------------------------
// Opened for each access, with the record's context: nothing holds the volume between two steps of the test.
static const char kGpuPath[] = "/private/var/db/nvclean.gpu";

int mk_report_write(const char *text, uint32_t size)
{
    RecFile f = {};
    if (!ctx) return ENXIO;
    int e = openFile(&f, kGpuPath, O_CREAT);
    if (e) { mk_log("GPU test file: open failed (%d)", e); return e; }
    e = writeAt(&f, "GPU test file", text, size, 0);
    if (!e && !(e = vnode_getwithvid(f.v, f.vid))) {
        e = VNOP_IOCTL(f.v, F_FULLFSYNC, nullptr, 0, ctx);
        vnode_put(f.v);
        if (e) mk_log("GPU test file: the drive did not flush (%d)", e);
        e = 0;                  // written all the same, as the record's flushes are taken
    }
    closeFile(&f);
    return e;
}

uint32_t mk_report_read(char *text, uint32_t size)
{
    RecFile f = {};
    if (!ctx || openFile(&f, kGpuPath, 0)) return 0;
    uint32_t n = readFile(&f, text, size);
    closeFile(&f);
    return n;
}

const char *mk_build_id(void) { return NVC_BUILD_ID; }

void mk_breadcrumb(const char *s)
{
    if (!lock) return;
    if (traceLock) IOSimpleLockLock(traceLock);
    strlcpy(stage, s, sizeof(stage));
    if (traceLock) IOSimpleLockUnlock(traceLock);
    mk_trace("stage: %s", s);
    if (!slow) syncWrite();
    if (owner) owner->setProperty("NVCleanStage", s);
}

// Firmware too large for the kext (src/nvos/firmware.c), read whole from the Data volume by the start-up thread, which
// has waited for that volume (persist_open). Read only; the caller checks size and SHA-256.
int mk_file_read(const char *path, uint64_t max, uint8_t **data, uint64_t *size)
{
    vfs_context_t c = vfs_context_create(nullptr);
    vnode_t v = nullptr;
    uint8_t *buf = nullptr, extra;
    uint64_t got = 0;
    int e;
    *data = nullptr; *size = 0;
    if (!c) return 0;
    e = vnode_open(path, FREAD, 0, 0, &v, c);
    if (e) { mk_trace("file %s: open error %d", path, e); vfs_context_rele(c); return 0; }
    buf = (uint8_t *)mk_alloc(max);
    while (buf && got < max) {
        uint64_t chunk = max - got > (8u << 20) ? (8u << 20) : max - got;
        uio_t u = uio_create(1, (off_t)got, UIO_SYSSPACE, UIO_READ);
        if (!u) break;
        uio_addiov(u, CAST_USER_ADDR_T(buf + got), chunk);
        e = VNOP_READ(v, u, 0, c);
        uint64_t n = chunk - (uint64_t)uio_resid(u);
        uio_free(u);
        if (e || !n) break;
        got += n;
    }
    // one byte more must not be there: a longer file is not this image
    if (buf && got == max) {
        uio_t u = uio_create(1, (off_t)got, UIO_SYSSPACE, UIO_READ);
        if (u) {
            uio_addiov(u, CAST_USER_ADDR_T(&extra), 1);
            if (!VNOP_READ(v, u, 0, c) && uio_resid(u) == 0) got = max + 1;
            uio_free(u);
        }
    }
    vnode_close(v, FREAD, c);
    vfs_context_rele(c);
    if (!buf) return 0;
    if (got > max) {
        mk_trace("file %s: larger than %llu bytes", path, (unsigned long long)max);
        mk_free(buf, max);
        *size = max + 1;
        return 0;
    }
    if (got < max) {
        // shorter than the image: keep it in an allocation of its own size so that mk_free(data, size) matches
        uint8_t *b = got ? (uint8_t *)mk_alloc(got) : nullptr;
        if (b) memcpy(b, buf, got);
        mk_free(buf, max);
        buf = b;
        if (!buf) return 0;
    }
    *data = buf;
    *size = got;
    return 1;
}
