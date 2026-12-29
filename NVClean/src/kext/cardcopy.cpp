// cardcopy.cpp: a GPU connection of the kernel's own (accel.h) with one channel that only copies. The lit surface is
// duplicated into it; the pages of the IOSurfaces WindowServer draws into, two or three in turn, are described to RM once and stay
// mapped until they have not been used for a while.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "../accel.h"
#include "../mk.h"
#include "kext.h"
#include "cardcopy.h"

// the connection's address space: the push, the lit surface, the surfaces' slots, then the channel's own range
static const uint64_t kPushVA = 0x10000000ULL, kLitVA = 0x40000000ULL, kSlotVA = 0x80000000ULL, kSlotSize = 0x8000000ULL,
                      kKernelVA = 0x200000000ULL, kKernelSize = 0x4000000ULL, kIdleNs = 10000000000ULL;
static const uint32_t kSlots = 6, kTwins = 6;      // the twins' slots follow the surfaces'

struct CardSlot {
    IOMemoryDescriptor *md;         // retained and prepared
    nvc_accel_bo *bo;
    uint64_t size, usedAt;
};

struct CardTwin {
    const void *owner;
    nvc_accel_bo *bo;
    uint64_t va, mapped, size;      // va, size: from the first pixel; bytes mapped from the slot's start
    uint32_t sid, pitch;            // sid 0: free
    uint64_t order;
    bool fresh;                     // after the failure: the surface's pages hold the picture again
};

struct CardCopy {
    IOLock *lock;                   // the copy thread and the twins' callers: RM objects, slots, the push
    nvc_accel_conn *conn;
    nvc_accel_chan *chan;
    nvc_accel_bo *lit, *pushBo;
    IOBufferMemoryDescriptor *push;
    uint32_t w, h, pitch;
    CardSlot slot[kSlots];
    CardTwin twin[kTwins];
    uint64_t twins;
    bool pushMapped, litMapped, dead;
    uint64_t litSize;
    uint64_t failAt, copies;        // boot arg nvc_pipecopy_fail
    uint64_t longNs, awayNs;        // card_copy_long
    char who[96];
};

static int pagesOf(nvc_accel_conn *conn, IOMemoryDescriptor *md, uint64_t size, nvc_accel_bo **bo)
{
    const uint64_t n = size / 4096;
    uint64_t *pages = IONew(uint64_t, n);
    if (!pages) return AGPU_ENOMEM;
    int e = AGPU_OK;
    for (uint64_t k = 0; k < n && !e; k++)
        if (!(pages[k] = md->getPhysicalSegment(k * 4096, nullptr, kIOMemoryMapperNone))) e = AGPU_EINVAL;
    if (!e) e = nvc_accel_bo_pages(conn, pages, n, 1, bo);
    IODelete(pages, uint64_t, n);
    return e;
}

static void slotDrop(CardCopy *c, uint32_t i)
{
    CardSlot &s = c->slot[i];
    if (!s.md) return;
    nvc_accel_unmap(c->conn, kSlotVA + i * kSlotSize, s.size);
    nvc_accel_bo_free(c->conn, s.bo);
    s.md->complete(kIODirectionOut);
    s.md->release();
    bzero(&s, sizeof(s));
}

// The surface's slot, made if it has none. -1: not possible.
static int slotOf(CardCopy *c, IOMemoryDescriptor *md, uint64_t now)
{
    int at = -1;
    for (uint32_t i = 0; i < kSlots; i++) {
        if (c->slot[i].md == md) { c->slot[i].usedAt = now; return (int)i; }
        if (c->slot[i].md && now - c->slot[i].usedAt > kIdleNs) slotDrop(c, i);
    }
    for (uint32_t i = 0; i < kSlots; i++)
        if (at < 0 || (c->slot[at].md && (!c->slot[i].md || c->slot[i].usedAt < c->slot[at].usedAt))) at = (int)i;
    slotDrop(c, (uint32_t)at);
    const uint64_t size = (md->getLength() + 4095) & ~4095ULL;
    if (!size || size > kSlotSize || md->prepare(kIODirectionOut) != kIOReturnSuccess) return -1;
    CardSlot &s = c->slot[at];
    int e = pagesOf(c->conn, md, size, &s.bo);
    if (!e && (e = nvc_accel_map(c->conn, s.bo, 0, kSlotVA + (uint32_t)at * kSlotSize, size, 0))) nvc_accel_bo_free(c->conn, s.bo);
    if (e) {
        s.bo = nullptr;
        md->complete(kIODirectionOut);
        mk_log("card copy: a surface of %llu bytes was not mapped (%d)", (unsigned long long)size, e);
        return -1;
    }
    md->retain();
    s.md = md;
    s.size = size;
    s.usedAt = now;
    return at;
}

