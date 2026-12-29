/*
 * rmmodel.h: a small model of NVIDIA's resource manager and of a GPU behind it, for host tests of src/nvos/accel.c
 * (accelcheck.c, clientcheck.cpp). Included by one C file per test.
 *
 * What it keeps of RM, each from reading the open modules or from a run on a card:
 *  - NV04_MAP_MEMORY follows the privilege its client was made with. On a user client video memory "maps" to a bus
 *    address with status 0 and system memory fails (the first run on a card).
 *  - only kernel clients duplicate across clients; a duplicate keeps the memory alive.
 *  - fixed reservations in a VA space do not overlap and start above RM's reserved base; a GPU mapping stays inside its
 *    reservation and its memory.
 *  - a channel runs once it is scheduled and its doorbell is rung with its token. It reads GP_PUT, the GPFIFO and the
 *    pushes through the connection's VA space. An address nothing is mapped at kills it: RM writes the error notifier.
 *  - the doorbell is where RM rings it: NV_VIRTUAL_FUNCTION_DOORBELL in the physical function's copy of the registers.
 *    A write anywhere else starts nothing. Turing writes GP_GET back to USERD, Blackwell does not.
 *  - the GPU reads system memory through snooping mappings only: the CPU has it cached.
 *  - freed video memory is zero when it is handed out again (RM scrubs on free). model_old_data = 1: it is not.
 *  - a channel whose push waits for a semaphore gives way to the others (gpumodel.h has what the engines do).
 *  - a copy object on a GR0 channel names the partner engine that the channel's class gives.
 * model_turing = 1 before model_init: a Turing card (its classes, GP_GET, 64-bit releases). Only the model has run that.
 * The n-th call RM could refuse fails with model_fail_op = n.
 *
 * SPDX-License-Identifier: MIT
 */
#include <time.h>
#include <sys/mman.h>
#include "../src/nvos/accel.c"
#include "../src/nvos/family.c"
#include "swref/published/turing/tu102/dev_vm.h"

int printf(const char *, ...);
extern void *calloc(__SIZE_TYPE__, __SIZE_TYPE__);
extern void free(void *);
extern char *getenv(const char *);
extern int atoi(const char *);
/* from the test: around every RM call and GPU step (a lock, a stack check), and a broken rule */
void model_enter(void);
void model_leave(void);
void model_failed(const char *what, int line);

#define BAR0 0xc4000000ull
#define BAR1 0x80000000ull
#define BUS_AT(i) (BAR1 + 0x200000ull * (i))
#define NOBJ 2048
#define NMEM 256
#define VA_BASE 0x4000000ull            /* gvaspaceGetReservedVaspaceBase: 1 or 64 MiB */
/* The card refuses 0x1000 at 0x70001000 even with the attribute for 4 KiB pages, and takes addresses in steps of 64 KiB: so this is 64 KiB
 * there, or RM would have refused those, too. MODEL_COMP_PAGE tries another one, MODEL_SAY=1 tells refusals, 2 every reservation */
static NvU64 compPage(void) { const char *e = getenv("MODEL_COMP_PAGE"); return e ? (NvU64)atoi(e) : 0x10000; }
static int sayRm(void) { const char *e = getenv("MODEL_SAY"); return e ? atoi(e) : 0; }
static struct obj { NvHandle client, h, parent; NvU32 cls; int mem, maps, sparse; NvU64 va, size, pages; } objs[NOBJ];      /* pages: the page sizes a reservation has tables for */
static struct mem { int refs, vram; NvU64 size; NvU8 *va; NvU64 *pages; } mems[NMEM];
static NvU8 vram[NMEM][0x200000] __attribute__((aligned(4096)));        /* memory i, at BUS_AT(i) */
static struct dma { NvHandle client, hDma; int mem; NvU64 va, off, size; int snoop; NvU32 kind; } dmas[NOBJ];
#define NCHAN 48                /* more than the 16 the driver lets a program have, and than thirty programs with one each */
static struct chan {
    NvHandle client, h;
    int sched, dead, userd, err;
    NvU32 token, get, entries, at;      /* at: where in the push at get it goes on */
    int waiting;
    int level;                          /* interleave level, -1: never set */
    int slow;                           /* each of its jobs takes so many ms */
    NvU64 busyUntil;                    /* the one it is at */
    NvU64 ctx, ctxSize;                 /* buffers for being interrupted inside a job: with them others go on meanwhile */
    NvU64 gpfifo;
    NvU64 errorAt;                      /* model_late_error: its error is written then */
} chans[NCHAN];
static NvU64 tokensGiven;              /* bit i: channel slot i has had its token */
static struct { NvHandle h; int kernel; } clients[4096];       /* never used again */
static int nclient, channelPriv = -1, eventArmed;
static NvU32 failDup, failMap;
static nvc_dev dev;
nvc_dev *nvc_the_dev = &dev;
#define DOORBELL (DRF_BASE(NV_VIRTUAL_FUNCTION_FULL_PHYS_OFFSET) + NV_VIRTUAL_FUNCTION_DOORBELL)
int model_gb205;                       /* GB205 and GB206 share engine classes */
int model_turing;                       /* 2: Ampere, which differs from Turing in its classes only. 3: Ada, the same again */
#define CHAN_CLASS (model_turing >= 2 ? 0xc56fu : model_turing ? 0xc46fu : 0xca6fu)
#define PARTNER NV2080_ENGINE_TYPE_COPY2     /* not COPY0: a fallback shows */
static NvU32 strayReg;
static NvU32 doorbellReg, boot0Reg = 0x1b6000a1;
int model_card_gone;    /* card.c gave it up */
int nvc_card_here(void) { return !model_card_gone; }
NvU32 nvc_card_id(void) { return boot0Reg; }
int model_dumps;       /* stuck channels reported to the end */
int model_ops, model_fail_op, model_interrupts, model_hang, model_bad_copy, model_bad_program, model_old_data;
int model_lenient, model_ignored;       /* gpumodel.h */
int model_slow_ms;      /* channels made from now on have jobs of that length */
int model_solid;        /* 1: jobs that can't be interrupted, buffers or not: one large draw */
int model_next_any;     /* 1: the next one on the card may be anybody's channel, the newest; 0: WindowServer's */
int model_endless;      /* 1: the next work that starts is a draw that never ends, and nothing else runs until the time limit ends it */
int model_interleaved, model_limit_ms = 4295;   /* the policy; RM's own limit */
int model_late_error;   /* so many ms after the time limit has ended a job the channel's error is written: the others' jobs run meanwhile */
static int stuckChan = -1, firstChan;
static NvU64 stuckSince;
static NvU64 modelMs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (NvU64)t.tv_sec * 1000 + (NvU64)t.tv_nsec / 1000000; }
int model_refuse;       /* the method that starts an engine: the card refuses it and RM kills the channel (Xid 13) */
#define CHECK(c) do { if (!(c)) model_failed(#c, __LINE__); } while (0)

