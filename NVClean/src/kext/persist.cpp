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
// Trace lines stay in memory. While the GPU starts, a flusher thread rewrites the record every 250 ms, each stage
// writes it before it begins, and an error line before the thread that traced it goes on. During the display start
// these writes also end with F_FULLFSYNC: IO_SYNC alone does not make the drive empty its cache. So a reset loses at
// most the last 250 ms of lines, never the stage.
// Line by line (nvc_sync=2, nvc_pause, or by itself when the last boot died in the start) every new line is written
// like that, so after a reset the last line is the last step. That is slow: 1900 writes made 15 of the 15.9 s of the
// first display start on a Blackwell card. A writer thread does these: the file system needs about 4 KiB of stack, and
// the threads that trace are deep inside NVIDIA's calls.
// A line that repeats one of the last few lines (a polling loop) only counts, and does not cause a write.
// At the next start the previous record is copied to nvclean.prev.state.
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

static IOLock *lock;                    // the file and the header fields
static thread_t lockOwner;              // who holds lock (a trace made while writing must not write again)
static vnode_t vp;
static vfs_context_t ctx;
static char stage[128] = "loaded";
static char result[16] = "running";
static unsigned attempts;
static IOService *owner;
static char *recBuf;                    // kRecord bytes, composed under lock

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
static volatile int syncLines;          // MK_SYNC_*
static volatile bool flushDrive;
static const uint64_t kFlushBudgetNs = 15000000000ULL;     // a slow drive must not use up the start's time limit
static uint64_t flushNs;
static uint32_t flushes, flushFailed;
static volatile uint32_t syncWrites;
static volatile uint64_t syncNs;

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
static void syncWrite(void)
{
    if (!lock || !ml_get_interrupts_enabled() || ml_at_interrupt_context() || lockOwner == current_thread()) return;
    uint64_t t0 = mk_now_ns();
    if (!writerRun || current_thread() == writerThread) {
        lockRec();
        writeLocked();
        unlockRec();
    } else {
        IOLockLock(writerLock);
        uint64_t mine = ++writeAsked;
        IOLockWakeup(writerLock, &writeAsked, true);
        while (writeDone < mine && writerRun) IOLockSleep(writerLock, &writeDone, THREAD_UNINT);
        IOLockUnlock(writerLock);
    }
    syncWrites++;
    syncNs += mk_now_ns() - t0;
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
    // what was traced so far goes out under the stricter of the old and the new setting
    flushDrive = flushDrive || drive;
    if (syncLines || lines) syncWrite();
    flushDrive = drive != 0;
    syncLines = lines;
}

int mk_start_died(void) { return attempts != 0; }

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

static int writeFile(vnode_t v, const char *buf, unsigned len)
{
    uio_t u = uio_create(1, 0, UIO_SYSSPACE, UIO_WRITE);
    if (!u) return ENOMEM;
    uio_addiov(u, CAST_USER_ADDR_T(buf), len);
    int e = VNOP_WRITE(v, u, IO_SYNC, ctx);
    uio_free(u);
    if (!e && flushDrive && flushNs < kFlushBudgetNs) {
        uint64_t t0 = mk_now_ns();
        if (VNOP_IOCTL(v, F_FULLFSYNC, nullptr, 0, ctx)) flushFailed++;
        flushNs += mk_now_ns() - t0;
        flushes++;
    }
    return e;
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
        uio_t u = uio_create(1, 0, UIO_SYSSPACE, UIO_READ);
        if (u) {
            uio_addiov(u, CAST_USER_ADDR_T(rec), kRecord);
            VNOP_READ(vp, u, 0, ctx);
            uio_free(u);
        }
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
    lockRec();
    strlcpy(result, r, sizeof(result));
    if (strcmp(r, "running")) attempts = 0;      // the start finished, whichever way
    writeLocked();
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
    if (vp) { vnode_close(vp, FWRITE, ctx); vp = nullptr; }
    if (ctx) { vfs_context_rele(ctx); ctx = nullptr; }
}

void mk_breadcrumb(const char *s)
{
    if (!lock) return;
    mk_trace("stage: %s", s);
    lockRec();
    strlcpy(stage, s, sizeof(stage));
    writeLocked();
    unlockRec();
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
