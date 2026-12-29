/*
 * hostcheck.c: checks run on the build machine (build.sh) before anything is built for macOS.
 *
 * It compiles src/nvos/family.c with stand-ins for the few mk_* calls it makes and checks
 *   - Turing's register table is exactly what the driver touched before families existed (it booted with those),
 *   - Blackwell GB20x's values against NVIDIA's open headers (family.c names them),
 *   - the family each PMC_BOOT_42 gives, and that a Turing card is told by its device ID without a register read,
 *   - that Ampere and Ada are refused unless nvc_untested=1,
 *   - the GPU interface's structures (AnathemaGPU.h) have nouveau's and AnathemaVirtGPU's layouts,
 *   - the nvc_mock test hook (src/nvos/mock.c): off unless nvc_mock=1 is given, its BAR1 test offsets, its stage names.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

typedef uint32_t NvU32;
typedef uint64_t NvU64;
#include "../src/mk.h"
#include "../src/nvos/regs.h"
#include "../src/uapi/AnathemaGPU.h"
#include <stddef.h>

/* stand-ins for the kext */
static NvU32 fake_boot42;
static int reads, untested;
static const char *args_str[2][2];     /* string boot arguments: name, value */
static uint64_t arg_mock;
int mk_boot_arg_str(const char *name, char *buf, size_t size)
{
    for (int i = 0; i < 2; i++)
        if (args_str[i][0] && strcmp(args_str[i][0], name) == 0) { snprintf(buf, size, "%s", args_str[i][1]); return 1; }
    return 0;
}
void *mk_map_phys(uint64_t phys, uint64_t size, int cache) { (void)phys; (void)size; (void)cache; reads++; return &fake_boot42; }
void mk_unmap(void *va) { (void)va; }
uint64_t mk_boot_arg(const char *name, uint64_t def)
{
    if (strcmp(name, "nvc_untested") == 0) return (uint64_t)untested;
    if (strcmp(name, "nvc_mock") == 0) return arg_mock ? arg_mock : def;
    return def;
}
void mk_log(const char *fmt, ...) { (void)fmt; }
void mk_trace_pin(const char *fmt, ...) { (void)fmt; }

#define NVC_HOSTCHECK
#include "../src/kext/irqguard.h"
#include "../src/nvos/family.c"
#include "../src/nvos/mock.c"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "hostcheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

/* page tables of format 3 as R3 read them on a GB206 (BAR1's root 0x3ed365000), and a few made-up entries */
static const struct { NvU64 at, v; } pt[] = {
    { 0x3ed365000, 0x3ea517012 }, { 0x3ea517000, 0x3ea516012 }, { 0x3ea516000, 0x3ea515012 }, { 0x3ea515000, 0x3ea514012 },
    { 0x3ea514000, 0 }, { 0x3ea514008, 0x3ea513012 }, { 0x3ea513000, 0x81 }, { 0x3ea513008, 0x1081 },
    { 0x3ea514030, 0x3ea4c6f12 }, { 0x3ea514038, 0x3ea510012 }, { 0x3ea4c6f60, 0x3e25e0681 }, { 0x3ea4c6f68, 0x640681 },
    { 0x3ea514040, 0x800001 }, { 0x3ea514050, 0 }, { 0x3ea514058, 0x3ea512012 }, { 0x3ea512000, 0x5005 },
};
static NvU64 pt_rd(NvU64 a) { for (unsigned i = 0; i < sizeof(pt) / sizeof(pt[0]); i++) if (pt[i].at == a) return pt[i].v; return 0; }

static int family(uint16_t device, NvU32 boot42, int allow)
{
    nvc_gpu_desc d;
    memset(&d, 0, sizeof(d));
    d.device = device;
    d.bar[0].phys = 0xf6000000;
    fake_boot42 = boot42;
    untested = allow;
    return nvc_gpu_family(&d) ? d.family : -1;
}

