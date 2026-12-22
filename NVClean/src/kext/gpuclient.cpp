// gpuclient.cpp: the GPU user client (AnathemaGPU.h, docs/GPU-INTERFACE.md) on NVCleanGPU.
//
// One connection = one device context: its own RM client and VA space (src/nvos/accel.c), its own handles for buffer
// objects, channels and sync objects. This file checks arguments, keeps the handle tables and the lifetime rules,
// owns the sync objects (gpusync.cpp) and the CPU mappings; the RM work is behind accel.h.
//
// Locks: one per connection (tables), none device-wide on the submit path. Waits never hold a connection's lock.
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
#include <mach/vm_param.h>
#include "kext.h"
#include "gpusync.h"
#include "surffence.h"
#include "scantwin.h"
#include "../accel.h"


static_assert(sizeof(IOUserClient) == 0xd8, "IOUserClient size differs from the 27.3 KDK");

static const uint64_t kSurfaceFenceBudgetNs = 50000000ULL;   // the display's wait per frame (AnathemaNouveau's)
static const uint32_t kSyncMax = 256, kPushMax = 512, kBindOpsMax = 4096, kHandlesMax = 1u << 20;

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
    char name[32];
    // nvc_worklog: where the time goes, since the last line; pollLock. busyFrom: work is out since then (0: none is)
    uint64_t busyFrom, busyNs, toldAt, heldNs;
};

static IOLock *pollLock;
static Chan *liveChans;
static bool pollRunning;
static int pollEvent;
static uint32_t chanIds;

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

static bool orphansLeft(void);
static void orphansSweep(void);
static void pollThread(void *)
{
    uint64_t nextTell = 0, nextSweep = 0;
    IOLockLock(pollLock);
    for (;;) {
        // closed buffers that a program still mapped: their pages go (and stop counting) once a sweep finds them unmapped
        const bool orphan = orphansLeft();
        if (orphan && mach_absolute_time() >= nextSweep) {
            IOLockUnlock(pollLock);
            orphansSweep();
            IOLockLock(pollLock);
            clock_interval_to_deadline(1, kSecondScale, &nextSweep);
        }
        bool busy = false, untold = false;
        bool tell = workLog() && mach_absolute_time() >= nextTell;
        for (Chan *c = liveChans; c; c = c->nextLive) {
            uint64_t done = nvc_accel_chan_completed(c->nv);
            gsync_fence_complete(c->fence, done);
            if (!c->lost && nvc_accel_chan_error(c->nv)) { c->lost = true; gsync_fence_lost(c->fence); }
            if (!c->lost && done < c->submitted) busy = true;
            else if (c->busyFrom) { c->busyNs += mk_now_ns() - c->busyFrom; c->busyFrom = 0; }
            if (done == c->told) continue;
            if (tell) { chanTell(c, done, ""); c->told = done; }
            else untold = true;
        }
        if (tell) clock_interval_to_deadline(workLog(), kSecondScale, &nextTell);
        if (busy) {
            uint64_t deadline;
            clock_interval_to_deadline(2, kMillisecondScale, &deadline);
            IOLockSleepDeadline(pollLock, &pollEvent, deadline, THREAD_UNINT);
        } else if (untold && workLog()) {
            IOLockSleepDeadline(pollLock, &pollEvent, orphan && nextSweep < nextTell ? nextSweep : nextTell, THREAD_UNINT);
        } else if (orphan) {
            IOLockSleepDeadline(pollLock, &pollEvent, nextSweep, THREAD_UNINT);
        } else {
            IOLockSleep(pollLock, &pollEvent, THREAD_UNINT);
        }
    }
}

// from the GPU's interrupt thread at each non-stall interrupt: wake the thread above, nothing else
static void pollNotify(void) { if (pollLock) IOLockWakeup(pollLock, &pollEvent, false); }

static bool pollInit(void)
{
    if (!pollLock) pollLock = IOLockAlloc();
    if (!pollLock) return false;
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
    return true;
}

static void pollAdd(Chan *c)
{
    c->pid = proc_selfpid();
    proc_selfname(c->name, sizeof(c->name));
    IOLockLock(pollLock);
    c->id = ++chanIds;
    c->nextLive = liveChans;
    liveChans = c;
    IOLockUnlock(pollLock);
}

static void pollRemove(Chan *c)
{
    IOLockLock(pollLock);
    for (Chan **pp = &liveChans; *pp; pp = &(*pp)->nextLive)
        if (*pp == c) { *pp = c->nextLive; break; }
    IOLockUnlock(pollLock);
}