static void twinDrop(CardCopy *c, uint32_t i)
{
    CardTwin &t = c->twin[i];
    if (!t.sid) return;
    nvc_accel_unmap(c->conn, kSlotVA + (kSlots + i) * kSlotSize, t.mapped);
    nvc_accel_bo_free(c->conn, t.bo);
    bzero(&t, sizeof(t));
}

int card_twin_set(CardCopy *c, const void *owner, uint32_t sid, nvc_accel_conn *from, uint64_t va, uint64_t size, uint32_t pitch)
{
    if (!sid || va & 3 || pitch & 3 || size > kSlotSize - 65536) return AGPU_EINVAL;
    IOLockLock(c->lock);
    if (pitch < c->w * 4 || size < (uint64_t)pitch * (c->h - 1) + c->w * 4) {      // under the lock: card_copy_resize
        IOLockUnlock(c->lock);
        return AGPU_EINVAL;
    }
    int e = c->dead ? AGPU_ENODEV : AGPU_OK;
    uint32_t at = 0;
    for (uint32_t i = 0; i < kTwins; i++) if (c->twin[i].order < c->twin[at].order) at = i;     // free ones have 0
    for (uint32_t i = 0; i < kTwins; i++) if (c->twin[i].sid == sid) at = i;
    if (!e) {
        // an older twin makes room only if it is the same surface's: another's pages may be stale
        if (c->twin[at].sid && c->twin[at].sid != sid) e = AGPU_ENOSPC;
        else twinDrop(c, at);
    }
    CardTwin t = {};
    uint64_t off = 0;
    if (!e) e = nvc_accel_bo_at(from, va, size, c->conn, &t.bo, &off);
    if (!e) {
        const uint64_t skip = off & 0xffff, slot = kSlotVA + (kSlots + at) * kSlotSize;    // video memory: 64 KiB pages
        t.mapped = (skip + size + 0xffff) & ~0xffffULL;
        e = nvc_accel_map(c->conn, t.bo, off - skip, slot, t.mapped, 0);
        if (e) nvc_accel_bo_free(c->conn, t.bo);
        t.va = slot + skip; t.size = size; t.owner = owner; t.sid = sid; t.pitch = pitch; t.order = ++c->twins;
        if (!e) c->twin[at] = t;
    }
    IOLockUnlock(c->lock);
    if (e) mk_log("card copy: no twin for surface %u (%d)", sid, e);
    else mk_log("card copy: surface %u has a twin, %llu bytes, pitch %u", sid, (unsigned long long)size, pitch);
    return e;
}

int card_twin_share(CardCopy *c, CardCopy *from, uint32_t sid)
{
    int e = AGPU_EINVAL;
    IOLockLock(from->lock);                             // its connection and the twin stay; nobody takes two of these the other way round (pipeLock)
    for (uint32_t i = 0; i < kTwins; i++) {
        const CardTwin &t = from->twin[i];
        if (!sid || t.sid != sid || from->dead) continue;
        e = card_twin_set(c, t.owner, sid, from->conn, t.va, t.size, t.pitch);
        break;
    }
    IOLockUnlock(from->lock);
    return e;
}

void card_twin_clear(CardCopy *c, const void *owner, uint32_t sid)
{
    IOLockLock(c->lock);
    for (uint32_t i = 0; i < kTwins; i++)
        if (c->twin[i].sid && c->twin[i].owner == owner && (!sid || c->twin[i].sid == sid)) {
            if (c->dead) c->twin[i].fresh = true;       // the failed copy may still read it: it stays mapped
            else twinDrop(c, i);
        }
    IOLockUnlock(c->lock);
}

bool card_twin_known(const CardCopy *c, uint32_t sid)
{
    bool is = false;
    for (uint32_t i = 0; i < kTwins; i++) is |= sid && __atomic_load_n(&c->twin[i].sid, __ATOMIC_ACQUIRE) == sid;
    return is;
}

bool card_twin_is_set(CardCopy *c, uint32_t sid)
{
    bool is = false;
    IOLockLock(c->lock);
    for (uint32_t i = 0; i < kTwins; i++) is |= sid && !c->dead && c->twin[i].sid == sid;
    IOLockUnlock(c->lock);
    return is;
}

