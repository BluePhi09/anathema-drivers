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
// While the GPU starts, a flusher thread rewrites the record every 250 ms. In the synchronous window (from the end of
// rm_init_adapter to the end of the display start, or the whole start with nvc_sync=2) every new trace line is also
// written before the thread that traced it goes on, so after a reset the last line is the last step. A writer thread
// does it: the file system needs about 4 KiB of stack, and these threads are deep inside NVIDIA's calls. During the
// display start each write also ends with F_FULLFSYNC: IO_SYNC alone does not make the drive empty its cache.
// A line that repeats one of the last few lines (a polling loop) only counts, and does not cause a write.
// At the next start the previous record is copied to nvclean.prev.state.
// Waiting for the disk has limits: 5 s for one write and a third of the start's time limit for all of them. Past
// either, or from the beginning with nvc_sync=0, nobody waits any more and the flusher alone writes.
//
// /private/var/db/nvclean.history has one line for each boot with this driver, oldest first, the last kHistMax boots:
// build, date (UTC, as the kernel's clock has it), result, time until lit, mode, time spent waiting for the record, last
// stage, reason of the restart before it. The line is there, as 'running', before the card is touched, and is rewritten in
// place at every stage; the next boot turns a 'running' it finds into 'DIED'.
//
// A start that finds "running" from the previous boot knows that boot died at that stage. After kMaxAttempts such
// boots in a row with the same build the card is not started (the boot screen stays) until boot-arg nvc_force=1 or
// the file is deleted. A boot that died with another build counts as one.
#ifndef NVC_BUILD_ID
#define NVC_BUILD_ID "unknown"
#endif
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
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
static vnode_t vp;
static vfs_context_t ctx;
static char stage[128] = "loaded";
static char result[16] = "running";
static unsigned attempts;
static IOService *owner;
static char *recBuf;                    // kRecord bytes, composed under lock
static vnode_t histVp;                  // the history, and this boot's line in it (all under lock)
static off_t histAt;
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
static volatile bool dirty;
static volatile bool syncOn, flushDrive;
static const uint64_t kFlushBudgetNs = 15000000000ULL;     // a slow drive must not use up the start's time limit
static uint64_t flushNs;
static uint32_t flushes, flushFailed;
static volatile uint32_t syncWrites;
static volatile uint64_t syncNs;
static const uint64_t kWaitNs = 5000000000ULL;             // the longest wait for one write
static bool fast;                       // nvc_sync=0: no waiting at all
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
static void writeLocked(void);

// The writer: one thread that writes the record whenever a tracing thread asks, and tells it when the write is done.
static IOLock *writerLock;
static thread_t writerThread;
static volatile bool writerRun, writerStop;
static uint64_t writeAsked, writeDone;      // under writerLock