static void pollKick(Chan *c, uint64_t from, uint64_t held)
{
    IOLockLock(pollLock);
    if (!c->busyFrom) c->busyFrom = from;       // finished already: the poller, woken here, closes it at once
    c->heldNs += held;
    IOLockWakeup(pollLock, &pollEvent, false);
    IOLockUnlock(pollLock);
}

// ---- limits, per process and in total ---------------------------------------------------------------------------------
// Any program of the console user may open this interface, and the system memory it asks for is wired, so without a bound
// one program could pin most of the machine's memory, or take every channel and all of VRAM from WindowServer. Each kind
// has a limit per process (all its connections together) and one for all processes together; past either the call fails
// with kIOReturnNoResources, as a full VRAM does, and the log says which limit it was. Boot args, 0 = the default:
// nvc_lim_sys, nvc_lim_vram (MiB) and nvc_lim_chan per process; nvc_lim_sys_all, nvc_lim_vram_all, nvc_lim_chan_all in total.
// System memory stays counted for as long as its pages are: a mapping the program keeps after BO_CLOSE keeps them
// (see Bo below), so a closed buffer that is still mapped waits in the orphan list until its last mapping is gone.
enum { kSys, kVram, kChan, kKinds };
struct Use {
    const void *task;               // the process: every connection of the same task shares this
    int pid;
    uint32_t conns, refused;        // refused: log lines so far, a few a process
    uint64_t n[kKinds];
    Use *next;
    char name[32];
};
struct Bo;
static IOLock *useLock;             // a leaf: nothing else is locked while it is held
static Use *uses;
static Bo *orphans;
static bool limitsSet;
static uint64_t useAll[kKinds], limOne[kKinds], limAll[kKinds];
static const char *const kKindName[kKinds] = { "system memory", "video memory", "channels" };
static const char *const kArgOne[kKinds] = { "nvc_lim_sys", "nvc_lim_vram", "nvc_lim_chan" };
static const char *const kArgAll[kKinds] = { "nvc_lim_sys_all", "nvc_lim_vram_all", "nvc_lim_chan_all" };

// Defaults: a quarter of the memory per process and half in all (AnathemaVirtGPU wires at most a quarter for its guest
// blobs), three quarters of VRAM per process so that WindowServer always finds some, 32 channels a process (a Metal
// device makes a few) and 256 in all.
static void limitsInit(uint64_t vram)
{
    if (!vram) vram = ~0ull;        // unknown: the card itself refuses what does not fit
    const uint64_t one[kKinds] = { max_mem / 4, vram / 4 * 3, 32 }, all[kKinds] = { max_mem / 2, vram, 256 };
    uint64_t o[kKinds], a[kKinds];
    for (int k = 0; k < kKinds; k++) {
        const uint64_t unit = k == kChan ? 1 : 1ull << 20;
        o[k] = mk_boot_arg(kArgOne[k], 0) * unit; if (!o[k]) o[k] = one[k];
        a[k] = mk_boot_arg(kArgAll[k], 0) * unit; if (!a[k]) a[k] = all[k];
    }
    IOLockLock(useLock);
    bool first = !limitsSet;
    if (first) { memcpy(limOne, o, sizeof o); memcpy(limAll, a, sizeof a); limitsSet = true; }
    IOLockUnlock(useLock);
    if (first)
        mk_log("client: limits per process / in total: system memory %llu / %llu MiB, video memory %llu / %llu MiB, channels %llu / %llu",
               (unsigned long long)(o[kSys] >> 20), (unsigned long long)(a[kSys] >> 20), (unsigned long long)(o[kVram] >> 20),
               (unsigned long long)(a[kVram] >> 20), (unsigned long long)o[kChan], (unsigned long long)a[kChan]);
}

static Use *useJoin(const void *task)
{
    Use *spare = (Use *)IOMallocZero(sizeof(Use)), *u;
    if (!spare) return nullptr;
    IOLockLock(useLock);
    for (u = uses; u && u->task != task; u = u->next) {}
    if (!u) {
        u = spare; spare = nullptr;
        u->task = task; u->pid = proc_selfpid(); proc_selfname(u->name, sizeof(u->name));
        u->next = uses; uses = u;
    }
    u->conns++;
    IOLockUnlock(useLock);
    if (spare) IOFree(spare, sizeof(Use));
    return u;
}

// useLock held: a process with no connection and nothing counted goes
static Use *useUnlinkIfIdle(Use *u)
{
    if (u->conns || u->n[kSys] || u->n[kVram] || u->n[kChan]) return nullptr;
    for (Use **pp = &uses; *pp; pp = &(*pp)->next) if (*pp == u) { *pp = u->next; break; }
    return u;
}