bool card_twin_stale(CardCopy *c, uint32_t sid)
{
    bool is = false;
    IOLockLock(c->lock);
    for (uint32_t i = 0; i < kTwins; i++) is |= sid && c->twin[i].sid == sid && !c->twin[i].fresh;
    IOLockUnlock(c->lock);
    return is;
}

CardCopy *card_copy_create(int head, uint32_t width, uint32_t height, uint32_t pitch)
{
    if (!nvc_accel_ready()) return nullptr;
    CardCopy *c = (CardCopy *)IOMallocZero(sizeof(CardCopy));
    if (!c) return nullptr;
    c->w = width; c->h = height; c->pitch = pitch;
    c->failAt = mk_boot_arg("nvc_pipecopy_fail", 0);
    c->lock = IOLockAlloc();
    if (!c->lock) { IOFree(c, sizeof(*c)); return nullptr; }
    const uint32_t sub = 4;
    uint32_t cls = 0, n = 0;
    uint64_t litSize = 0;
    const char *what = "connection";
    int e = nvc_accel_open(&c->conn);
    if (!e) { what = "address space"; e = nvc_accel_vm_init(c->conn, kKernelVA, kKernelSize); }
    if (!e) { what = "lit surface"; e = nvc_accel_bo_lit(c->conn, head, &c->lit, &litSize); }
    if (!e && (litSize < (uint64_t)pitch * height || litSize > kSlotVA - kLitVA)) e = AGPU_EINVAL;
    if (!e) { what = "lit surface's mapping"; e = nvc_accel_map(c->conn, c->lit, 0, kLitVA, litSize, 0); c->litMapped = !e; }
    if (!e) {
        what = "push buffer";
        c->push = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, 4096, 4096);
        if (!c->push || c->push->prepare() != kIOReturnSuccess) { OSSafeReleaseNULL(c->push); e = AGPU_ENOMEM; }
        if (!e && !(e = pagesOf(c->conn, c->push, 4096, &c->pushBo)))
            c->pushMapped = !(e = nvc_accel_map(c->conn, c->pushBo, 0, kPushVA, 4096, 0));
    }
    if (!e) { what = "copy class"; e = nvc_accel_class_list(c->conn, AGPU_ENGINE_COPY, &cls, 1, &n); if (!e && !n) e = AGPU_ENOSYS; }
    if (!e) { what = "channel"; e = nvc_accel_chan_alloc(c->conn, AGPU_ENGINE_RUNLIST_GR, &cls, &sub, 1, 1, &c->chan); }
    if (e) {
        mk_log("card copy: no %s (%d): the processor copies the frames", what, e);
        card_copy_destroy(c);
        return nullptr;
    }
    c->litSize = litSize;
    mk_log("card copy: ready, class 0x%x, lit surface %llu bytes", cls, (unsigned long long)litSize);
    return c;
}

void card_copy_destroy(CardCopy *c)
{
    if (!c) return;
    if (c->chan) nvc_accel_chan_free(c->conn, c->chan);     // first: nothing reads or writes after it
    for (uint32_t i = 0; i < kSlots; i++) slotDrop(c, i);
    for (uint32_t i = 0; i < kTwins; i++) twinDrop(c, i);
    if (c->pushMapped) nvc_accel_unmap(c->conn, kPushVA, 4096);
    if (c->pushBo) nvc_accel_bo_free(c->conn, c->pushBo);
    if (c->push) { c->push->complete(); c->push->release(); }
    if (c->lit) nvc_accel_bo_free(c->conn, c->lit);         // with its mapping
    if (c->conn) nvc_accel_close(c->conn);
    IOLockFree(c->lock);
    IOFree(c, sizeof(*c));
}

bool card_copy_dead(const CardCopy *c) { return !c || c->dead; }

// How long a copy may be out before the channel counts as broken. The copies go through the engine all programs draw with, and a draw that can't
// be interrupted holds them up for as long as the card lets it (nvc_accel_limit_ms), several programs' draws one after the other the first
// time. A late copy costs nothing more: WindowServer's next picture waits behind the same draw. To give up is for good, and the processor needs
// about ten times as long for each picture (2026-12-24: 200 ms were too few, three programs with draws of 0.6 s did it).
uint64_t card_copy_limit_ns(void) { return 3000000ull * nvc_accel_limit_ms(); }