/* The interrupt's guard with a stand-in for RM: every rm_share-th message is claimed (0: none), one message in step ns. */
static uint64_t irq_now, irq_step;
static uint32_t rm_calls, rm_share;
static int rm_stand_in(void) { rm_calls++; return rm_share && rm_calls % rm_share == 0; }
static uint64_t irq_clock(void) { return irq_now; }
static int irq_run(struct nvc_irq_guard *g, int msi, uint32_t n, uint32_t share, uint64_t step)      /* messages until it is stuck, else n */
{
    rm_calls = 0; rm_share = share; irq_step = step;
    for (uint32_t i = 0; i < n; i++, irq_now += irq_step)
        if (nvc_irq_message(g, msi, rm_stand_in, irq_clock) == NVC_IRQ_STUCK) return (int)i;
    return (int)n;
}
static void irq_checks(void)
{
    struct nvc_irq_guard g = { 0 };
    irq_now = 5000000000ull;
    /* thousands of short jobs a second, two of three messages find nothing to do: busy, never stuck, every one reaches RM */
    CHECK(irq_run(&g, 1, 30000, 3, 100000) == 30000 && !g.paused && rm_calls == 30000 && g.busy_said);
    /* the same on a line, which stays asserted while nobody clears it: stuck */
    memset(&g, 0, sizeof(g));
    CHECK(irq_run(&g, 0, 6000, 3, 100000) < 6000 && g.paused);
    memset(&g, 0, sizeof(g));
    CHECK(irq_run(&g, 0, 6000, 0, 600000) == 6000 && !g.paused);        /* 1667 a second for seconds: never */
    /* messages that nobody claims: stuck. should any still come after disable(), none may reach RM in the pause */
    memset(&g, 0, sizeof(g));
    CHECK(irq_run(&g, 1, 6000, 0, 100000) == 2000 && g.paused && g.pause_ms == 1000);
    CHECK(irq_run(&g, 1, 6000, 0, 100000) == 6000 && rm_calls == 0);
    /* it comes back, by itself, once; stuck again soon: twice as long, 64 s at most; after a quiet minute from the start */
    CHECK(nvc_irq_resume(&g, irq_now) && !nvc_irq_resume(&g, irq_now) && !g.paused);
    CHECK(irq_run(&g, 1, 100, 1, 100000) == 100 && rm_calls == 100);
    for (int i = 0; i < 8; i++) { CHECK(irq_run(&g, 1, 9000, 0, 100000) < 9000); CHECK(nvc_irq_resume(&g, irq_now)); }
    CHECK(g.pause_ms == 64000);
    irq_now += 60000000000ull;
    CHECK(irq_run(&g, 1, 9000, 0, 100000) < 9000 && g.pause_ms == 1000);
}