// useLock held; the process to free, if it went
static Use *useRefundLocked(Use *u, int k, uint64_t n)
{
    u->n[k] -= n; useAll[k] -= n;
    return useUnlinkIfIdle(u);
}

static void useRefund(Use *u, int k, uint64_t n)
{
    IOLockLock(useLock);
    Use *gone = useRefundLocked(u, k, n);
    IOLockUnlock(useLock);
    if (gone) IOFree(gone, sizeof(Use));
}

static void orphansSweep(void);
// false: refused, and said so in the log (the first few times a process)
static bool useCharge(Use *u, int k, uint64_t n)
{
    if (k == kSys) orphansSweep();          // closed buffers whose last mapping is gone count no more
    IOLockLock(useLock);
    const bool one = u->n[k] + n > limOne[k], ok = !one && useAll[k] + n <= limAll[k];
    if (ok) { u->n[k] += n; useAll[k] += n; }
    const bool tell = !ok && u->refused < 8 && ++u->refused;
    const uint64_t had = one ? u->n[k] : useAll[k], lim = one ? limOne[k] : limAll[k];
    IOLockUnlock(useLock);
    if (tell) {
        const bool mib = k != kChan;
        mk_log("client: %s[%d]: %s refused: %llu%s more would pass the limit %s of %llu%s (%llu in use; boot arg %s)",
               u->name, u->pid, kKindName[k], (unsigned long long)(mib ? (n + (1 << 20) - 1) >> 20 : n), mib ? " MiB" : "",
               one ? "per process" : "for all processes", (unsigned long long)(mib ? lim >> 20 : lim), mib ? " MiB" : "",
               (unsigned long long)(mib ? had >> 20 : had), one ? kArgOne[k] : kArgAll[k]);
    }
    return ok;
}

static void useLeave(Use *u)
{
    orphansSweep();
    IOLockLock(useLock);
    u->conns--;
    Use *gone = useUnlinkIfIdle(u);
    IOLockUnlock(useLock);
    if (gone) IOFree(gone, sizeof(Use));
}

// ---- per-connection objects ------------------------------------------------------------------------------------------
struct Bo {
    nvc_accel_bo *nv;
    // System memory: the pages, and the only CPU view there is. A mapping a program leaves behind, or copies, keeps these pages
    // (they are a VM object of their own), so they never become anyone else's. A range of BAR1 would: it shows whatever
    // buffer is there next, and IOKit does not tell a driver when the last copy of a mapping is gone. So VRAM has no CPU view.
    IOBufferMemoryDescriptor *buf;
    uint64_t size;
    uint32_t domain, tileMode, tileFlags;
    uint32_t binds;                 // VA mappings of it: freed only when 0 and closed
    bool closed;
    Use *use;                       // its process, which it counts in (kSys if buf, else kVram)
    Bo *nextOrphan;                 // useLock: freed, but a mapping still holds buf
};

static void boRelease(Bo *b, bool counted = true)
{
    const uint64_t size = b->size;
    Use *u = counted ? b->use : nullptr;
    const int k = b->buf ? kSys : kVram;
    if (b->buf) { b->buf->complete(); b->buf->release(); }
    IOFree(b, sizeof(*b));
    if (u) useRefund(u, k, size);
}

// The RM side goes now; the pages go with the last mapping. Once a buffer is closed nothing can map it again (no handle),
// so a reference count of 1 is ours alone and stays so.
static void boFree(nvc_accel_conn *conn, Bo *b)
{
    nvc_accel_bo_free(conn, b->nv);
    b->nv = nullptr;
    if (b->buf && b->buf->getRetainCount() > 1) {
        IOLockLock(useLock);
        b->nextOrphan = orphans; orphans = b;
        IOLockUnlock(useLock);
        IOLockLock(pollLock);           // the poller looks for it under this lock before it sleeps
        IOLockWakeup(pollLock, &pollEvent, false);
        IOLockUnlock(pollLock);
        return;
    }
    boRelease(b);
}

static bool orphansLeft(void) { return __atomic_load_n(&orphans, __ATOMIC_RELAXED) != nullptr; }

static void orphansSweep(void)
{
    Bo *done = nullptr;
    Use *gone[8];
    uint32_t ngone = 0;
    IOLockLock(useLock);
    // counted off here, under the lock, so that a charge in another thread never sees pages that are on their way out
    for (Bo **pp = &orphans; *pp;) {
        Bo *b = *pp;
        if (b->buf->getRetainCount() > 1 || (b->use && ngone == 8)) { pp = &b->nextOrphan; continue; }
        *pp = b->nextOrphan;
        b->nextOrphan = done; done = b;
        if (b->use) if (Use *u = useRefundLocked(b->use, kSys, b->size)) gone[ngone++] = u;
    }
    IOLockUnlock(useLock);
    while (Bo *b = done) { done = b->nextOrphan; boRelease(b, false); }
    while (ngone) IOFree(gone[--ngone], sizeof(Use));
}