static void model_init(void)
{
    dev.started = 1;
    dev.desc.vendor = 0x10de; dev.desc.device = model_turing == 3 ? 0x2684 : model_turing == 2 ? 0x25a0 : model_turing ? 0x2188 : 0x2d04;
    if (model_gb205) { dev.desc.device = 0x2f04; boot0Reg = 0x1b5000a1; }
    if (model_turing) boot0Reg = model_turing == 3 ? 0x192000a1 : model_turing == 2 ? 0x177000a1 : 0x168000a1;
    dev.desc.bar[0].phys = BAR0; dev.desc.bar[0].size = 0x4000000;
    dev.desc.bar[1].phys = BAR1; dev.desc.bar[1].size = 0x10000000;
    nvc_r = nvc_regs_for(model_turing == 3 ? NVC_FAMILY_AD10X : model_turing == 2 ? NVC_FAMILY_GA10X_AD10X : model_turing ? NVC_FAMILY_TURING : NVC_FAMILY_GB20X);
}

static int kernelClient(NvHandle h) { for (int i = 0; i < nclient; i++) if (clients[i].h == h) return clients[i].kernel; return -1; }
static struct obj *find(NvHandle c, NvHandle h)
{
    for (int i = 0; i < NOBJ; i++) if (objs[i].h && objs[i].client == c && objs[i].h == h) return &objs[i];
    return NULL;
}
static struct chan *chanOf(NvHandle c, NvHandle h)
{
    for (int i = 0; i < NCHAN; i++) if (chans[i].h && chans[i].client == c && chans[i].h == h) return &chans[i];
    return NULL;
}
/* objects of a class, 0: all (NV01_ROOT is 0 too) */
static int count(NvU32 cls) { int n = 0; for (int i = 0; i < NOBJ; i++) n += objs[i].h && (!cls || objs[i].cls == cls); return n; }
static int mapped(void) { int n = 0; for (int i = 0; i < NOBJ; i++) n += objs[i].h ? objs[i].maps : 0; return n; }
static int memories(void) { int n = 0; for (int i = 0; i < NMEM; i++) n += mems[i].refs > 0; return n; }
static struct obj *add(NvHandle c, NvHandle h, NvHandle parent, NvU32 cls, int mem)
{
    for (int i = 0; i < NOBJ; i++) if (!objs[i].h) {
        objs[i] = (struct obj){ .client = c, .h = h, .parent = parent, .cls = cls, .mem = mem };
        return &objs[i];
    }
    CHECK(!"model full");
    return NULL;
}
static void drop(struct obj *o, int all)
{
    NvHandle c = o->client, h = o->h;
    struct chan *ch = chanOf(c, h);
    if (o->mem && --mems[o->mem].refs == 0) {
        struct mem *m = &mems[o->mem];
        for (int i = 0; !all && i < NOBJ; i++) CHECK(!dmas[i].size || dmas[i].mem != o->mem);       /* freed under a GPU mapping */
        for (int i = 0; !all && i < NCHAN; i++) CHECK(!chans[i].h || (chans[i].userd != o->mem && chans[i].err != o->mem));
        if (!m->vram) free(m->va);
        else if (m->size > sizeof(vram[0])) munmap(m->va, m->size);
        free(m->pages);
        m->va = NULL; m->pages = NULL;
    }
    for (int i = 0; i < NOBJ; i++) if (dmas[i].size && dmas[i].client == c && dmas[i].hDma == h) dmas[i].size = 0;
    if (ch) ch->h = 0;
    o->h = 0;
    for (int i = 0; i < NOBJ; i++) if (objs[i].h && objs[i].client == c && objs[i].parent == h) drop(&objs[i], all);
}