static void writer(void *)
{
    IOLockLock(writerLock);
    writerThread = current_thread();
    while (!writerStop) {
        if (writeDone == writeAsked) { IOLockSleep(writerLock, &writeAsked, THREAD_UNINT); continue; }
        uint64_t upTo = writeAsked;
        IOLockUnlock(writerLock);
        lockRec();
        writeLocked();
        unlockRec();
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
    syncOn = flushDrive = false;        // first: the line below must not wait again
    mk_trace_pin_error("record: %s (%u waits, %llu ms so far): not waiting for the disk any more", why, syncWrites,
                       syncNs / 1000000);
}

static void waited(uint64_t t0)
{
    syncWrites++;
    syncNs += mk_now_ns() - t0;
    if (syncOn && syncNs > mk_start_limit_s() * 1000000000ULL / 3) tooSlow("the disk is slow");
}

static void syncWrite(void)
{
    if (!lock || !ml_get_interrupts_enabled() || ml_at_interrupt_context() || lockOwner == current_thread()) return;
    uint64_t t0 = mk_now_ns();
    bool stuck = false;
    if (!writerRun || current_thread() == writerThread) {
        lockRec();
        writeLocked();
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
    IOSimpleLockUnlock(traceLock);
    if (added && syncOn) syncWrite();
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

void mk_trace_sync(int on)
{
    if (fast || slow) on = 0;
    flushDrive = on == 2;
    syncOn = on != 0;
    if (syncOn) syncWrite();
}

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

// Composes the record into recBuf (lock held).
static void compose(void)
{
    Out o = { recBuf, kRecord - 1, 0 };
    char *b = recBuf;
    size_t cap = o.cap;
    o.put("nvclean 2\nbuild %s\nresult %s\nattempts %u\nstage %s\nboot_ms %llu\nload_ms %llu\nsync_writes %u %llu\nflushes %u %llu failed %u\n",
        NVC_BUILD_ID, result, attempts, stage, (unsigned long long)(mk_now_ns() / 1000000), (unsigned long long)(mk_load_ns() / 1000000),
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
        dirty = false;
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

static void flushFile(vnode_t v)
{
    uint64_t t0 = mk_now_ns();
    if (VNOP_IOCTL(v, F_FULLFSYNC, nullptr, 0, ctx)) flushFailed++;
    flushNs += mk_now_ns() - t0;
    flushes++;
}

static int writeAt(vnode_t v, const char *buf, unsigned len, off_t at)
{
    uio_t u = uio_create(1, at, UIO_SYSSPACE, UIO_WRITE);
    if (!u) return ENOMEM;
    uio_addiov(u, CAST_USER_ADDR_T(buf), len);
    int e = VNOP_WRITE(v, u, IO_SYNC, ctx);
    uio_free(u);
    return e;
}

static unsigned readFile(vnode_t v, char *buf, unsigned len)
{
    uio_t u = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
    if (!u) return 0;
    uio_addiov(u, CAST_USER_ADDR_T(buf), len);
    int e = VNOP_READ(v, u, 0, ctx);
    unsigned n = e ? 0 : len - (unsigned)uio_resid(u);
    uio_free(u);
    return n;
}

static int writeFile(vnode_t v, const char *buf, unsigned len)
{
    int e = writeAt(v, buf, len, 0);
    if (!e && flushDrive && flushNs < kFlushBudgetNs) flushFile(v);
    return e;
}

// ---- the history ----------------------------------------------------------------------------------------------
static void histCompose(char *l)
{
    char lit[16] = "-";
    if (litMs) snprintf(lit, sizeof(lit), "%llu.%03llu s", litMs / 1000, litMs % 1000);
    Out o = { l, kHistLine - 1, 0 };
    o.put("%-12s %-19s %-8s lit %-9s %-22s log %5llu ms | %.48s | before: %s", NVC_BUILD_ID, histDate, result, lit,
          histMode[0] ? histMode : "-", (unsigned long long)(syncNs / 1000000), stage, histRestart[0] ? histRestart : "-");
    memset(l + o.n, ' ', kHistLine - o.n);
    l[kHistLine - 1] = '\n';
}

static void histUpdate(void)
{
    static char l[kHistLine + 1];
    if (!histVp) return;
    histCompose(l);
    int e = writeAt(histVp, l, kHistLine, histAt);
    if (e) { mk_log("history file: write failed (%d)", e); vnode_close(histVp, FREAD | FWRITE, ctx); histVp = nullptr; }
}

static void histNow(void)
{
    uint32_t sec, usec;
    mk_wall_time(&sec, &usec);
    uint32_t days = sec / 86400, s = sec % 86400, z = days + 719468, era = z / 146097, doe = z - era * 146097;
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    snprintf(histDate, sizeof(histDate), "%04u-%02u-%02u %02u:%02u:%02u", yoe + era * 400 + (m <= 2), m, d, s / 3600,
             s / 60 % 60, s % 60);
}

// Reads the history, keeps its last kHistMax - 1 boots, adds this one and writes it back (lock held). The file is only cut
// when it was longer than it ever gets from us: a crash here otherwise leaves the old lines.
static void histOpen(void)
{
    const unsigned cap = (kHistMax + 1) * kHistLine;        // a comment line and the boots
    char *in = (char *)IOMallocZero(cap + 1), *out = (char *)IOMallocZero(cap);
    vnode_t v = nullptr;
    histNow();
    if (in && out && !vnode_open(kHistPath, O_CREAT | FREAD | FWRITE, 0644, 0, &v, ctx)) {
        unsigned got = readFile(v, in, cap + 1), n = 0, skip, k = 0;
        if (got > cap) {
            vnode_close(v, FREAD | FWRITE, ctx);
            v = nullptr;
            if (vnode_open(kHistPath, O_CREAT | O_TRUNC | FREAD | FWRITE, 0644, 0, &v, ctx)) v = nullptr;
            got = cap;
        }
        // twice over the lines: count the boots, then copy the last ones
        for (int pass = 0; pass < 2 && v; pass++) {
            skip = n > kHistMax - 1 ? n - (kHistMax - 1) : 0;
            if (pass) {
                int c = snprintf(out, kHistLine, "# nvclean, one line for each boot, oldest first: build, date (UTC), result, "
                                 "time until lit, mode, waiting for the log | last stage | why the PC restarted before it");
                memset(out + c, ' ', kHistLine - c);
                out[kHistLine - 1] = '\n';
                k = 1;
            }
            for (unsigned i = 0; i < got; ) {
                unsigned e = i;
                while (e < got && in[e] != '\n') e++;
                unsigned len = e - i;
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
                i = e + 1;
            }
        }
        if (v) {
            histCompose(out + k * kHistLine);
            int e = writeAt(v, out, (k + 1) * kHistLine, 0);
            if (!e) { histVp = v; histAt = k * kHistLine; flushFile(v); }
            else { mk_log("history file: write failed (%d)", e); vnode_close(v, FREAD | FWRITE, ctx); }
        }
    }
    if (!histVp) mk_trace_error("no history line for this boot: %s could not be written", kHistPath);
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

static void writeLocked(void)
{
    if (!lock) return;
    if (!vp || !recBuf) return;
    compose();
    int e = writeFile(vp, recBuf, kRecord);
    if (e) mk_log("state file: write failed (%d)", e);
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
    fast = mk_boot_arg("nvc_sync", 1) == 0;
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
            writeLocked();
            unlockRec();
        }
        if (watching && mk_now_ns() - lastConsole >= 2000000000ULL) {
            char st[128], last[200];
            lastConsole = mk_now_ns();
            lockRec();
            strlcpy(st, stage, sizeof(st));
            unlockRec();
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

// Waits (up to timeout_ms) for the Data volume to take writes, then reads the previous boot's record.
// Returns 0 when the card may be started, -1 when repeated unfinished starts say it must not.
int persist_open(uint32_t timeout_ms)
{
    uint64_t t0 = mk_now_ns();
    int e = 0;
    ctx = vfs_context_create(nullptr);
    for (;;) {
        e = vnode_open(kPath, O_CREAT | FREAD | FWRITE, 0644, 0, &vp, ctx);
        if (!e) break;
        vp = nullptr;
        if ((mk_now_ns() - t0) / 1000000 >= timeout_ms) {
            mk_log("state file: %s not writable after %u ms (error %d): no record across resets this boot", kPath,
                   timeout_ms, e);
            return 0;
        }
        IOSleep(250);
    }
    mk_log("state file ready after %llu ms", (unsigned long long)((mk_now_ns() - t0) / 1000000));
    mk_trace("state file ready after %llu ms", (unsigned long long)((mk_now_ns() - t0) / 1000000));

    // the previous record, kept whole in nvclean.prev.state before this boot overwrites it
    char *rec = (char *)IOMallocZero(kRecord + 1);
    if (rec) {
        readFile(vp, rec, kRecord);
        size_t len = strnlen(rec, kRecord);
        if (len) {
            vnode_t pv = nullptr;
            if (!vnode_open(kPrevPath, O_CREAT | O_TRUNC | FWRITE, 0644, 0, &pv, ctx)) {
                writeFile(pv, rec, (unsigned)len);
                vnode_close(pv, FWRITE, ctx);
            }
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
    if (!strcmp(prevResult, "running")) {
        bool sameBuild = !strcmp(prevBuild, NVC_BUILD_ID);
        attempts = sameBuild ? prev + 1 : 1;
        if (!sameBuild)
            mk_console("nvclean: the previous boot (build %s) stopped while starting the card; counted once for this "
                       "build %s", prevBuild[0] ? prevBuild : "without an id", NVC_BUILD_ID);
        mk_console("nvclean: the previous boot stopped while starting the card, at: %s (%u such boot%s in a row)",
                   prevStage, attempts, attempts == 1 ? "" : "s");
    } else if (!strcmp(prevResult, "skipped")) {
        attempts = !strcmp(prevBuild, NVC_BUILD_ID) ? prev : 0;     // a new build gets its own tries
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
    writeLocked();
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
                 flushNs / 1000000, fast ? " (nvc_sync=0)" : "");
    lockRec();
    strlcpy(result, r, sizeof(result));
    if (strcmp(r, "running")) attempts = 0;      // the start finished, whichever way
    histUpdate();
    writeLocked();
    if (vp) flushFile(vp);
    unlockRec();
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
        writeLocked();
        unlockRec();
    }
    if (histVp) { vnode_close(histVp, FREAD | FWRITE, ctx); histVp = nullptr; }
    if (vp) { vnode_close(vp, FREAD | FWRITE, ctx); vp = nullptr; }
    if (ctx) { vfs_context_rele(ctx); ctx = nullptr; }
}

void mk_breadcrumb(const char *s)
{
    if (!lock) return;
    mk_trace("stage: %s", s);
    uint64_t t0 = mk_now_ns();
    if (slow) {                                 // the lock may be held by a write that hangs
        if (!IOLockTryLock(lock)) return;
        strlcpy(stage, s, sizeof(stage));
        IOLockUnlock(lock);
        return;
    }
    lockRec();
    strlcpy(stage, s, sizeof(stage));
    histUpdate();
    writeLocked();
    unlockRec();
    waited(t0);
    if (owner) owner->setProperty("NVCleanStage", s);
}