struct Bind { uint64_t va, size, boOffset; Bo *bo; uint32_t kind; };

template <typename T> struct Table {
    T **v = nullptr;
    uint32_t cap = 0;
    T *get(uint64_t h) const { return h && h <= cap ? v[h - 1] : nullptr; }
    uint32_t put(T *p)
    {
        for (uint32_t i = 0; i < cap; i++) if (!v[i]) { v[i] = p; return i + 1; }
        uint32_t ncap = cap ? cap * 2 : 64;
        if (ncap > kHandlesMax) return 0;
        T **n = IONew(T *, ncap);
        if (!n) return 0;
        bzero(n, ncap * sizeof(T *));
        if (v) { memcpy(n, v, cap * sizeof(T *)); IODelete(v, T *, cap); }
        v = n;
        uint32_t h = cap + 1;
        cap = ncap;
        v[h - 1] = p;
        return h;
    }
    T *take(uint64_t h) { T *p = get(h); if (p) v[h - 1] = nullptr; return p; }
    void destroy() { if (v) IODelete(v, T *, cap); v = nullptr; cap = 0; }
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

class NVCleanGPUClient : public IOUserClient {
    OSDeclareDefaultStructors(NVCleanGPUClient)
    task_t task;
    IOLock *lock;
    nvc_accel_conn *conn;
    bool vmReady;
    Table<GSync> syncs;
    Table<Bo> bos;
    Table<Chan> chans;
    Bind *binds;
    uint32_t nbinds, bindCap;
    uint32_t active;
    volatile bool closing;
    uint64_t sfrOwner;              // this connection in the surface fence registry
    NVCleanGPUClient *nextClient;   // every open connection (clientsLock)
    Use *use;                       // what its process has, with all its connections
    bool drew;                      // it had a VA space: closing it takes the task's twins away
    uint32_t calls[AGPU_SELECTOR_LIMIT];    // nvc_clientlog: how often each was called

    IOReturn dispatch(uint32_t sel, IOExternalMethodArguments *a);
    IOReturn dispatchLarge(uint32_t sel, IOExternalMethodArguments *a);
    IOReturn getParam(uint64_t p, uint64_t *v);
    IOReturn syncWait(const agpu_sync_wait *w, const agpu_sync_point *p, uint64_t *first);
    IOReturn syncTransfer(const agpu_sync_transfer *t);
    IOReturn syncExport(uint64_t h, agpu_token *out);
    IOReturn syncImport(const agpu_token *t, uint64_t *h);
    IOReturn vmInit(const agpu_vm_init *a);
    IOReturn boNew(agpu_bo_new *a);
    IOReturn boInfo(uint64_t h, agpu_bo_info *out);
    IOReturn boClose(uint64_t h);
    IOReturn vmBind(const agpu_vm_bind *a);
    IOReturn bindOne(const agpu_vm_bind_op *op);
    IOReturn unmapRange(uint64_t va, uint64_t size);
    IOReturn surfaceWriteFence(const agpu_surface_write_fence *f, uint32_t n);
    IOReturn surfaceTwin(const agpu_surface_twin *t, uint64_t *state);
    IOReturn chanAlloc(agpu_channel_alloc *a);
    IOReturn chanFree(uint64_t h);
    void chanDrop(Chan *c);
    IOReturn execOn(Chan *c, const agpu_exec *e);
    void chanDestroy(Chan *c);
    static void dump(Chan *c, const char *why) { if (!c->dumped) { c->dumped = true; nvc_accel_chan_dump(c->nv, why); } }
    IOReturn exec(const agpu_exec *e);
    IOReturn getSyncs(uint64_t ptr, uint32_t n, SyncRefs *out);
    IOReturn syncMany(uint32_t sel, const void *in, uint32_t n, uint64_t *values);
    void teardown();

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
    IOReturn clientClose() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
};
OSDefineMetaClassAndStructors(NVCleanGPUClient, IOUserClient)

// Root, WindowServer's user (88) and the console user's tasks, as AnathemaVirtGPU decides it.
IOReturn NVCleanGPU::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                   IOUserClient **handler)
{
    if (type != AGPU_CLIENT_TYPE) return IOService::newUserClient(owningTask, securityID, type, properties, handler);
    if (!up || (!nvc_accel_ready() && !nvc_accel_mock())) return kIOReturnNotReady;
    uid_t uid = kauth_cred_getuid(kauth_cred_get());
    if (uid != 0 && uid != 88 && IOUserClient::clientHasPrivilege(owningTask, kIOClientPrivilegeLocalUser) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    if (!gsync_init() || !sfr_init() || !pollInit()) return kIOReturnNoMemory;
    IOLock **globals[] = { &clientsLock, &useLock };
    for (IOLock **g : globals) {
        if (*g) continue;
        IOLock *l = IOLockAlloc();
        if (l && !__sync_bool_compare_and_swap(g, (IOLock *)nullptr, l)) IOLockFree(l);
        if (!*g) return kIOReturnNoMemory;
    }
    NVCleanGPUClient *c = OSTypeAlloc(NVCleanGPUClient);
    if (!c) return kIOReturnNoMemory;
    if (!c->initWithTask(owningTask, securityID, type, properties) || !c->attach(this)) { c->release(); return kIOReturnError; }
    if (!c->start(this)) { c->detach(this); c->release(); return kIOReturnError; }
    *handler = c;
    return kIOReturnSuccess;
}

bool NVCleanGPUClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
    task = owningTask;
    if (task) task_reference(task);
    lock = IOLockAlloc();
    if (!lock) return false;
    sfrOwner = sfr_owner_new();
    if (nvc_accel_mock()) return true;     // no RM: conn stays null, only parameters and syncs work
    if (nvc_accel_open(&conn) != AGPU_OK) return false;
    if (!limitsSet) {
        agpu_device_info di = {};
        limitsInit(nvc_accel_device_info(conn, &di) ? 0 : di.vram_size);
    }
    if (!(use = useJoin(task))) return false;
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
    case AGPU_PARAM_DRIVER: *v = AGPU_DRIVER_NVCLEAN; return kIOReturnSuccess;
    case AGPU_PARAM_EXEC_PUSH_MAX: *v = kPushMax; return kIOReturnSuccess;
    case AGPU_PARAM_SYNC_MAX: *v = kSyncMax; return kIOReturnSuccess;
    case AGPU_PARAM_BIND_OPS_MAX: *v = kBindOpsMax; return kIOReturnSuccess;
    case AGPU_PARAM_BIND_ALIGN: *v = 4096; return kIOReturnSuccess;
    case AGPU_PARAM_SURFACE_FENCE_BUDGET_NS: *v = kSurfaceFenceBudgetNs; return kIOReturnSuccess;
    case AGPU_PARAM_SURFACE_FENCE_PENALTY_NS: *v = kSfrPenaltyNs; return kIOReturnSuccess;
    case AGPU_PARAM_FEATURES: *v = nvc_accel_features() | AGPU_FEATURE_SURFACE_WRITE_FENCE; return kIOReturnSuccess;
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
        rc = gsync_wait(r.p, r.n, f, w->timeout_ns, &hit, &closing);
        *first = hit;
    }
    r.drop();
    // nvc_clientlog: a program waited a second and more for work that is still out
    if (rc == kIOReturnTimeout && clientLog() && w->timeout_ns >= 1000000000ull) {
        IOLockLock(lock);       // keeps every channel in the table alive: CHANNEL_FREE takes one out under it, before it goes
        for (uint32_t i = 0; i < chans.cap; i++)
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
    gsync_transfer(dst, dp, src, sp);
    gsync_unref(src); gsync_unref(dst);
    return kIOReturnSuccess;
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
    uint32_t n = syncs.put(s);
    IOLockUnlock(lock);
    if (!n) { gsync_unref(s); return kIOReturnNoMemory; }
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

IOReturn NVCleanGPUClient::boNew(agpu_bo_new *a)
{
    agpu_bo_info *i = &a->info;
    uint64_t size = (i->size + 4095) & ~4095ULL, align = a->align ? a->align : 4096;
    uint32_t kind = (i->tile_flags >> 8) & 0xff;
    Bo *b;
    int e, charged = -1;            // the kind it counts in, once counted
    if (!size || size > (1ULL << 40) || (align & (align - 1)) || !(i->domain & (AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_GART)))
        return kIOReturnBadArgument;
    if (!vmReady) return kIOReturnNotReady;
    // no AGPU_FEATURE_VRAM_MAP: what the CPU maps is system memory
    if ((i->domain & AGPU_BO_DOMAIN_MAPPABLE) && !(i->domain & AGPU_BO_DOMAIN_GART)) return kIOReturnUnsupported;
    b = (Bo *)IOMallocZero(sizeof(Bo));
    if (!b) return kIOReturnNoMemory;
    b->size = size; b->tileMode = i->tile_mode; b->tileFlags = i->tile_flags;
    if ((i->domain & (AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_MAPPABLE)) == AGPU_BO_DOMAIN_VRAM) {
        // VRAM first, as nouveau's VRAM|GART: system memory only when VRAM is full (or this process's share of it)
        e = AGPU_ENOSPC;
        if (useCharge(use, kVram, size)) {
            charged = kVram;
            if ((e = nvc_accel_bo_vram(conn, size, align, kind, &b->nv))) { useRefund(use, kVram, size); charged = -1; }
        }
        b->domain = AGPU_BO_DOMAIN_VRAM;
        if (e == AGPU_ENOSPC && (i->domain & AGPU_BO_DOMAIN_GART)) e = AGPU_ENOSPC + 100;   // fall through below
    } else {
        e = AGPU_ENOSPC + 100;
    }
    if (e == AGPU_ENOSPC + 100) {
        // System memory: wired pages of our own, described to RM page by page; the same pages are the CPU view
        if (!useCharge(use, kSys, size)) { e = AGPU_ENOSPC; goto failed; }
        charged = kSys;
        b->buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                     kIODirectionInOut | kIOMemoryKernelUserShared, size, 0xFFFFFFFFFFFFF000ULL);
        e = AGPU_ENOMEM;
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
failed:
    if (e) {
        if (b->buf) { b->buf->complete(); b->buf->release(); }
        IOFree(b, sizeof(*b));
        if (charged >= 0) useRefund(use, charged, size);
        return toIOReturn(e);
    }
    b->use = use;
    uint32_t domain = b->domain;
    bool map = b->buf != nullptr;
    IOLockLock(lock);
    uint32_t h = bos.put(b);
    IOLockUnlock(lock);             // from here another thread of the program can close it
    if (!h) { boFree(conn, b); return kIOReturnNoMemory; }
    i->handle = h;
    i->domain = domain | (i->domain & (AGPU_BO_DOMAIN_MAPPABLE | AGPU_BO_DOMAIN_NO_SHARE));
    i->size = size;
    i->offset = 0;
    i->map_handle = map ? h : 0;
    return kIOReturnSuccess;
}

IOReturn NVCleanGPUClient::boInfo(uint64_t h, agpu_bo_info *out)
{
    IOLockLock(lock);
    Bo *b = bos.get(h);
    if (b) {
        bzero(out, sizeof(*out));
        out->handle = (uint32_t)h; out->domain = b->domain; out->size = b->size; out->map_handle = b->buf ? h : 0;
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
    Bo *b = bos.get(type);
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
IOReturn NVCleanGPUClient::unmapRange(uint64_t va, uint64_t size)
{
    uint64_t end = va + size;
    for (uint32_t i = 0; i < nbinds;) {
        Bind b = binds[i];
        uint64_t bend = b.va + b.size;
        if (bend <= va || b.va >= end) { i++; continue; }
        int e = nvc_accel_unmap(conn, b.va, b.size);
        if (e) return toIOReturn(e);
        binds[i] = binds[--nbinds];
        // what is left of it on either side is mapped again
        if (b.va < va && !nvc_accel_map(conn, b.bo->nv, b.boOffset, b.va, va - b.va, b.kind) && nbinds < bindCap)
            binds[nbinds++] = { b.va, va - b.va, b.boOffset, b.bo, b.kind }, b.bo->binds++;
        if (bend > end && !nvc_accel_map(conn, b.bo->nv, b.boOffset + (end - b.va), end, bend - end, b.kind) && nbinds < bindCap)
            binds[nbinds++] = { end, bend - end, b.boOffset + (end - b.va), b.bo, b.kind }, b.bo->binds++;
        if (!--b.bo->binds && b.bo->closed) boFree(conn, b.bo);
    }
    return kIOReturnSuccess;
}

IOReturn NVCleanGPUClient::bindOne(const agpu_vm_bind_op *op)
{
    if ((op->addr | op->range | op->bo_offset) & 4095 || !op->range || op->addr + op->range < op->addr) return kIOReturnBadArgument;
    if (op->op == AGPU_VM_BIND_OP_UNMAP) {
        IOReturn rc = unmapRange(op->addr, op->range);
        if (!rc && (op->flags & AGPU_VM_BIND_SPARSE)) rc = toIOReturn(nvc_accel_sparse(conn, op->addr, op->range, 0));
        return rc;
    }
    if (op->op != AGPU_VM_BIND_OP_MAP) return kIOReturnBadArgument;
    if (op->flags & AGPU_VM_BIND_SPARSE) return toIOReturn(nvc_accel_sparse(conn, op->addr, op->range, 1));
    Bo *b = bos.get(op->handle);
    if (!b) return kIOReturnNotFound;
    if (op->bo_offset + op->range > b->size || op->bo_offset + op->range < op->bo_offset) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < nbinds; i++)
        if (binds[i].va < op->addr + op->range && op->addr < binds[i].va + binds[i].size) return kIOReturnExclusiveAccess;
    if (nbinds + 2 > bindCap) {         // +2: an unmap in the middle of a binding makes two
        uint32_t ncap = bindCap ? bindCap * 2 : 256;
        Bind *n = IONew(Bind, ncap);
        if (!n) return kIOReturnNoMemory;
        if (binds) { memcpy(n, binds, nbinds * sizeof(Bind)); IODelete(binds, Bind, bindCap); }
        binds = n;
        bindCap = ncap;
    }
    uint32_t kind = op->flags & AGPU_VM_BIND_KIND_MASK;
    int e = nvc_accel_map(conn, b->nv, op->bo_offset, op->addr, op->range, kind);
    if (e) return toIOReturn(e);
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
    if (!rc && wait.n) rc = gsync_wait(wait.p, wait.n, GSYNC_WAIT_ALL, UINT64_MAX, nullptr, &closing);
    for (uint32_t i = 0; !rc && i < a->op_count; i += chunk) {
        uint32_t n = a->op_count - i < chunk ? a->op_count - i : chunk;
        if (copyin((user_addr_t)(a->op_ptr + i * sizeof(agpu_vm_bind_op)), ops, n * sizeof(agpu_vm_bind_op))) { rc = kIOReturnBadArgument; break; }
        IOLockLock(lock);
        for (uint32_t k = 0; !rc && k < n; k++) rc = bindOne(&ops[k]);
        IOLockUnlock(lock);
    }
    if (ops) IODelete(ops, agpu_vm_bind_op, chunk);
    for (uint32_t i = 0; !rc && i < sig.n; i++) gsync_signal(sig.s[i], sig.p[i].value);
    wait.drop();
    sig.drop();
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
    if (!t->surface_id || t->op > AGPU_TWIN_CLEAR || t->pad) return kIOReturnBadArgument;
    if (t->op != AGPU_TWIN_SET) return scan_twin(task, t->surface_id, t->op, nullptr, 0, 0, 0, state);
    IOReturn rc = kIOReturnNotFound;
    IOLockLock(clientsLock);
    for (NVCleanGPUClient *c = openClients; c && rc == kIOReturnNotFound; c = c->nextClient) {
        if (c->task != task || !c->drew) continue;
        IOLockLock(c->lock);        // its mappings stay as they are
        if (!c->closing && nvc_accel_mapped(c->conn, t->va, t->size))
            rc = scan_twin(task, t->surface_id, t->op, c->conn, t->va, t->size, t->pitch, state);
        IOLockUnlock(c->lock);
    }
    IOLockUnlock(clientsLock);
    return rc;
}

IOReturn NVCleanGPUClient::surfaceWriteFence(const agpu_surface_write_fence *f, uint32_t n)
{
    uint32_t i, sets = 0;
    IOReturn rc = kIOReturnSuccess;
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
IOReturn NVCleanGPUClient::chanAlloc(agpu_channel_alloc *a)
{
    uint32_t classes[8], subch[8], n = a->nr_subchan;
    if (!vmReady) return kIOReturnNotReady;
    if (n > 8) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < n; i++) { classes[i] = a->subchan[i].grclass; subch[i] = a->subchan[i].handle; }
    if (!useCharge(use, kChan, 1)) return kIOReturnNoResources;
    Chan *c = (Chan *)IOMallocZero(sizeof(Chan));
    if (!c) { useRefund(use, kChan, 1); return kIOReturnNoMemory; }
    c->lock = IOLockAlloc();
    c->fence = gsync_fence_ctx_create();
    IOLockLock(lock);           // a channel's block is mapped in the connection's VA space, as VM_BIND maps buffers
    int e = c->lock && c->fence ? nvc_accel_chan_alloc(conn, a->tt_ctxdma_handle, classes, subch, n, &c->nv) : AGPU_ENOMEM;
    IOLockUnlock(lock);
    if (e) {
        if (c->fence) gsync_fence_ctx_destroy(c->fence);
        if (c->lock) IOLockFree(c->lock);
        IOFree(c, sizeof(*c));
        useRefund(use, kChan, 1);
        return toIOReturn(e);
    }
    pollAdd(c);                 // before it has a handle: from there on another thread can free it
    IOLockLock(lock);
    uint32_t h = chans.put(c);
    IOLockUnlock(lock);
    if (!h) { chanDestroy(c); return kIOReturnNoMemory; }
    a->channel = (int32_t)h;
    return kIOReturnSuccess;
}

// Work still out finishes first (bounded); a channel that does not finish is killed with its RM objects.
void NVCleanGPUClient::chanDestroy(Chan *c)
{
    pollRemove(c);
    if (c->submitted && !c->lost) {
        gsync_fence_complete(c->fence, nvc_accel_chan_completed(c->nv));
        for (int i = 0; i < 5000 && nvc_accel_chan_completed(c->nv) < c->submitted && !nvc_accel_chan_error(c->nv); i++)
            IOSleep(1);
    }
    if (workLog() && c->id) chanTell(c, nvc_accel_chan_completed(c->nv), ", closed");
    IOLockLock(lock);
    if (nvc_accel_chan_error(c->nv)) dump(c, "killed");
    else if (nvc_accel_chan_completed(c->nv) < c->submitted) dump(c, "freed with work still out");
    nvc_accel_chan_free(conn, c->nv);
    IOLockUnlock(lock);
    gsync_fence_ctx_destroy(c->fence);
    IOLockFree(c->lock);
    IOFree(c, sizeof(*c));
    useRefund(use, kChan, 1);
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
    if (wait.n) rc = gsync_wait(wait.p, wait.n, GSYNC_WAIT_ALL, UINT64_MAX, nullptr, &closing);
    const uint64_t t1 = mk_now_ns();
    if (!rc && c->gone) rc = kIOReturnNoDevice;
    if (!rc) {
        IOLockLock(c->lock);
        // room in the ring: one entry per push plus the kernel's completion entry
        while (!rc && nvc_accel_chan_room(c->nv) < e->push_count + 2) {
            if (nvc_accel_chan_error(c->nv) || closing || c->gone) rc = kIOReturnNoDevice;
            else IOSleep(1);
        }
        if (!rc) {
            int err = nvc_accel_chan_push(c->nv, push, e->push_count, &seq);
            if (err) rc = toIOReturn(err);
            else c->submitted = seq;
        }
        IOLockUnlock(c->lock);
    }
    if (!rc) {
        for (uint32_t i = 0; i < sig.n; i++) gsync_bind(sig.s[i], sig.p[i].value, c->fence, seq);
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
    // without an RM connection (nvc_mock) only parameters and sync objects
    if (!conn && sel != AGPU_GETPARAM && !(sel >= AGPU_SYNC_CREATE && sel <= AGPU_SYNC_WAIT) &&
        !(sel >= AGPU_SYNC_TRANSFER && sel <= AGPU_SYNC_IMPORT) && sel != AGPU_SURFACE_WRITE_FENCE)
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
        GSync *s = gsync_create(in[0]);
        if (!s) return kIOReturnNoMemory;
        IOLockLock(lock);
        uint32_t h = syncs.put(s);
        IOLockUnlock(lock);
        if (!h) { gsync_unref(s); return kIOReturnNoMemory; }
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
    case AGPU_BO_EXPORT:
    case AGPU_BO_IMPORT:
    case AGPU_BO_FROM_IOSURFACE:
    case AGPU_BO_FROM_USER:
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
void NVCleanGPUClient::teardown()
{
    IOLockLock(lock);
    if (closing) { IOLockUnlock(lock); return; }
    closing = true;
    IOLockUnlock(lock);
    if (clientLog()) mk_log("client: closing");
    IOLockLock(clientsLock);        // from here no twin call finds this connection
    for (NVCleanGPUClient **pp = &openClients; *pp; pp = &(*pp)->nextClient)
        if (*pp == this) { *pp = nextClient; break; }
    IOLockUnlock(clientsLock);
    if (drew) scan_twin_gone(task);
    gsync_kick();
    IOLockLock(lock);
    while (active) IOLockSleep(lock, &active, THREAD_UNINT);
    IOLockUnlock(lock);
    for (uint32_t i = 0; i < chans.cap; i++) if (Chan *c = chans.take(i + 1)) chanDestroy(c);
    while (nbinds) {
        Bind b = binds[--nbinds];
        nvc_accel_unmap(conn, b.va, b.size);
        if (!--b.bo->binds && b.bo->closed) boFree(conn, b.bo);
    }
    for (uint32_t i = 0; i < bos.cap; i++) if (Bo *b = bos.take(i + 1)) boFree(conn, b);
    sfr_drop_owner(sfrOwner);
    for (uint32_t i = 0; i < syncs.cap; i++) if (GSync *s = syncs.take(i + 1)) gsync_unref(s);
    if (conn) { nvc_accel_close(conn); conn = nullptr; }
    if (use) { useLeave(use); use = nullptr; }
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
    chans.destroy(); bos.destroy(); syncs.destroy();
    if (binds) IODelete(binds, Bind, bindCap);
    if (lock) IOLockFree(lock);
    if (task) task_deallocate(task);
    IOUserClient::free();
}