/* CPU address of a byte of memory m */
static NvU8 *memAt(int m, NvU64 off)
{
    return mems[m].pages ? (NvU8 *)(mems[m].pages[off >> 12] + (off & 4095)) : mems[m].va + off;
}
/* what the GPU reaches at va: 1 memory, 2 unbacked sparse, 0 nothing */
static int translate(NvHandle c, NvU64 va, NvU8 **p)
{
    for (int i = 0; i < NOBJ; i++)
        if (dmas[i].size && dmas[i].client == c && va >= dmas[i].va && va < dmas[i].va + dmas[i].size) {
            CHECK(mems[dmas[i].mem].vram || dmas[i].snoop);
            *p = memAt(dmas[i].mem, dmas[i].off + (va - dmas[i].va));
            return 1;
        }
    for (int i = 0; i < NOBJ; i++)
        if (objs[i].h && objs[i].client == c && objs[i].sparse && va >= objs[i].va && va < objs[i].va + objs[i].size) return 2;
    return 0;
}
static NvU64 gm_bad;         /* the last address the GPU found nothing at */
static int gpuRead(NvHandle c, NvU64 va, void *to, NvU64 n)
{
    while (n) {
        NvU64 k = 4096 - (va & 4095);
        NvU8 *p;
        int t = translate(c, va, &p);
        if (k > n) k = n;
        if (!t) { gm_bad = va; return 0; }
        if (t == 1) __builtin_memcpy(to, p, k); else __builtin_memset(to, 0, k);
        va += k; to = (NvU8 *)to + k; n -= k;
    }
    return 1;
}
static int gpuWrite(NvHandle c, NvU64 va, const void *from, NvU64 n)
{
    while (n) {
        NvU64 k = 4096 - (va & 4095);
        NvU8 *p;
        int t = translate(c, va, &p);
        if (k > n) k = n;
        if (!t) { gm_bad = va; return 0; }
        if (t == 1) __builtin_memcpy(p, from, k);
        va += k; from = (const NvU8 *)from + k; n -= k;
    }
    return 1;
}

static int gm_rd(void *who, NvU64 va, void *to, NvU64 n) { return gpuRead(((struct chan *)who)->client, va, to, n); }
static int gm_wr(void *who, NvU64 va, const void *from, NvU64 n) { return gpuWrite(((struct chan *)who)->client, va, from, n); }
static int gm_kind(void *who, NvU64 va)
{
    for (int i = 0; i < NOBJ; i++)
        if (dmas[i].size && dmas[i].client == ((struct chan *)who)->client && va >= dmas[i].va && va < dmas[i].va + dmas[i].size) return (int)dmas[i].kind;
    return -1;
}
static int gm_class(void *who, NvU32 cls)
{
    struct chan *ch = who;
    for (int i = 0; i < NOBJ; i++) if (objs[i].h && objs[i].client == ch->client && objs[i].parent == ch->h && objs[i].cls == cls) return 1;
    return 0;
}
static void gm_interrupt(void *who)
{
    (void)who;
    model_interrupts++;
    if (eventArmed) evCallback.func(evCallback.arg, NULL, 0, 0, 0);
}
#define GM_CHECK CHECK
#include "gpumodel.h"
static struct gm engines[NCHAN];

static NvU32 *statusOf(nvidia_kernel_rmapi_ops_t *o)
{
    switch (o->op) {
    case NV04_ALLOC: return &o->params.alloc.status;
    case NV01_FREE: return &o->params.free.status;
    case NV04_CONTROL: return &o->params.control.status;
    case NV04_DUP_OBJECT: return &o->params.dupObject.status;
    case NV04_MAP_MEMORY: return &o->params.mapMemory.status;
    case NV04_UNMAP_MEMORY: return &o->params.unmapMemory.status;
    case NV04_MAP_MEMORY_DMA: return &o->params.mapMemoryDma.status;
    case NV04_UNMAP_MEMORY_DMA: return &o->params.unmapMemoryDma.status;
    }
    CHECK(!"known operation");
    return &o->params.alloc.status;
}

/* memmgrAllocResources, memmgrAllocDetermineAlignment_GM107, gvaspaceApplyDefaultAlignment and eheapAlloc for a fixed address: what RM makes of
 * the range asked for, and whether it takes it */
static int reserveVa(NV_MEMORY_ALLOCATION_PARAMS *mp, NvU64 *pages)
{
    const NvU64 K4 = 0x1000, K64 = 0x10000, M2 = 0x200000, va = mp->offset, size = mp->size;
    const int force = !!(mp->flags & NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE);
    NvU64 align = force || (mp->flags & NVOS32_ALLOC_FLAGS_ALIGNMENT_HINT) ? mp->alignment : K4, hw;
    switch (DRF_VAL(OS32, _ATTR, _PAGE_SIZE, mp->attr)) {
    case NVOS32_ATTR_PAGE_SIZE_4KB: hw = *pages = K4; break;
    case NVOS32_ATTR_PAGE_SIZE_BIG: hw = *pages = K64; break;
    case NVOS32_ATTR_PAGE_SIZE_HUGE: hw = *pages = M2; break;
    default: hw = size >= M2 ? M2 : K64; *pages = K4 | K64 | hw;
    }
    if (align && !(align > hw ? align % hw : hw % align)) align = align > hw ? align : hw;
    else if (align && force) return 1;
    else align = hw;
    mp->offset -= mp->offset % align;                           /* alignPad */
    mp->size = (mp->size + hw - 1) & ~(hw - 1);
    if (!force) { if (align < hw) align = hw; if (align < compPage()) align = compPage(); }
    if (sayRm() > 1 || (sayRm() && (mp->offset % align || mp->offset != va)))
        printf("model: RM %s 0x%llx +0x%llx: 0x%llx +0x%llx, alignment 0x%llx\n", mp->offset % align ? "refuses" : "reserves", va, size, mp->offset, mp->size, align);
    return mp->offset % align != 0;
}