static bool copyLocked(CardCopy *c, uint32_t sid, IOMemoryDescriptor *md, uint64_t off, uint32_t stride, uint64_t lit, bool *twin)
{
    const uint64_t now = mk_now_ns();
    const uint32_t line = c->w * 4;
    const uint64_t to = kLitVA + lit;
    uint64_t from = 0;
    for (uint32_t i = 0; i < kTwins && !from; i++)
        if (sid && c->twin[i].sid == sid) { from = c->twin[i].va; stride = c->twin[i].pitch; *twin = true; }
    if (!from) {
        if (off + (uint64_t)(c->h - 1) * stride + line > md->getLength()) return false;
        const int at = slotOf(c, md, now);
        if (at < 0) { c->dead = true; return false; }
        from = kSlotVA + (uint32_t)at * kSlotSize + off;
    }
    // OFFSET_IN_UPPER 0x400 .. LINE_COUNT 0x41c; LAUNCH_DMA 0x300: non-pipelined, flush, both sides pitch, many lines
    volatile uint32_t *p = (volatile uint32_t *)c->push->getBytesNoCopy();
    const uint32_t head = 1u << 29 | 4u << 13;
    const uint32_t words[] = { head | 8u << 16 | 0x400 >> 2, (uint32_t)(from >> 32), (uint32_t)from, (uint32_t)(to >> 32),
                               (uint32_t)to, stride, c->pitch, line, c->h,
                               head | 1u << 16 | 0x300 >> 2, 2u | 1u << 2 | 1u << 7 | 1u << 8 | 1u << 9 };
    const uint32_t n = sizeof(words) / 4;
    for (uint32_t i = 0; i < n; i++) p[i] = words[i];
    __asm__ volatile("mfence" ::: "memory");
    const agpu_exec_push push = { kPushVA, n * 4, 0 };
    uint64_t seq = 0;
    const bool asked = c->failAt && ++c->copies == c->failAt;      // a test: this copy fails
    int e = asked ? AGPU_EINVAL : nvc_accel_chan_push(c->chan, &push, 1, &seq);
    uint64_t seen = now, away = 0;
    bool asks = false;
    while (!e && nvc_accel_chan_completed(c->chan) < seq) {
        const uint64_t t = mk_now_ns();
        if (t - seen > away) away = t - seen;
        seen = t;
        if (!asks && t - now >= kCopyLongNs) { asks = true; nvc_card_busy(c->who, sizeof(c->who)); }
        if (nvc_accel_chan_error(c->chan)) e = AGPU_ENODEV;
        else if (mk_now_ns() - now > card_copy_limit_ns()) { nvc_accel_chan_dump(c->chan, "a frame's copy"); e = AGPU_EBUSY; }
        else IOSleep(0), IODelay(20);
    }
    const uint64_t end = mk_now_ns();
    if (end - seen > away) away = end - seen;
    if (end - now >= kCopyLongNs) {
        if (!asks) strlcpy(c->who, "not seen", sizeof(c->who));
        c->longNs = end - now;
        c->awayNs = away;
    }
    if (e) { mk_log("card copy: failed (%d): from here the processor copies the frames", e); c->dead = true; }
    return !e;
}

uint64_t card_copy_long(CardCopy *c, uint64_t *awayNs, char *who, size_t n)
{
    IOLockLock(c->lock);
    const uint64_t ns = c->longNs;
    *awayNs = ns ? c->awayNs : 0;
    strlcpy(who, ns ? c->who : "", n);
    c->longNs = 0;
    IOLockUnlock(c->lock);
    return ns;
}

void card_copy_resize(CardCopy *c, uint32_t width, uint32_t height, uint32_t pitch)
{
    if (!c) return;
    IOLockLock(c->lock);
    for (uint32_t i = 0; i < kTwins; i++) {
        if (c->dead) c->twin[i].fresh = true;           // the failed copy may still read it: it stays mapped
        else twinDrop(c, i);
    }
    c->w = width; c->h = height; c->pitch = pitch;
    IOLockUnlock(c->lock);
}

bool card_copy(CardCopy *c, uint32_t sid, IOMemoryDescriptor *md, uint64_t off, uint32_t stride, uint64_t to, bool *twin)
{
    *twin = false;
    if (!c) return false;
    IOLockLock(c->lock);
    const bool ok = !c->dead && c->w && c->h && to + (uint64_t)c->pitch * c->h <= c->litSize && copyLocked(c, sid, md, off, stride, to, twin);
    IOLockUnlock(c->lock);
    return ok;
}
