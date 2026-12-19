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
#include <sys/errno.h>
#include <libkern/libkern.h>
#include <sys/systm.h>
#include <kern/clock.h>
#include "kext.h"
#include "gpusync.h"
#include "surffence.h"
#include "../accel.h"


static_assert(sizeof(IOUserClient) == 0xd8, "IOUserClient size differs from the 27.3 KDK");

static const uint64_t kSurfaceFenceBudgetNs = 50000000ULL;   // the display's wait per frame (AnathemaNouveau's)
static const uint32_t kSyncMax = 256, kPushMax = 512, kBindOpsMax = 4096, kHandlesMax = 1u << 20;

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
    nvc_accel_chan *nv;
    GFenceCtx *fence;
    uint64_t submitted;     // last completion value pushed
    IOLock *lock;           // pushes are in order per channel
    Chan *nextLive;         // the poller's list
    bool lost;
};

static IOLock *pollLock;
static Chan *liveChans;
static bool pollRunning;
static int pollEvent;

static void pollThread(void *)
{
    IOLockLock(pollLock);
    for (;;) {
        bool busy = false;
        for (Chan *c = liveChans; c; c = c->nextLive) {
            uint64_t done = nvc_accel_chan_completed(c->nv);
            gsync_fence_complete(c->fence, done);
            if (!c->lost && nvc_accel_chan_error(c->nv)) { c->lost = true; gsync_fence_lost(c->fence); }
            if (!c->lost && done < c->submitted) busy = true;
        }
        if (busy) {
            uint64_t deadline;
            clock_interval_to_deadline(2, kMillisecondScale, &deadline);
            IOLockSleepDeadline(pollLock, &pollEvent, deadline, THREAD_UNINT);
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
    IOLockLock(pollLock);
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

static void pollKick(void)
{
    IOLockLock(pollLock);
    IOLockWakeup(pollLock, &pollEvent, false);
    IOLockUnlock(pollLock);
}

// ---- per-connection objects ------------------------------------------------------------------------------------------
struct Bo {
    nvc_accel_bo *nv;
    IOBufferMemoryDescriptor *buf;  // system memory: the pages (and the CPU view)
    IOMemoryDescriptor *cpu;        // VRAM: its BAR1 range, made on the first map
    uint64_t size;
    uint32_t domain, tileMode, tileFlags;
    uint32_t binds;                 // VA mappings of it: freed only when 0 and closed
    bool closed;
};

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

    IOReturn dispatch(uint32_t sel, IOExternalMethodArguments *a);
    IOReturn getParam(uint64_t p, uint64_t *v);
    IOReturn syncWait(const agpu_sync_wait *w, const agpu_sync_point *p, uint64_t *first);
    IOReturn syncTransfer(const agpu_sync_transfer *t);
    IOReturn syncExport(uint64_t h, agpu_token *out);
    IOReturn syncImport(const agpu_token *t, uint64_t *h);
    IOReturn vmInit(const agpu_vm_init *a);
    IOReturn boNew(agpu_bo_new *a);
    IOReturn boInfo(uint64_t h, agpu_bo_info *out);
    IOReturn boClose(uint64_t h);
    void boRelease(Bo *b);
    IOReturn vmBind(const agpu_vm_bind *a);
    IOReturn bindOne(const agpu_vm_bind_op *op);
    IOReturn unmapRange(uint64_t va, uint64_t size);
    IOReturn surfaceWriteFence(const agpu_surface_write_fence *f, uint32_t n);
    IOReturn chanAlloc(agpu_channel_alloc *a);
    IOReturn chanFree(uint64_t h);
    void chanDestroy(Chan *c);
    IOReturn exec(const agpu_exec *e);
    bool getSyncs(uint64_t ptr, uint32_t n, agpu_sync *out, GSync **refs);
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
    return nvc_accel_open(&conn) == AGPU_OK;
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
    default: return conn ? toIOReturn(nvc_accel_getparam(conn, p, v)) : kIOReturnNoDevice;
    }
}

// ---- syncs ---------------------------------------------------------------------------------------------------------
IOReturn NVCleanGPUClient::syncWait(const agpu_sync_wait *w, const agpu_sync_point *p, uint64_t *first)
{
    GSyncWaitPoint pts[kSyncMax];
    IOReturn rc = kIOReturnSuccess;
    uint32_t i, got = 0, hit = 0;
    IOLockLock(lock);
    for (i = 0; i < w->count; i++) {
        GSync *s = syncs.get(p[i].handle);
        if (!s) { rc = kIOReturnNotFound; break; }
        gsync_ref(s);
        pts[i].s = s;
        pts[i].value = p[i].value;
        got++;
    }
    IOLockUnlock(lock);
    if (!rc) {
        uint32_t f = (w->flags & AGPU_SYNC_WAIT_ALL ? GSYNC_WAIT_ALL : 0) |
                     (w->flags & AGPU_SYNC_WAIT_SUBMITTED ? GSYNC_WAIT_SUBMITTED : 0);
        rc = gsync_wait(pts, got, f, w->timeout_ns, &hit, &closing);
        *first = hit;
    }
    for (i = 0; i < got; i++) gsync_unref(pts[i].s);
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
    if (!e) vmReady = true;
    IOLockUnlock(lock);
    return toIOReturn(e);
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
    if (!vmReady) return kIOReturnNotReady;
    b = (Bo *)IOMallocZero(sizeof(Bo));
    if (!b) return kIOReturnNoMemory;
    b->size = size; b->tileMode = i->tile_mode; b->tileFlags = i->tile_flags;
    if (i->domain & AGPU_BO_DOMAIN_VRAM) {
        // VRAM first, as nouveau's VRAM|GART: system memory only when VRAM is full
        e = nvc_accel_bo_vram(conn, size, align, kind, (i->domain & AGPU_BO_DOMAIN_MAPPABLE) != 0, &b->nv);
        b->domain = AGPU_BO_DOMAIN_VRAM;
        if (e == AGPU_ENOSPC && (i->domain & AGPU_BO_DOMAIN_GART)) e = AGPU_ENOSPC + 100;   // fall through below
    } else {
        e = AGPU_ENOSPC + 100;
    }
    if (e == AGPU_ENOSPC + 100) {
        // System memory: wired pages of our own, described to RM page by page; the same pages are the CPU view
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
    if (e) {
        if (b->buf) { b->buf->complete(); b->buf->release(); }
        IOFree(b, sizeof(*b));
        return toIOReturn(e);
    }
    IOLockLock(lock);
    uint32_t h = bos.put(b);
    IOLockUnlock(lock);
    if (!h) { boRelease(b); return kIOReturnNoMemory; }
    i->handle = h;
    i->domain = b->domain | (i->domain & (AGPU_BO_DOMAIN_MAPPABLE | AGPU_BO_DOMAIN_NO_SHARE));
    i->size = size;
    i->offset = 0;
    i->map_handle = h;
    return kIOReturnSuccess;
}

void NVCleanGPUClient::boRelease(Bo *b)
{
    nvc_accel_bo_free(conn, b->nv);
    if (b->cpu) b->cpu->release();
    if (b->buf) { b->buf->complete(); b->buf->release(); }
    IOFree(b, sizeof(*b));
}

IOReturn NVCleanGPUClient::boInfo(uint64_t h, agpu_bo_info *out)
{
    IOLockLock(lock);
    Bo *b = bos.get(h);
    if (b) {
        bzero(out, sizeof(*out));
        out->handle = (uint32_t)h; out->domain = b->domain; out->size = b->size; out->map_handle = h;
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
    if (now) boRelease(b);      // else the last unmap of it frees it
    return kIOReturnSuccess;
}

// IOConnectMapMemory64(type = map_handle). Cache mode set here: RM's BAR1 window write-combined, system memory cached.
IOReturn NVCleanGPUClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
    IOLockLock(lock);
    Bo *b = bos.get(type);
    IOMemoryDescriptor *md = nullptr;
    if (b && b->buf) {
        md = b->buf;
        *options = kIOMapDefaultCache;
    } else if (b) {
        if (!b->cpu) {
            uint64_t phys = 0, size = 0;
            if (!nvc_accel_bo_bar1(conn, b->nv, &phys, &size))
                b->cpu = IOMemoryDescriptor::withAddressRange(phys, size, kIODirectionInOut | kIOMemoryMapperNone, TASK_NULL);
        }
        md = b->cpu;
        *options = kIOMapWriteCombineCache;
    }
    if (md) md->retain();
    IOLockUnlock(lock);
    if (!md) return b ? kIOReturnNoResources : kIOReturnNotFound;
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
        if (!--b.bo->binds && b.bo->closed) boRelease(b.bo);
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
    agpu_sync ws[kSyncMax], ss[kSyncMax];
    GSync *wr[kSyncMax], *sr[kSyncMax];
    if (!getSyncs(a->wait_ptr, a->wait_count, ws, wr)) return kIOReturnBadArgument;
    if (!getSyncs(a->sig_ptr, a->sig_count, ss, sr)) { for (uint32_t i = 0; i < a->wait_count; i++) gsync_unref(wr[i]); return kIOReturnBadArgument; }
    IOReturn rc = kIOReturnSuccess;
    if (a->wait_count) {
        GSyncWaitPoint p[kSyncMax];
        for (uint32_t i = 0; i < a->wait_count; i++) { p[i].s = wr[i]; p[i].value = ws[i].flags & AGPU_SYNC_TIMELINE ? ws[i].timeline_value : 1; }
        rc = gsync_wait(p, a->wait_count, GSYNC_WAIT_ALL, UINT64_MAX, nullptr, &closing);
    }
    for (uint32_t i = 0; !rc && i < a->op_count; i += 64) {
        agpu_vm_bind_op ops[64];
        uint32_t n = a->op_count - i < 64 ? a->op_count - i : 64;
        if (copyin((user_addr_t)(a->op_ptr + i * sizeof(agpu_vm_bind_op)), ops, n * sizeof(agpu_vm_bind_op))) { rc = kIOReturnBadArgument; break; }
        IOLockLock(lock);
        for (uint32_t k = 0; !rc && k < n; k++) rc = bindOne(&ops[k]);
        IOLockUnlock(lock);
    }
    if (!rc)
        for (uint32_t i = 0; i < a->sig_count; i++) gsync_signal(sr[i], ss[i].flags & AGPU_SYNC_TIMELINE ? ss[i].timeline_value : 1);
    for (uint32_t i = 0; i < a->wait_count; i++) gsync_unref(wr[i]);
    for (uint32_t i = 0; i < a->sig_count; i++) gsync_unref(sr[i]);
    return rc;
}

// Reads n agpu_sync from the caller and references their objects; false (nothing referenced) on any bad one.
bool NVCleanGPUClient::getSyncs(uint64_t ptr, uint32_t n, agpu_sync *out, GSync **refs)
{
    if (!n) return true;
    if (copyin((user_addr_t)ptr, out, n * sizeof(agpu_sync))) return false;
    IOLockLock(lock);
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint32_t t = out[i].flags & AGPU_SYNC_TYPE_MASK;
        GSync *s = syncs.get(out[i].handle);
        if (!s || (t != AGPU_SYNC_BINARY && t != AGPU_SYNC_TIMELINE) || (t == AGPU_SYNC_TIMELINE && !out[i].timeline_value)) break;
        gsync_ref(s);
        refs[i] = s;
    }
    IOLockUnlock(lock);
    if (i == n) return true;
    while (i--) gsync_unref(refs[i]);
    return false;
}

// ---- surface write fences (1.1) --------------------------------------------------------------------------------------
// NVClean's display shows no IOSurface yet (its framebuffer is its own surface), so nothing waits on these yet; the
// registry is kept so that the display path (AnathemaGA on NVClean) waits as AnathemaNouveau's does, unchanged here.
IOReturn NVCleanGPUClient::surfaceWriteFence(const agpu_surface_write_fence *f, uint32_t n)
{
    GSync *refs[kSyncMax];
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
    IOLockLock(lock);
    for (i = 0; i < n && !rc; i++) {
        refs[i] = nullptr;
        if (!f[i].sync.handle) continue;
        if (!(refs[i] = syncs.get(f[i].sync.handle))) rc = kIOReturnNotFound;
        else gsync_ref(refs[i]);
    }
    IOLockUnlock(lock);
    if (rc) { while (i--) if (refs[i]) gsync_unref(refs[i]); return rc; }
    uint64_t now = mk_now_ns();
    for (i = 0; i < n; i++) {
        if (!refs[i]) { sfr_clear(sfrOwner, f[i].surface_id); continue; }
        uint64_t point = (f[i].sync.flags & AGPU_SYNC_TYPE_MASK) == AGPU_SYNC_TIMELINE ? f[i].sync.timeline_value : 1;
        IOReturn r = sfr_set(sfrOwner, f[i].surface_id, 0, refs[i], point, now);
        if (r && !rc) rc = r;
        gsync_unref(refs[i]);
    }
    return rc;
}

// ---- channels and EXEC -------------------------------------------------------------------------------------------------
IOReturn NVCleanGPUClient::chanAlloc(agpu_channel_alloc *a)
{
    uint32_t classes[8], subch[8], n = a->nr_subchan;
    if (!vmReady) return kIOReturnNotReady;
    if (n > 8) return kIOReturnBadArgument;
    for (uint32_t i = 0; i < n; i++) { classes[i] = a->subchan[i].grclass; subch[i] = a->subchan[i].handle; }
    Chan *c = (Chan *)IOMallocZero(sizeof(Chan));
    if (!c) return kIOReturnNoMemory;
    c->lock = IOLockAlloc();
    c->fence = gsync_fence_ctx_create();
    int e = c->lock && c->fence ? nvc_accel_chan_alloc(conn, a->tt_ctxdma_handle, classes, subch, n, &c->nv) : AGPU_ENOMEM;
    if (e) {
        if (c->fence) gsync_fence_ctx_destroy(c->fence);
        if (c->lock) IOLockFree(c->lock);
        IOFree(c, sizeof(*c));
        return toIOReturn(e);
    }
    IOLockLock(lock);
    uint32_t h = chans.put(c);
    IOLockUnlock(lock);
    if (!h) { chanDestroy(c); return kIOReturnNoMemory; }
    pollAdd(c);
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
    nvc_accel_chan_free(conn, c->nv);
    gsync_fence_ctx_destroy(c->fence);
    IOLockFree(c->lock);
    IOFree(c, sizeof(*c));
}

IOReturn NVCleanGPUClient::chanFree(uint64_t h)
{
    IOLockLock(lock);
    Chan *c = chans.take(h);
    IOLockUnlock(lock);
    if (!c) return kIOReturnNotFound;
    chanDestroy(c);
    return kIOReturnSuccess;
}

IOReturn NVCleanGPUClient::exec(const agpu_exec *e)
{
    if (e->push_count > kPushMax || e->wait_count > kSyncMax || e->sig_count > kSyncMax) return kIOReturnBadArgument;
    agpu_sync ws[kSyncMax], ss[kSyncMax];
    GSync *wr[kSyncMax], *sr[kSyncMax];
    agpu_exec_push *push = nullptr;
    IOReturn rc = kIOReturnSuccess;
    uint64_t seq = 0;

    IOLockLock(lock);
    Chan *c = chans.get(e->channel);
    IOLockUnlock(lock);         // a channel is freed only by CHANNEL_FREE or close, never during this call (active)
    if (!c) return kIOReturnNotFound;
    if (c->lost || nvc_accel_chan_error(c->nv)) return kIOReturnNoDevice;
    if (e->push_count) {
        push = IONew(agpu_exec_push, e->push_count);
        if (!push) return kIOReturnNoMemory;
        if (copyin((user_addr_t)e->push_ptr, push, e->push_count * sizeof(*push))) { IODelete(push, agpu_exec_push, e->push_count); return kIOReturnBadArgument; }
        for (uint32_t i = 0; i < e->push_count; i++)
            if ((push[i].va | push[i].va_len) & 3 || !push[i].va_len || push[i].va_len >= (1u << 23)) rc = kIOReturnBadArgument;
    }
    if (!rc && !getSyncs(e->wait_ptr, e->wait_count, ws, wr)) rc = kIOReturnBadArgument;
    if (!rc && !getSyncs(e->sig_ptr, e->sig_count, ss, sr)) {
        for (uint32_t i = 0; i < e->wait_count; i++) gsync_unref(wr[i]);
        rc = kIOReturnBadArgument;
    }
    if (rc) { if (push) IODelete(push, agpu_exec_push, e->push_count); return rc; }

    // Waits: every fence a wait names exists already (NVK's submit thread holds back waits for unsubmitted points),
    // so this sleeps at most until earlier GPU work completes. Version 1 waits on the CPU; GPU semaphore acquires for
    // waits on this device's own channels come later without a change to the interface.
    if (e->wait_count) {
        GSyncWaitPoint p[kSyncMax];
        for (uint32_t i = 0; i < e->wait_count; i++) { p[i].s = wr[i]; p[i].value = ws[i].flags & AGPU_SYNC_TIMELINE ? ws[i].timeline_value : 1; }
        rc = gsync_wait(p, e->wait_count, GSYNC_WAIT_ALL, UINT64_MAX, nullptr, &closing);
    }
    if (!rc) {
        IOLockLock(c->lock);
        // room in the ring: one entry per push plus the kernel's completion entry
        while (!rc && nvc_accel_chan_room(c->nv) < e->push_count + 2) {
            if (nvc_accel_chan_error(c->nv) || closing) rc = kIOReturnNoDevice;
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
        for (uint32_t i = 0; i < e->sig_count; i++)
            gsync_bind(sr[i], ss[i].flags & AGPU_SYNC_TIMELINE ? ss[i].timeline_value : 1, c->fence, seq);
        pollKick();
    }
    for (uint32_t i = 0; i < e->wait_count; i++) gsync_unref(wr[i]);
    for (uint32_t i = 0; i < e->sig_count; i++) gsync_unref(sr[i]);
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
        GSync *refs[kSyncMax];
        IOLockLock(lock);
        uint32_t i;
        for (i = 0; i < n; i++) {
            uint32_t h = sel == AGPU_SYNC_SIGNAL ? ((const agpu_sync_point *)sin)[i].handle : ((const uint32_t *)sin)[i];
            if (!(refs[i] = syncs.get(h))) break;
            gsync_ref(refs[i]);
        }
        IOLockUnlock(lock);
        if (i == n)
            for (uint32_t k = 0; k < n; k++) {
                if (sel == AGPU_SYNC_SIGNAL) gsync_signal(refs[k], ((const agpu_sync_point *)sin)[k].value);
                else if (sel == AGPU_SYNC_RESET) gsync_reset(refs[k]);
                else ((uint64_t *)sout)[k] = gsync_value(refs[k]);
            }
        for (uint32_t k = 0; k < i; k++) gsync_unref(refs[k]);
        return i == n ? kIOReturnSuccess : kIOReturnNotFound;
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
        return bos.get(in[0]) ? kIOReturnSuccess : kIOReturnNotFound;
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
    case AGPU_BO_EXPORT:
    case AGPU_BO_IMPORT:
    case AGPU_BO_FROM_IOSURFACE:
    case AGPU_BO_FROM_USER:
        return kIOReturnUnsupported;   // feature bits off in version 1.0 of this driver
    default:
        return kIOReturnBadArgument;
    }
}

IOReturn NVCleanGPUClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                          OSObject *, void *)
{
    if (selector >= AGPU_SELECTOR_LIMIT) return kIOReturnBadArgument;
    IOLockLock(lock);
    if (closing) { IOLockUnlock(lock); return kIOReturnNotAttached; }
    active++;
    IOLockUnlock(lock);
    IOReturn rc = dispatch(selector, args);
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
    gsync_kick();
    IOLockLock(lock);
    while (active) IOLockSleep(lock, &active, THREAD_UNINT);
    IOLockUnlock(lock);
    for (uint32_t i = 0; i < chans.cap; i++) if (Chan *c = chans.take(i + 1)) chanDestroy(c);
    while (nbinds) {
        Bind b = binds[--nbinds];
        nvc_accel_unmap(conn, b.va, b.size);
        if (!--b.bo->binds && b.bo->closed) boRelease(b.bo);
    }
    for (uint32_t i = 0; i < bos.cap; i++) if (Bo *b = bos.take(i + 1)) boRelease(b);
    sfr_drop_owner(sfrOwner);
    for (uint32_t i = 0; i < syncs.cap; i++) if (GSync *s = syncs.take(i + 1)) gsync_unref(s);
    if (conn) { nvc_accel_close(conn); conn = nullptr; }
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
