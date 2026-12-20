// cardcopy.cpp: a GPU connection of the kernel's own (accel.h) with one channel that only copies. The lit surface is
// duplicated into it; the pages of the IOSurfaces WindowServer draws into, two or three in turn, are described to RM once and stay
// mapped until they have not been used for a while.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "../accel.h"
#include "../mk.h"
#include "cardcopy.h"

// the connection's address space: the push, the lit surface, the surfaces' slots, then the channel's own range
static const uint64_t kPushVA = 0x10000000ULL, kLitVA = 0x40000000ULL, kSlotVA = 0x80000000ULL, kSlotSize = 0x8000000ULL,
                      kKernelVA = 0x200000000ULL, kKernelSize = 0x4000000ULL, kIdleNs = 10000000000ULL, kLimitNs = 200000000ULL;
static const uint32_t kSlots = 6;

struct CardSlot {
    IOMemoryDescriptor *md;         // retained and prepared
    nvc_accel_bo *bo;
    uint64_t size, usedAt;
};

struct CardCopy {
    nvc_accel_conn *conn;
    nvc_accel_chan *chan;
    nvc_accel_bo *lit, *pushBo;
    IOBufferMemoryDescriptor *push;
    uint32_t w, h, pitch;
    CardSlot slot[kSlots];
    bool pushMapped, litMapped, dead;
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

CardCopy *card_copy_create(uint32_t width, uint32_t height, uint32_t pitch)
{
    if (!nvc_accel_ready()) return nullptr;
    CardCopy *c = (CardCopy *)IOMallocZero(sizeof(CardCopy));
    if (!c) return nullptr;
    c->w = width; c->h = height; c->pitch = pitch;
    const uint32_t sub = 4;
    uint32_t cls = 0, n = 0;
    uint64_t litSize = 0;
    const char *what = "connection";
    int e = nvc_accel_open(&c->conn);
    if (!e) { what = "address space"; e = nvc_accel_vm_init(c->conn, kKernelVA, kKernelSize); }
    if (!e) { what = "lit surface"; e = nvc_accel_bo_lit(c->conn, &c->lit, &litSize); }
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
    if (!e) { what = "channel"; e = nvc_accel_chan_alloc(c->conn, AGPU_ENGINE_RUNLIST_GR, &cls, &sub, 1, &c->chan); }
    if (e) {
        mk_log("card copy: no %s (%d): the processor copies the frames", what, e);
        card_copy_destroy(c);
        return nullptr;
    }
    mk_log("card copy: ready, class 0x%x, lit surface %llu bytes", cls, (unsigned long long)litSize);
    return c;
}

void card_copy_destroy(CardCopy *c)
{
    if (!c) return;
    if (c->chan) nvc_accel_chan_free(c->conn, c->chan);     // first: nothing reads or writes after it
    for (uint32_t i = 0; i < kSlots; i++) slotDrop(c, i);
    if (c->pushMapped) nvc_accel_unmap(c->conn, kPushVA, 4096);
    if (c->pushBo) nvc_accel_bo_free(c->conn, c->pushBo);
    if (c->push) { c->push->complete(); c->push->release(); }
    if (c->lit) nvc_accel_bo_free(c->conn, c->lit);         // with its mapping
    if (c->conn) nvc_accel_close(c->conn);
    IOFree(c, sizeof(*c));
}

bool card_copy_dead(const CardCopy *c) { return !c || c->dead; }

bool card_copy(CardCopy *c, IOMemoryDescriptor *md, uint64_t off, uint32_t stride)
{
    if (card_copy_dead(c) || !c->w || !c->h) return false;
    const uint64_t now = mk_now_ns();
    const uint32_t line = c->w * 4;
    if (off + (uint64_t)(c->h - 1) * stride + line > md->getLength()) return false;
    const int at = slotOf(c, md, now);
    if (at < 0) { c->dead = true; return false; }
    const uint64_t from = kSlotVA + (uint32_t)at * kSlotSize + off, to = kLitVA;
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
    int e = nvc_accel_chan_push(c->chan, &push, 1, &seq);
    while (!e && nvc_accel_chan_completed(c->chan) < seq) {
        if (nvc_accel_chan_error(c->chan)) e = AGPU_ENODEV;
        else if (mk_now_ns() - now > kLimitNs) { nvc_accel_chan_dump(c->chan, "a frame's copy"); e = AGPU_EBUSY; }
        else IOSleep(0), IODelay(20);
    }
    if (e) { mk_log("card copy: failed (%d): from here the processor copies the frames", e); c->dead = true; }
    return !e;
}