int main(void)
{
    const nvc_regs *t = nvc_regs_for(NVC_FAMILY_TURING), *b = nvc_regs_for(NVC_FAMILY_GB20X);

    /* Turing: the registers of the booted build (gpu.c, check.c, panic path before families) */
    CHECK(t && t->bar1_block == 0xB80F40 && t->bar1_block2 == 0x1704 && t->bar1_high == 0);
    CHECK(t->bar2_block == 0xB80F48 && t->bar2_block2 == 0x1714 && t->bind_status == 0xB80F50);
    CHECK(t->mode_mask == 0xb0000000u && t->virt_bit == 0x80000000u && t->phys_keep == 0);
    CHECK(t->bar0_window == 0x1700 && t->window_base == 0xffffff && t->window_clear == 0x03ffffff && t->mmu_ver == 2);
    CHECK(nvc_block_addr(t, 0x80012345u, 0) == 0x12345000ULL && nvc_block_target(t, 0xa0000000u) == 2);
    CHECK((0x80012345u & t->phys_keep) == 0);
    /* its channels, which have never run: RM's doorbell (gpuGetRegBaseOffset_TU102), not NV_USERMODE's 0x810090 */
    CHECK(t->doorbell == 0xBB0090 && t->chan_class == 0xc46f && t->sem64 && t->gp_get && t->snoop && t->ce_partner);
    {   /* Ampere: Turing's registers, their own channel class (clc56f.h) */
        const nvc_regs *g = nvc_regs_for(NVC_FAMILY_GA10X_AD10X);
        CHECK(g && g != t && g->bar1_block == t->bar1_block && g->bar0_window == t->bar0_window && g->mmu_ver == 2 &&
              g->bar2_block == t->bar2_block && g->bind_status == t->bind_status && g->mode_mask == t->mode_mask &&
              g->doorbell == 0xBB0090 && g->chan_class == 0xc56f && g->sem64 && g->gp_get);
        /* Ada: every register and rule of Ampere's, but no job is interrupted in the middle before a card has shown that it can be */
        const nvc_regs *a = nvc_regs_for(NVC_FAMILY_AD10X);
        nvc_regs same;
        CHECK(a && a != g && g->interrupt && !a->interrupt && !t->interrupt && !nvc_regs_for(NVC_FAMILY_GB20X)->interrupt);
        if (a) { same = *a; same.name = g->name; same.interrupt = g->interrupt; CHECK(!memcmp(&same, g, sizeof(same))); }
        CHECK(!strcmp(nvc_family_name(NVC_FAMILY_AD10X), "Ada") && !strcmp(nvc_family_name(NVC_FAMILY_GA10X_AD10X), "Ampere"));
        CHECK(nvc_desktop_by_default(NVC_FAMILY_AD10X));     /* once it is let in: the one start it gets is to show the desktop */
    }

    /* GB20x: gh100/dev_vm.h FUNC_BAR1_BLOCK_LOW_ADDR 0xF60 (+0xB80000), HIGH 0xF64, BAR2 0xF70/0xF74, mode 9:9,
     * target 11:10; XAL 0x10F000 + BAR0_WINDOW 0xD40, base 22:0 */
    CHECK(b && b->bar1_block == 0xB80F60 && b->bar1_high == 0xB80F64 && b->bar1_block2 == 0);
    CHECK(b->bar2_block == 0xB80F70 && b->bar2_high == 0xB80F74 && b->bind_status == 0xB80F60);
    CHECK(b->virt_bit == 1u << 9 && b->mode_mask == 0xe00u && b->bar0_window == 0x10FD40 && b->window_base == 0x7fffff);
    CHECK(b->mmu_ver == 3);
    /* the doorbell is NV_VIRTUAL_FUNCTION_DOORBELL 0x30090 in the physical function's copy of the registers at 0xB80000 */
    CHECK(b->doorbell == 0xBB0090 && b->chan_class == 0xca6f && !b->sem64 && !b->gp_get && b->snoop && b->ce_partner);
    /* physical mode as kbusTeardownMailbox_GH100 makes it: mode and target cleared, pointer kept */
    CHECK((0x12345e03u & b->phys_keep) == 0x12345003u);
    CHECK(nvc_block_addr(b, 0x00abc200u, 0x1u) == 0x100abc000ULL && nvc_block_target(b, 0x00000c00u) == 3);

    /* PMC_BOOT_42: architecture 29:24, implementation 23:20 */
    CHECK(nvc_family_of_boot42(0x16700000u) == NVC_FAMILY_TURING);     /* TU117 */
    CHECK(nvc_family_of_boot42(0x1b600000u) == NVC_FAMILY_GB20X);      /* GB206: RTX 5060 Ti */
    CHECK(nvc_family_of_boot42(0x1b300000u) == NVC_FAMILY_GB20X);      /* GB203 */
    CHECK(nvc_family_of_boot42(0x1bb00000u) == NVC_FAMILY_NONE);       /* GB20B: GB20Y family */
    CHECK(nvc_family_of_boot42(0x1a000000u) == NVC_FAMILY_NONE);       /* GB100 */
    CHECK(nvc_family_of_boot42(0x18000000u) == NVC_FAMILY_NONE);       /* GH100 */
    CHECK(nvc_family_of_boot42(0x17000000u) == NVC_FAMILY_NONE);       /* GA100 */
    CHECK(nvc_family_of_boot42(0x17200000u) == NVC_FAMILY_GA10X_AD10X);
    for (NvU32 i = 0; i < 16; i++)      /* AD102, 103, 104, 106, 107 (nv_arch.h); every other implementation is unknown */
        CHECK(nvc_family_of_boot42(0x19000000u | i << 20) == (i == 2 || i == 3 || i == 4 || i == 6 || i == 7 ? NVC_FAMILY_AD10X : NVC_FAMILY_NONE));

    irq_checks();

    /* the probe's decision */
    reads = 0;
    CHECK(family(0x2188, 0, 0) == NVC_FAMILY_TURING && reads == 0);     /* GTX 1650: no register read, as before */
    CHECK(family(0x2d04, 0x1b6000a1u, 0) == NVC_FAMILY_GB20X);         /* RTX 5060 Ti */
    CHECK(family(0x2f04, 0x1b5000a1u, 0) == NVC_FAMILY_GB20X);         /* RTX 5070 */
    CHECK(family(0x2f04, 0xffffffffu, 0) == -1);
    CHECK(family(0x2c34, 0x1b3000a1u, 0) == NVC_FAMILY_GB20X);         /* RTX PRO 4000 Blackwell */
    CHECK(family(0x2c34, 0xffffffffu, 0) == -1);                      /* BAR0 does not answer */
    CHECK(family(0x2484, 0x174000a1u, 0) == NVC_FAMILY_GA10X_AD10X);  /* RTX 3070 (GA104): has run */
    CHECK(family(0x2560, 0x176000a1u, 1) == NVC_FAMILY_GA10X_AD10X);  /* GA106: only with nvc_untested=1 (refused without it, below) */
    CHECK(family(0x25a0, 0x177000a1u, 0) == NVC_FAMILY_GA10X_AD10X);  /* RTX 3050 Ti Laptop (GA107): has run */
    CHECK(family(0x2560, 0x176000a1u, 0) == -1 && family(0x2204, 0x172000a1u, 0) == -1);  /* GA106, GA102: not yet */
    CHECK(family(0x28a0, 0x197000a1u, 0) == -1);                      /* AD107: Ada, not yet */
    {
        /* Ada: a desktop card and a laptop's of each chip. Refused as they are, taken with nvc_untested=1, whatever a card that is gone,
         * asleep or not yet awake answers instead: refused with the argument, too, and looked at once each time */
        static const struct { uint16_t device; NvU32 boot42; } ada[] = {
            { 0x2684, 0x192000a1u }, { 0x2704, 0x193000a1u }, { 0x2786, 0x194000a1u }, { 0x2803, 0x196000a1u }, { 0x2882, 0x197000a1u },
            { 0x2717, 0x192000a1u }, { 0x27e0, 0x193000a1u }, { 0x2820, 0x194000a1u }, { 0x2860, 0x196000a1u }, { 0x28e1, 0x197000a1u } };
        static const NvU32 none[] = { 0xffffffffu, 0, 0xbadf1100u, 0xbadf5040u, 0x195000a1u };
        for (unsigned i = 0; i < sizeof(ada) / sizeof(ada[0]); i++) {
            CHECK(family(ada[i].device, ada[i].boot42, 0) == -1);
            CHECK(family(ada[i].device, ada[i].boot42, 1) == NVC_FAMILY_AD10X);
            for (unsigned k = 0; k < sizeof(none) / sizeof(none[0]); k++) {
                reads = 0;
                CHECK(family(ada[i].device, none[k], 1) == -1 && reads == 1);
            }
            CHECK(family(ada[i].device, ada[i].boot42, 1) == NVC_FAMILY_AD10X);     /* it answers at the next look */
        }
        CHECK(family(0x2684, 0x172000a1u, 1) == NVC_FAMILY_GA10X_AD10X);    /* the chip's own word counts, not the id */
    }
    CHECK(family(0x1c03, 0, 1) == -1);                                /* Pascal */
    CHECK(family(0x3000, 0x1b6000a1u, 1) == -1);                      /* outside the ranges looked at */

    /* nvc_mock: off by default, so every hook (gpu.c, kms.c: "if (nvc_mock())") is skipped and nothing changes */
    arg_mock = 0;
    CHECK(nvc_mock() == 0);
    arg_mock = 1;
    CHECK(nvc_mock() == 1);
    arg_mock = 0;
    {
        NvU64 o[72];
        unsigned n = nvc_mock_offsets(256ULL << 20, 0, o, 72), i;
        /* 0x10000, 1 MiB .. 128 MiB, 256 MiB - 64 KiB */
        CHECK(n == 10 && o[0] == 0x10000 && o[1] == 1ULL << 20 && o[8] == 128ULL << 20 && o[9] == (256ULL << 20) - 0x10000);
        n = nvc_mock_offsets(16ULL << 30, 0x123450000ULL, o, 72);
        CHECK(n == 17 && o[n - 1] == (16ULL << 30) - 0x10000);
        for (i = 1; i < n; i++) CHECK(o[i] > o[i - 1]);
        CHECK(nvc_mock_offsets(256ULL << 20, 1ULL << 20, o, 72) == 10);           /* a repeat is not tested twice */
        CHECK(nvc_mock_offsets(256ULL << 20, 300ULL << 20, o, 72) == 10);         /* beyond the BAR: dropped */
    }
    CHECK(!names("nvc_mock_fail", "start"));
    args_str[0][0] = "nvc_mock_fail"; args_str[0][1] = "surface";
    CHECK(names("nvc_mock_fail", "surface") && !names("nvc_mock_fail", "surf") && !names("nvc_mock_fail", "surfaces"));
    CHECK(!nvc_mock_injected("surface"));                                      /* nvc_mock off: never */
    arg_mock = 1;
    CHECK(nvc_mock_injected("surface") && !nvc_mock_injected("bar1test"));
    arg_mock = 0;
    args_str[0][0] = NULL;

    /* AnathemaGPU.h: field for field nouveau_drm.h's (and anvgpu's sync structures), so NVK's backend copies them */
    CHECK(sizeof(struct agpu_bo_info) == 40 && offsetof(struct agpu_bo_info, map_handle) == 24);
    CHECK(sizeof(struct agpu_bo_new) == 48 && offsetof(struct agpu_bo_new, align) == 44);
    CHECK(sizeof(struct agpu_vm_init) == 16);
    CHECK(sizeof(struct agpu_vm_bind_op) == 40 && offsetof(struct agpu_vm_bind_op, addr) == 16);
    CHECK(sizeof(struct agpu_vm_bind) == 40 && offsetof(struct agpu_vm_bind, op_ptr) == 32);
    CHECK(sizeof(struct agpu_sync) == 16 && offsetof(struct agpu_sync, timeline_value) == 8);
    CHECK(sizeof(struct agpu_exec_push) == 16 && sizeof(struct agpu_exec) == 40 && offsetof(struct agpu_exec, push_ptr) == 32);
    CHECK(sizeof(struct agpu_channel_alloc) == 88 && offsetof(struct agpu_channel_alloc, nr_subchan) == 84);
    CHECK(sizeof(struct agpu_zcull_info) == 48);
    CHECK(sizeof(struct agpu_sync_point) == 16 && sizeof(struct agpu_sync_wait) == 16);
    CHECK(sizeof(struct agpu_sync_transfer) == 32 && sizeof(struct agpu_token) == 16);
    CHECK(AGPU_VM_INIT == 0x10 && AGPU_VM_BIND == 0x11 && AGPU_EXEC == 0x12 && AGPU_BO_NEW == 0x40);   /* nouveau's numbers */
    CHECK(AGPU_SYNC_CREATE == 10 && AGPU_SYNC_WAIT == 15);                                             /* anvgpu's */
    CHECK(AGPU_ABI_VERSION == 0x10005 && AGPU_TWIN_BUSY == 3 && AGPU_TWIN_IDLE == 4 && AGPU_METAL_OFF == 0x4c && AGPU_SURFACE_TWIN == 0x4b && sizeof(struct agpu_surface_twin) == 32 && AGPU_FEATURE_VRAM_MAP == 1ull << 19 && AGPU_SURFACE_WRITE_FENCE == 0x4a && AGPU_FEATURE_SURFACE_WRITE_FENCE == 1ull << 18);
    CHECK(sizeof(struct agpu_surface_write_fence) == 24 && offsetof(struct agpu_surface_write_fence, sync) == 8);

    {   /* the page table lookup */
        const NvU64 pdb = 0x3ed365000;
        NvU64 fb = 0;
        CHECK(nvc_lookup3(pt_rd, pdb, 0x10, &fb) && fb == 0x10);                    /* the console: 4K pages */
        CHECK(nvc_lookup3(pt_rd, pdb, 0x1ffc, &fb) && fb == 0x1ffc);
        CHECK(!nvc_lookup3(pt_rd, pdb, 0x2000, &fb));                               /* not mapped */
        CHECK(nvc_lookup3(pt_rd, pdb, 0x6c1234, &fb) && fb == 0x3e25e1234);         /* RM's USERD: 64K pages */
        CHECK(nvc_lookup3(pt_rd, pdb, 0x6d0100, &fb) && fb == 0x640100);            /* the BAR1 test's memory */
        CHECK(nvc_lookup3(pt_rd, pdb, 0x812345, &fb) && fb == 0x812345);            /* a 2M page */
        CHECK(!nvc_lookup3(pt_rd, pdb, 0xa00000, &fb));                             /* a page in system memory */
        CHECK(!nvc_lookup3(pt_rd, pdb, 1ULL << 40, &fb));
    }
    if (fails) { fprintf(stderr, "hostcheck: %d failed\n", fails); return 1; }
    printf("hostcheck: family and register tables, nvc_mock hook, page table lookup, GPU interface layouts ok\n");
    return 0;
}