static NvU32 allocObject(nvidia_kernel_rmapi_ops_t *o, int kernel)
{
    NvU64 pages = 0;
    NvHandle c = o->params.alloc.hRoot, h = o->params.alloc.hObjectNew, parent = o->params.alloc.hObjectParent;
    NvU32 cls = o->params.alloc.hClass;
    void *p = NvP64_VALUE(o->params.alloc.pAllocParms);
    NV_MEMORY_ALLOCATION_PARAMS *mp = p;
    struct obj *x;
    int m = 0;
    if (cls == NV01_ROOT) {
        CHECK(nclient < 4096);
        c = 0xc1d00000u + (NvU32)nclient;
        clients[nclient].h = c; clients[nclient++].kernel = kernel;
        add(c, c, 0, cls, 0);
        *(NvHandle *)p = c;
        return 0;
    }
    CHECK(find(c, parent));
    CHECK(!find(c, h));
    if (cls == NV01_MEMORY_LOCAL_USER || cls == NV01_MEMORY_SYSTEM || cls == NV01_MEMORY_SYSTEM_OS_DESCRIPTOR) {
        for (m = 1; m < NMEM && mems[m].refs; m++) ;
        if (m == NMEM) return NV_ERR_INSUFFICIENT_RESOURCES;
        mems[m] = (struct mem){ .refs = 1, .vram = cls == NV01_MEMORY_LOCAL_USER };
        if (cls == NV01_MEMORY_SYSTEM_OS_DESCRIPTOR) {
            NV_OS_DESC_MEMORY_ALLOCATION_PARAMS *d = p;
            const nvc_pagelist *l = NvP64_VALUE(d->descriptor);
            CHECK(d->limit + 1 == l->count * 4096);
            mems[m].size = l->count * 4096;
            mems[m].pages = calloc(l->count, 8);
            for (NvU64 i = 0; i < l->count; i++) mems[m].pages[i] = l->phys[i];
        } else {
            mems[m].size = mp->size;
            if (mems[m].vram && mp->size > sizeof(vram[m])) {         /* large: its own pages, which BAR1 does not show */
                mems[m].va = mmap(NULL, mp->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
                CHECK(mems[m].va != MAP_FAILED);
                if (model_old_data) __builtin_memset(mems[m].va, 0xaa, mp->size);
            } else mems[m].va = !mems[m].vram ? calloc(1, mp->size) : model_old_data ? vram[m] : __builtin_memset(vram[m], 0, mp->size);
        }
    }
    if (cls == NV50_MEMORY_VIRTUAL) {
        CHECK(find(c, mp->hVASpace));
        if ((mp->offset | mp->size) & 4095 || !mp->size || mp->offset < VA_BASE) return NV_ERR_INVALID_ARGUMENT;
        if (reserveVa(mp, &pages)) return NV_ERR_INSUFFICIENT_RESOURCES;
        for (int i = 0; i < NOBJ; i++)
            if (objs[i].h && objs[i].client == c && objs[i].size && objs[i].va < mp->offset + mp->size &&
                mp->offset < objs[i].va + objs[i].size) {
                if (sayRm()) printf("model: RM refuses 0x%llx +0x%llx: taken by 0x%llx +0x%llx\n", mp->offset, mp->size, objs[i].va, objs[i].size);
                return NV_ERR_INSUFFICIENT_RESOURCES;
            }
    }
    if (cls == CHAN_CLASS) {
        NV_CHANNEL_ALLOC_PARAMS *cp = p;
        struct obj *userd = find(c, cp->hUserdMemory[0]), *err = find(c, cp->hObjectError);
        int i;
        for (i = 0; i < NCHAN && chans[i].h; i++) ;
        CHECK(i < NCHAN && userd && userd->mem && err && err->mem && find(c, cp->hVASpace) && !(cp->gpFifoEntries & (cp->gpFifoEntries - 1)));
        if (i == NCHAN || !userd || !err) return NV_ERR_INVALID_ARGUMENT;
        tokensGiven |= 1ull << i;
        chans[i] = (struct chan){ .client = c, .h = h, .userd = userd->mem, .err = err->mem, .token = 0x10000u + (NvU32)i + 1,
                                  .level = -1, .slow = model_slow_ms, .entries = cp->gpFifoEntries, .gpfifo = cp->gpFifoOffset };
        __builtin_memset(&engines[i], 0, sizeof(engines[i]));
        engines[i].who = &chans[i];
        channelPriv = kernelClient(c);
    }
    if ((cls & 0xff) == 0xb5) CHECK(((NVB0B5_ALLOCATION_PARAMETERS *)p)->engineType == PARTNER || model_fail_op);
    if (!(x = add(c, h, parent, cls, m))) return NV_ERR_NO_MEMORY;
    if (cls == NV50_MEMORY_VIRTUAL) { x->va = mp->offset; x->size = mp->size; x->sparse = !!(mp->flags & NVOS32_ALLOC_FLAGS_SPARSE); x->pages = pages; }
    return 0;
}

static NvU32 ctxSizeOf(NvU32 id)
{
    static const NvU32 graphics[6] = { 12058624, 1997824, 2150400, 131072, 6141056, 532480 };
    return id >= 0xa && id <= 0xf ? graphics[id - 0xa] : 0;
}
static int covered(NvHandle c, NvU64 va, NvU64 size)
{
    for (int i = 0; i < NOBJ; i++) if (dmas[i].size && dmas[i].client == c && va >= dmas[i].va && va + size <= dmas[i].va + dmas[i].size) return 1;
    return 0;
}
/* the card writes to these addresses whenever it interrupts the channel: each must be there, large enough and apart from the others */
static NvU32 preemptBind(NvHandle c, NV2080_CTRL_GR_CTXSW_PREEMPTION_BIND_PARAMS *b)
{
    struct chan *ch = chanOf(c, b->hChannel);
    NvU64 need[NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END] = { ctxSizeOf(0xa) }, lo = ~0ull, hi = 0;
    CHECK(ch && b->hClient == c);
    if (!ch) return NV_ERR_INVALID_OBJECT_HANDLE;
    CHECK(!ch->sched && ch - chans != stuckChan && !ch->ctx);           /* only between two jobs, and once */
    CHECK(b->flags && b->cilpPreemptMode != NV2080_CTRL_SET_CTXSW_PREEMPTION_MODE_COMPUTE_CILP);
    if (b->flags & 2) for (NvU32 i = 1; i < 5; i++) need[i] = ctxSizeOf(0xb + i);
    for (int i = 0; i < NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND_BUFFERS_END; i++) if (need[i]) {
        const NvU64 at = b->vMemPtrs[i];
        CHECK(at && covered(c, at, need[i]));
        for (int k = 0; k < i; k++) CHECK(!need[k] || at >= b->vMemPtrs[k] + need[k] || b->vMemPtrs[k] >= at + need[i]);
        if (at < lo) lo = at;
        if (at + need[i] > hi) hi = at + need[i];
    }
    ch->ctx = lo; ch->ctxSize = hi - lo;
    return 0;
}

static NvU32 control(NvHandle c, NvHandle h, NvU32 cmd, void *p)
{
    struct chan *ch = chanOf(c, h);
    CHECK(find(c, h));
    switch (cmd) {
    case NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2: {
        static const NvU32 gb[8] = { 0xca6f, 0xce97, 0xcec0, 0xcab5, 0xc9b5, 0x902d, 0xa140, 0xcb97 };
        static const NvU32 tu[8] = { 0xc46f, 0xc597, 0xc5c0, 0xc5b5, 0xc3b5, 0x902d, 0xa140, 0xb197 };
        static const NvU32 ga[8] = { 0xc56f, 0xc797, 0xc7c0, 0xc7b5, 0xc6b5, 0x902d, 0xa140, 0xc597 };
        static const NvU32 ad[8] = { 0xc56f, 0xc997, 0xc9c0, 0xc7b5, 0xc6b5, 0x902d, 0xa140, 0xc797 };
        const NvU32 *k = model_turing == 3 ? ad : model_turing == 2 ? ga : model_turing ? tu : gb;
        NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS *l = p;
        for (l->numClasses = 0; l->numClasses < 8; l->numClasses++) l->classList[l->numClasses] = k[l->numClasses];
        break; }
    case NV2080_CTRL_CMD_FB_GET_INFO_V2: ((NV2080_CTRL_FB_GET_INFO_V2_PARAMS *)p)->fbInfoList[0].data = 16u << 20; break;
    case NV2080_CTRL_CMD_GR_GET_ZCULL_INFO: {       /* made up, but usable: zeros would be a divisor of nothing in NVK */
        NV2080_CTRL_GR_GET_ZCULL_INFO_PARAMS *z = p;
        z->widthAlignPixels = z->heightAlignPixels = 32; z->pixelSquaresByAliquots = 1024; z->aliquotTotal = 8192;
        z->zcullRegionByteMultiplier = 32; z->zcullRegionHeaderSize = 224; z->zcullSubregionHeaderSize = 448;
        z->subregionCount = 16; z->subregionWidthAlignPixels = 256; z->subregionHeightAlignPixels = 128;
        break;
    }
    case NV2080_CTRL_CMD_GR_GET_GPC_MASK: ((NV2080_CTRL_GR_GET_GPC_MASK_PARAMS *)p)->gpcMask = 7; break;
    case NV2080_CTRL_CMD_GR_GET_TPC_MASK: ((NV2080_CTRL_GR_GET_TPC_MASK_PARAMS *)p)->tpcMask = 0x3f; break;
    case NV2080_CTRL_CMD_GPU_GET_ENGINE_PARTNERLIST: {
        NV2080_CTRL_GPU_GET_ENGINE_PARTNERLIST_PARAMS *l = p;
        if (l->partnershipClassId != CHAN_CLASS) return NV_ERR_NOT_SUPPORTED;
        l->numPartners = 1; l->partnerList[0] = PARTNER;
        break; }
    case NVB06F_CTRL_CMD_GET_CHANNEL_HW_STATE: case NV906F_CTRL_CMD_GET_MMU_FAULT_INFO: CHECK(ch); break;
    case NV208F_CTRL_CMD_FIFO_GET_CHANNEL_STATE:
        CHECK(chanOf(((NV208F_CTRL_FIFO_GET_CHANNEL_STATE_PARAMS *)p)->hClient, ((NV208F_CTRL_FIFO_GET_CHANNEL_STATE_PARAMS *)p)->hChannel));
        model_dumps++;
        break;
    case NVA06F_CTRL_CMD_GPFIFO_SCHEDULE: CHECK(ch); if (ch) ch->sched = ((NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS *)p)->bEnable; break;
    case NV0080_CTRL_CMD_FIFO_GET_ENGINE_CONTEXT_PROPERTIES: {   /* an RTX 3070's */
        NV0080_CTRL_FIFO_GET_ENGINE_CONTEXT_PROPERTIES_PARAMS *e = p;
        CHECK(kernelClient(c) == 1);
        e->size = ctxSizeOf(e->engineId); e->alignment = 4096;
        break; }
    case NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN:
        CHECK(ch);
        if (ch) ((NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS *)p)->workSubmitToken = ch->token;
        break;
    case NV2080_CTRL_CMD_FIFO_CONFIG_CTXSW_TIMEOUT:
        CHECK(kernelClient(c) == 1 && ((NV2080_CTRL_FIFO_CONFIG_CTXSW_TIMEOUT_PARAMS *)p)->bEnable);
        model_limit_ms = (int)((NvU64)((NV2080_CTRL_FIFO_CONFIG_CTXSW_TIMEOUT_PARAMS *)p)->timeout * 1024 / 1000000);
        break;
    case NV2080_CTRL_CMD_FIFO_RUNLIST_SET_SCHED_POLICY:
        CHECK(kernelClient(c) == 1);
        model_interleaved = ((NV2080_CTRL_FIFO_RUNLIST_SET_SCHED_POLICY_PARAMS *)p)->schedPolicy == NV2080_CTRL_FIFO_RUNLIST_SCHED_POLICY_CHANNEL_INTERLEAVED;
        break;
    case NVA06F_CTRL_CMD_SET_INTERLEAVE_LEVEL:
        CHECK(ch && !ch->sched);
        if (ch) ch->level = (int)((NVA06F_CTRL_INTERLEAVE_LEVEL_PARAMS *)p)->channelInterleaveLevel;
        break;
    case NV2080_CTRL_CMD_GR_SET_CTXSW_PREEMPTION_MODE: CHECK(!"the mode without buffers"); break;       /* RM takes it, and the card writes to nowhere */
    case NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND: return preemptBind(c, p);
    case NV2080_CTRL_CMD_EVENT_SET_NOTIFICATION: eventArmed = count(NV01_EVENT_KERNEL_CALLBACK_EX) == 1; break;
    }
    return 0;
}

static NvU32 mapDma(nvidia_kernel_rmapi_ops_t *o)
{
    NvHandle c = o->params.mapMemoryDma.hClient;
    struct obj *v = find(c, o->params.mapMemoryDma.hDma), *x = find(c, o->params.mapMemoryDma.hMemory);
    NvU64 va = o->params.mapMemoryDma.dmaOffset, size = o->params.mapMemoryDma.length, off = o->params.mapMemoryDma.offset;
    int i, slot = -1;
    CHECK(v && v->size && x && x->mem);
    if (!v || !x) return NV_ERR_INVALID_OBJECT_HANDLE;
    CHECK(va >= v->va && va + size <= v->va + v->size && off + size <= mems[x->mem].size);
    {   /* the page size as dmaAllocMapping_GM107 chooses it (isPageSizeCompatibleWithVA). RM maps whole pages, and puts the page that holds
         * the offset at the page that holds the address */
        NvU64 phys = !mems[x->mem].vram ? 4096 : mems[x->mem].size >= 1u << 21 ? 1u << 21 : 65536, ps, most = v->pages, lo, hi;
        while (most & (most - 1)) most &= most - 1;        /* the largest page of the reservation */
        switch (DRF_VAL(OS46, _FLAGS, _PAGE_SIZE, o->params.mapMemoryDma.flags)) {
        case NVOS46_FLAGS_PAGE_SIZE_4KB: ps = 4096; break;
        case NVOS46_FLAGS_PAGE_SIZE_BIG: ps = 65536; break;
        default: ps = !(va % phys) || va % phys == off % phys ? phys : most < phys ? most : phys;
        }
        if (ps > phys) ps = phys;
        lo = va & ~(ps - 1); hi = lo + ((off % ps + size + ps - 1) & ~(ps - 1));
        if ((va != lo && va % ps != off % ps) || lo < v->va || hi > v->va + v->size) {
            if (sayRm()) printf("model: RM refuses to map 0x%llx +0x%llx from 0x%llx in pages of 0x%llx\n", va, size, off, ps);
            return NV_ERR_INVALID_OFFSET;
        }
        CHECK(va % ps == off % ps);             /* otherwise the GPU finds other memory at this address */
        CHECK(v->pages & ps);                   /* RM made tables for these page sizes only */
        CHECK(!v->sparse || (lo == va && hi == va + size));     /* more than asked for would fill in what has to read as zeros */
    }
    for (i = 0; i < NOBJ; i++) {
        if (!dmas[i].size) { if (slot < 0) slot = i; continue; }
        CHECK(dmas[i].client != c || dmas[i].va >= va + size || va >= dmas[i].va + dmas[i].size);
    }
    CHECK(slot >= 0);
    if (slot >= 0) dmas[slot] = (struct dma){ c, v->h, x->mem, va, off, size, FLD_TEST_DRF(OS46, _FLAGS, _CACHE_SNOOP, _ENABLE, o->params.mapMemoryDma.flags),
                                             o->params.mapMemoryDma.kindOverride };
    return 0;
}

static void rm(nvidia_kernel_rmapi_ops_t *o, int kernel)
{
    NvU32 *st = statusOf(o);
    model_enter();
    *st = 0;
    if (o->op != NV01_FREE && o->op != NV04_UNMAP_MEMORY && o->op != NV04_UNMAP_MEMORY_DMA && ++model_ops == model_fail_op) {
        *st = NV_ERR_INSUFFICIENT_RESOURCES;
        model_leave();
        return;
    }
    switch (o->op) {
    case NV04_ALLOC: *st = allocObject(o, kernel); break;
    case NV04_CONTROL: *st = control(o->params.control.hClient, o->params.control.hObject, o->params.control.cmd, NvP64_VALUE(o->params.control.params)); break;
    case NV01_FREE: {
        struct obj *x = find(o->params.free.hRoot, o->params.free.hObjectOld);
        CHECK(x);
        if (x) { if (x->cls != NV01_ROOT) CHECK(!x->maps); drop(x, x->cls == NV01_ROOT); }
        break; }
    case NV04_DUP_OBJECT: {
        struct obj *x = find(o->params.dupObject.hClientSrc, o->params.dupObject.hObjectSrc);
        CHECK(x && x->mem && kernel && kernelClient(o->params.dupObject.hClient) == 1);
        CHECK(find(o->params.dupObject.hClient, o->params.dupObject.hParent));
        if ((*st = failDup) || !x) break;
        mems[x->mem].refs++;
        add(o->params.dupObject.hClient, o->params.dupObject.hObject, o->params.dupObject.hParent, x->cls, x->mem);
        break; }
    case NV04_MAP_MEMORY: {
        struct obj *x = find(o->params.mapMemory.hClient, o->params.mapMemory.hMemory);
        CHECK(x && x->mem && find(o->params.mapMemory.hClient, o->params.mapMemory.hDevice));
        if ((*st = failMap) || !x) break;
        if (kernelClient(o->params.mapMemory.hClient) != 1) {
            /* RM without a Linux file: osMapPciMemoryAreaUser's bus address, or nv_alloc_user_mapping's refusal */
            if (mems[x->mem].vram) o->params.mapMemory.pLinearAddress = (NvP64)BUS_AT(x->mem);
            else *st = NV_ERR_NOT_SUPPORTED;
            break;
        }
        CHECK(o->params.mapMemory.length <= mems[x->mem].size);
        x->maps++;
        o->params.mapMemory.pLinearAddress = NV_PTR_TO_NvP64(mems[x->mem].va);
        break; }
    case NV04_UNMAP_MEMORY: {
        struct obj *x = find(o->params.unmapMemory.hClient, o->params.unmapMemory.hMemory);
        CHECK(x && x->mem && x->maps == 1 && NvP64_VALUE(o->params.unmapMemory.pLinearAddress) == mems[x->mem].va);
        CHECK(find(o->params.unmapMemory.hClient, o->params.unmapMemory.hDevice));
        if (x) x->maps--;
        break; }
    case NV04_MAP_MEMORY_DMA: *st = mapDma(o); break;
    case NV04_UNMAP_MEMORY_DMA: {
        int i;
        NvU64 wide = 0;
        for (i = 0; i < NOBJ; i++) if (dmas[i].size && dmas[i].client == o->params.unmapMemoryDma.hClient && dmas[i].va == o->params.unmapMemoryDma.dmaOffset) wide = dmas[i].size;
        for (i = 0; i < NCHAN; i++)     /* a channel's buffers go after it */
            CHECK(!chans[i].h || !chans[i].ctx || chans[i].client != o->params.unmapMemoryDma.hClient || o->params.unmapMemoryDma.dmaOffset >= chans[i].ctx + chans[i].ctxSize ||
                  o->params.unmapMemoryDma.dmaOffset + wide <= chans[i].ctx);
        for (i = 0; i < NOBJ; i++)
            if (dmas[i].size && dmas[i].client == o->params.unmapMemoryDma.hClient && dmas[i].hDma == o->params.unmapMemoryDma.hDma &&
                dmas[i].va == o->params.unmapMemoryDma.dmaOffset) break;
        CHECK(i < NOBJ);
        if (i < NOBJ) dmas[i].size = 0;
        break; }
    }
    model_leave();
}
void NV_API_CALL rm_kernel_rmapi_op(nvidia_stack_t *sp, void *ops) { rm(ops, 1); }
void NV_API_CALL nvc_rm_user_op(void *ops) { rm(ops, 0); }

/* ---- the GPU ---------------------------------------------------------------------------------------------------------- */
/* how many channels have this level */
int model_channels(int level) { int n = 0; for (int i = 0; i < NCHAN; i++) n += chans[i].h && chans[i].level == level; return n; }
/* one look at the doorbell and at the channels that wait; nonzero if there was something to do */
int model_bound(void) { int n = 0; for (int i = 0; i < NCHAN; i++) n += chans[i].h && chans[i].ctx; return n; }
static void limitError(struct chan *s)
{
    NvU8 *n = memAt(s->err, 0);
    s->errorAt = 0;
    *(NvU32 *)(n + 8) = 109;
    __atomic_store_n((NvU16 *)(n + 14), 0xffff, __ATOMIC_RELEASE);
}
int model_gpu(void)
{
    NvU32 token = __atomic_exchange_n(&doorbellReg, 0, __ATOMIC_ACQ_REL);
    int waiting = 0, rung = 0;
    for (int i = 0; i < NCHAN; i++) waiting |= __atomic_load_n(&chans[i].waiting, __ATOMIC_RELAXED);
    if (model_late_error) {
        model_enter();
        for (int i = 0; i < NCHAN; i++) if (chans[i].h && chans[i].errorAt && modelMs() >= chans[i].errorAt) limitError(&chans[i]);
        model_leave();
    }
    if (!token && !waiting && stuckChan < 0) return 0;
    model_enter();
    /* a draw that never ends has the engine: the limit runs while somebody else wants it, then that channel dies */
    if (stuckChan >= 0) {
        int others = 0;
        struct chan *s = &chans[stuckChan];
        if (!s->h) stuckChan = -1;              /* freed: RM takes it off the engine */
        else if (s->busyUntil && modelMs() >= s->busyUntil) { firstChan = stuckChan + 1; stuckChan = -1; }     /* its job is done */
        else {
            for (int i = 0; i < NCHAN; i++)
                if (chans[i].h && i != stuckChan && chans[i].sched && !chans[i].dead)
                    others |= chans[i].get != ((volatile NvU32 *)memAt(chans[i].userd, CHAN_USERD))[USERD_GP_PUT / 4];
            if (!others) stuckSince = modelMs();
            else if (modelMs() - stuckSince >= (NvU64)model_limit_ms) {
                if (model_late_error) s->errorAt = modelMs() + (NvU64)model_late_error; else limitError(s);
                s->dead = 1;
                stuckChan = -1;
            }
        }
        for (int i = 0; i < NCHAN; i++) if (chans[i].h && !chans[i].dead) chans[i].waiting = 1;
        if (stuckChan >= 0) { model_leave(); return 0; }
    }
    /* one register stands for the doorbell: of two rings close together only the last is seen. So a ring with a token
     * that some channel has, or had, is a ring for all of them: the channel of the last ring may be gone by now, and the
     * one whose ring it covered still waits. */
    rung = token > 0x10000u && token <= 0x10000u + NCHAN && (tokensGiven >> (token - 0x10001u) & 1);
    for (int k = 0; k < NCHAN; k++) {
        const int i = (firstChan + k) % NCHAN;
        struct chan *ch = &chans[i];
        volatile NvU32 *userd;
        int rc = GM_ON;
        if (!ch->h || (!rung && !ch->waiting) || !ch->sched || ch->dead || model_hang) continue;
        userd = (volatile NvU32 *)memAt(ch->userd, CHAN_USERD);
        ch->waiting = 0;
        if (model_endless && ch->get != userd[USERD_GP_PUT / 4]) { model_endless = 0; stuckChan = i; stuckSince = modelMs(); break; }
        while (ch->get != userd[USERD_GP_PUT / 4]) {
            NvU32 e[2];
            if (ch->slow && !ch->busyUntil) {
                ch->busyUntil = modelMs() + (NvU64)ch->slow;
                if (!ch->ctx || model_solid) { stuckChan = i; stuckSince = modelMs(); break; }
            }
            if (ch->slow && modelMs() < ch->busyUntil) { ch->waiting = 1; break; }     /* it lets the others in meanwhile */
            ch->busyUntil = 0;
            CHECK(userd[USERD_GP_PUT / 4] < ch->entries);
            if (!gpuRead(ch->client, ch->gpfifo + ch->get * 8, e, 8) ||
                (rc = gm_push(&engines[i], (e[0] & ~3u) | (NvU64)(e[1] & 0xff) << 32, e[1] >> 10 & 0x1fffff, &ch->at)) == GM_FAULT || rc == GM_REFUSED) {
                NvU8 *n = memAt(ch->err, 0);
                *(NvU32 *)(n + 8) = rc == GM_REFUSED ? 13 : 31;         /* Xid 31: an MMU fault */
                if (model_lenient) printf("model: channel %d killed: Xid %d, last method 0x%x of class 0x%x, last bad address 0x%llx\n", i,
                                          rc == GM_REFUSED ? 13 : 31, gm_last[0], gm_last[1], (unsigned long long)gm_bad);
                __atomic_store_n((NvU16 *)(n + 14), 0xffff, __ATOMIC_RELEASE);
                ch->dead = 1;
                break;
            }
            if (rc == GM_WAIT) { ch->waiting = 1; break; }
            ch->at = 0;
            ch->get = (ch->get + 1) % ch->entries;
            if (model_turing) userd[USERD_GP_GET / 4] = ch->get;
        }
        if (stuckChan >= 0) break;
    }
    model_leave();
    return !!token;
}

/* ---- stand-ins for the kext --------------------------------------------------------------------------------------------- */
int nvc_mock(void) { return 0; }
int nvc_bar1_taken(void) { return 0; }
int model_given_up;             /* RM found the card gone (Xid 79) */
int nvc_card_given_up(void) { return model_given_up; }
/* the card falls off the bus: every register reads as all ones, and no work gets done any more */
void model_fall_off(void) { __atomic_store_n(&boot0Reg, 0xffffffffu, __ATOMIC_RELEASE); model_hang = 1; }
/* kms.c is not part of this model: nothing is lit */
int nvc_head_memory(int head, uint32_t *hClient, uint32_t *hMem, uint64_t *size) { (void)head; (void)hClient; (void)hMem; (void)size; return 0; }
NvU32 NV_API_CALL nvc_rm_chan_state(NvHandle hClient, NvHandle hChannel, NvBool ramfc, nvc_chan_state *s)
{
    struct chan *ch;
    model_enter();
    __builtin_memset(s, 0, sizeof *s);
    CHECK((ch = chanOf(hClient, hChannel)));
    s->doorbell = DOORBELL;
    if (ch && !(model_turing == 1)) {
        s->chram_at = 0x1000;
        /* as read on an RTX 3050 Ti while one draw kept the engine: the one that draws, the next one, whose methods the host has already
         * and which claims the engine too, the others that wait, and one without work whose context is still there */
        const int work = ch->get != ((volatile NvU32 *)memAt(ch->userd, CHAN_USERD))[USERD_GP_PUT / 4];
        int next = -1;
        if (stuckChan >= 0) for (int i = 0; i < NCHAN && (next < 0 || model_next_any); i++)
            if (chans[i].h && i != stuckChan && chans[i].sched && (chans[i].level == 2) == !model_next_any && chans[i].get != ((volatile NvU32 *)memAt(chans[i].userd, CHAN_USERD))[USERD_GP_PUT / 4]) next = i;
        s->chram = ch - chans == stuckChan || (ch->busyUntil > modelMs() && ch->sched && stuckChan < 0) ? 0x98e : ch - chans == next ? 0xcce : work && ch->sched ? 0x10a : ch->sched ? 1u << 1 : 0;
    }
    if (ramfc && ch) { s->ramfc = 0x1000; s->fc[38] = ch->get; }
    model_leave();
    return 0;
}
void *mk_memset(void *d, int c, size_t n) { return __builtin_memset(d, c, n); }
void *mk_memcpy(void *d, const void *s, size_t n) { return __builtin_memcpy(d, s, n); }
NvU32 NV_API_CALL os_string_length(const char *s) { return (NvU32)__builtin_strlen(s); }
void mk_unmap(void *va) {}
void *mk_map_phys(uint64_t phys, uint64_t size, int cache)
{
    return phys == BAR0 ? &boot0Reg : phys == BAR0 + DOORBELL ? &doorbellReg : &strayReg;
}
uint64_t mk_mapped_phys(const void *va)
{
    for (int i = 1; i < NMEM; i++) if (mems[i].refs && mems[i].va == va) return BUS_AT(i);
    return 0;
}
int model_memories(void) { return memories(); }
/* what a closed connection must leave: the completion event's client, device, subdevice and event, or nothing */
int model_clean(void) { int n = count(0); return !mapped() && !memories() && (n == 4 ? count(NV01_EVENT_KERNEL_CALLBACK_EX) == 1 : n == 0); }
