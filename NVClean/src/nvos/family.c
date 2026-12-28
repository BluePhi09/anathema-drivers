/*
 * family.c: which card this is, and the registers the driver touches itself for each family.
 *
 * Everything else about the card is NVIDIA's resource manager's business. The driver reads and writes a few registers
 * directly: to put BAR1 back in physical mode when a start fails or times out or the kernel panics (the boot screen is
 * drawn through BAR1), and to read video memory and the MMU's state through BAR0's PRAMIN window for the record. Those
 * registers moved between Turing and Blackwell. The values here come from NVIDIA's open headers and code, 620.70.06:
 *
 *   Turing (and Ampere, Ada)            published/turing/tu102/dev_vm.h, dev_bus.h; kern_bus_tu102.c, kern_bus_gm107.c
 *     BAR1 bind   VF 0xB80F40 NV_VIRTUAL_FUNCTION_PRIV_BAR1_BLOCK (mode 31, target 29:28, ptr 27:0 in 4K units),
 *                 and 0x1704 NV_PBUS_BAR1_BLOCK with the same layout
 *     BAR2 bind   VF 0xB80F48, PBUS 0x1714
 *     bind status VF 0xB80F50 NV_VIRTUAL_FUNCTION_PRIV_BIND_STATUS (BAR1 pending 0, outstanding 1)
 *     BAR0 window 0x1700 NV_PBUS_BAR0_WINDOW (base 23:0 in 64K units, target 25:24)
 *     MMU         page table format 2 (kgmmuFmtInitPte_GP10X)
 *   Blackwell GB20x                     published/hopper/gh100/dev_vm.h, blackwell/gb100/dev_nv_xal_ep_zb.h,
 *                                       hopper/gh100/hwproject.h; kern_bus_gh100.c, kern_bus_gb100.c, kern_gmmu_fmt_gh10x.c
 *     BAR1 bind   VF 0xB80F60 NV_VIRTUAL_FUNCTION_PRIV_FUNC_BAR1_BLOCK_LOW_ADDR (pending 0, outstanding 1, mode 9,
 *                 target 11:10, ptr 31:12) and 0xB80F64 ..._HIGH_ADDR (ptr 63:32; its write starts a bind). No PBUS copy.
 *     BAR2 bind   VF 0xB80F70 / 0xB80F74
 *     bind status the LOW register itself, bits 0 and 1
 *     BAR0 window XAL 0x10F000 (NV_XAL_BASE_ADDRESS) + 0xD40 NV_XAL_EP_ZB_BAR0_WINDOW (base 22:0 in 64K units,
 *                 video memory only)
 *     MMU         page table format 3 (six levels, addresses in bits 51:12)
 *   Both: PRAMIN at 0x700000, the MMU fault registers at VF 0xB83080..0xB83094 (kern_gmmu_tu102.c, used for every
 *   dGPU: gpuGetVirtRegPhysOffset_TU102 puts the VF registers at 0xB80000), and the instance block's page directory
 *   base at RAMIN word 128.
 *
 * Turing is told by its device ID, as before this file existed; any other card by NV_PMC_BOOT_42 (0xA00:
 * architecture 29:24, implementation 23:20, published/nv_ref.h and nv_arch.h).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVC_HOSTCHECK
#include "nvos.h"
#endif

static const nvc_regs turing = {
    .name = "Turing",
    .bar1_block = 0xB80F40, .bar1_block2 = 0x1704, .bar1_high = 0,
    .bar2_block = 0xB80F48, .bar2_block2 = 0x1714, .bar2_high = 0,
    .bind_status = 0xB80F50,
    .mode_mask = 0xb0000000u, .virt_bit = 0x80000000u, .phys_keep = 0,
    .bar0_window = 0x1700, .window_base = 0x00ffffffu, .window_clear = 0x03ffffffu,
    .mmu_ver = 2,
    /* Has run on a TU116 (HANDOFF.md). The doorbell is where RM rings it from Turing on, in the virtual
     * function's registers and not NV_USERMODE's 0x810090 (gpuGetRegBaseOffset_TU102); it, snoop and ce_partner follow the
     * rules that a Blackwell card has confirmed. TURING_CHANNEL_GPFIFO_A, clc46f.h: SEM_EXECUTE PAYLOAD_SIZE_64BIT, GP_GET */
    .doorbell = 0xB80000 + 0x30090, .chan_class = 0xc46f, .sem64 = 1, .gp_get = 1, .snoop = 1, .ce_partner = 1,
};

/* Ampere: Turing's registers and page tables (RM picks the same functions for both: kbusBar1InstBlkBind_TU102,
 * kbusSetBAR0WindowVidOffset_GM107), but their own channel class, AMPERE_CHANNEL_GPFIFO_A. clc56f.h publishes the same
 * USERD (GP_GET at 0x88) and SEM_EXECUTE (64-bit payload) as Turing's clc46f.h. */
static const nvc_regs ga10x = {
    .name = "Ampere",
    .bar1_block = 0xB80F40, .bar1_block2 = 0x1704, .bar1_high = 0,
    .bar2_block = 0xB80F48, .bar2_block2 = 0x1714, .bar2_high = 0,
    .bind_status = 0xB80F50,
    .mode_mask = 0xb0000000u, .virt_bit = 0x80000000u, .phys_keep = 0,
    .bar0_window = 0x1700, .window_base = 0x00ffffffu, .window_clear = 0x03ffffffu,
    .mmu_ver = 2,
    .doorbell = 0xB80000 + 0x30090, .chan_class = 0xc56f, .sem64 = 1, .gp_get = 1, .snoop = 1, .ce_partner = 1, .interrupt = 1,
};

/* Ada: what the driver touches itself is Ampere's, by RM's own choice of functions for AD102..AD107 (g_kern_bus_nvoc.c,
 * g_gpu_nvoc.c) and by its class list (g_gpu_class_list.c: AMPERE_CHANNEL_GPFIFO_A for AD102 too). What differs is inside
 * RM: the start programs (Booter, GspRmBoot ..._AD102, the memory scrubber on SEC2) and the 3D, compute, display and video
 * classes. Only read, never run on a card. */
static const nvc_regs ad10x = {
    .name = "Ada",
    .bar1_block = 0xB80F40, .bar1_block2 = 0x1704, .bar1_high = 0,
    .bar2_block = 0xB80F48, .bar2_block2 = 0x1714, .bar2_high = 0,
    .bind_status = 0xB80F50,
    .mode_mask = 0xb0000000u, .virt_bit = 0x80000000u, .phys_keep = 0,
    .bar0_window = 0x1700, .window_base = 0x00ffffffu, .window_clear = 0x03ffffffu,
    .mmu_ver = 2,
    .doorbell = 0xB80000 + 0x30090, .chan_class = 0xc56f, .sem64 = 1, .gp_get = 1, .snoop = 1, .ce_partner = 1,
};

static const nvc_regs gb20x = {
    .name = "Blackwell GB20x",
    .bar1_block = 0xB80F60, .bar1_block2 = 0, .bar1_high = 0xB80F64,
    .bar2_block = 0xB80F70, .bar2_block2 = 0, .bar2_high = 0xB80F74,
    .bind_status = 0xB80F60,
    /* kbusTeardownMailbox_GH100: mode physical and target video memory; the pointer and the read-only bits stay */
    .mode_mask = 0x00000e00u, .virt_bit = 0x00000200u, .phys_keep = ~0x00000e00u,
    .bar0_window = 0x10FD40, .window_base = 0x007fffffu, .window_clear = 0x007fffffu,
    .mmu_ver = 3,
    /* NV_VIRTUAL_FUNCTION_DOORBELL 0x30090 (gb202/dev_vm.h) counts from the virtual function's registers, which the
     * physical function has at BAR0 0xB80000 (NV_VIRTUAL_FUNCTION_FULL_PHYS_OFFSET, GPU_GET_VREG_OFFSET): RM rings
     * 0xBB0090 (gpuGetRegBaseOffset_GB100 + NVC361_NOTIFY_CHANNEL_PENDING). At bare 0x30090 the first EXEC on a card
     * never started. BLACKWELL_CHANNEL_GPFIFO_B (clca6f.h) publishes only the 32-bit semaphore payload (completion
     * values are released as 32 bits and widened by the kernel), and only GP_PUT in USERD. */
    .doorbell = 0xB80000 + 0x30090, .chan_class = 0xca6f, .sem64 = 0, .gp_get = 0, .snoop = 1, .ce_partner = 1,
};

const nvc_regs *nvc_regs_for(int family)
{
    switch (family) {
    case NVC_FAMILY_GB20X: return &gb20x;
    case NVC_FAMILY_TURING: return &turing;
    case NVC_FAMILY_GA10X_AD10X: return &ga10x;
    case NVC_FAMILY_AD10X: return &ad10x;
    default: return NULL;
    }
}

const nvc_regs *nvc_r = &turing;

const char *nvc_family_name(int family)
{
    switch (family) {
    case NVC_FAMILY_TURING: return "Turing";
    case NVC_FAMILY_GB20X: return "Blackwell GB20x";
    case NVC_FAMILY_GA10X_AD10X: return "Ampere";
    case NVC_FAMILY_AD10X: return "Ada";
    default: return "unknown";
    }
}

/* the instance block a BAR1/BAR2 bind register points at (video memory address), as RM writes it */
NvU64 nvc_block_addr(const nvc_regs *r, NvU32 low, NvU32 high)
{
    if (r->mmu_ver == 3) return ((NvU64)high << 32) | (low & 0xfffff000u);
    return (NvU64)(low & 0x0fffffffu) << 12;
}

NvU32 nvc_block_target(const nvc_regs *r, NvU32 low)
{
    return r->mmu_ver == 3 ? (low >> 10) & 3 : (low >> 28) & 3;
}

/* What NV_PMC_BOOT_42 says. Pure, so the host check (tools/hostcheck.c) runs it too. */
int nvc_family_of_boot42(NvU32 boot42)
{
    NvU32 arch = (boot42 >> 24) & 0x3f, impl = (boot42 >> 20) & 0xf;
    switch (arch) {
    case 0x16: return NVC_FAMILY_TURING;
    case 0x17: return impl == 0 ? NVC_FAMILY_NONE : NVC_FAMILY_GA10X_AD10X;    /* GA100 has no display */
    case 0x19: return impl >= 0x2 && impl <= 0x7 && impl != 0x5 ? NVC_FAMILY_AD10X : NVC_FAMILY_NONE;   /* AD102, 103, 104, 106, 107 */
    case 0x1b: return impl >= 0x2 && impl <= 0x7 ? NVC_FAMILY_GB20X : NVC_FAMILY_NONE;   /* GB20B/C: GB20Y family */
    default: return NVC_FAMILY_NONE;
    }
}

/* GA104 (RTX 3070, 10de:2484, with its own display) and GA107 (RTX 3050 Ti Laptop, 10de:25a0, no outputs) have run, both in
 * a VM. GA102, GA103 and GA106 use the same code, but nobody has tried them. Of Ada no chip has run. */
int nvc_ampere_ran(NvU32 boot42)
{
    NvU32 chip = (boot42 >> 20) & 0x3ff;
    return chip == 0x174 || chip == 0x177;
}

/* WindowServer has drawn on a GA104 and a GB206 with their own displays. Turing's display path is the same code, but its desktop
 * has only been drawn by the processor so far: there only with nvc_accel=1. The chips of a family this driver takes at all share
 * their classes, and a chip that fails falls back by itself (accelstate.h). */
int nvc_desktop_by_default(int family)
{
    return family == NVC_FAMILY_GA10X_AD10X || family == NVC_FAMILY_AD10X || family == NVC_FAMILY_GB20X;
}

int nvc_gpu_family(nvc_gpu_desc *d)
{
    volatile NvU32 *p;
    NvU32 v;
    int f;

    d->family = NVC_FAMILY_NONE;
    d->boot42 = 0;
    /* Turing (TU102..TU117), as the driver has always told it: no register read before the start */
    if (d->device >= 0x1e00 && d->device <= 0x21ff) { d->family = NVC_FAMILY_TURING; return 1; }
    /* Ampere, Ada and Blackwell desktop cards; anything else is not looked at */
    if (d->device < 0x2200 || d->device > 0x2fff) {
        mk_log("10de:%04x is not a card this driver knows: not taking it", d->device);
        return 0;
    }
    p = mk_map_phys(d->bar[0].phys + 0xa00, 4, MK_CACHE_UNCACHED);
    if (!p) { mk_log("10de:%04x: BAR0 not mapped, family unknown: not taking it", d->device); return 0; }
    v = *p;
    mk_unmap((void *)p);
    d->boot42 = v;
    f = v == 0xffffffffu ? NVC_FAMILY_NONE : nvc_family_of_boot42(v);
    mk_trace_pin("10de:%04x: PMC_BOOT_42 0x%08x, architecture 0x%x implementation 0x%x: %s", d->device, v,
                 (v >> 24) & 0x3f, (v >> 20) & 0xf, f ? nvc_family_name(f) : "not supported");
    if (f == NVC_FAMILY_NONE) {
        mk_log("10de:%04x: PMC_BOOT_42 0x%08x is no family this driver supports: not taking it", d->device, v);
        return 0;
    }
    if (f == NVC_FAMILY_GA10X_AD10X && !nvc_ampere_ran(v) && !mk_boot_arg("nvc_untested", 0)) {
        mk_log("10de:%04x is %s: only GA104 and GA107 have run, this chip has never been tried; boot with nvc_untested=1 to try it",
               d->device, nvc_family_name(f));
        return 0;
    }
    if (f == NVC_FAMILY_AD10X && !mk_boot_arg("nvc_untested", 0)) {
        mk_log("10de:%04x is Ada (RTX 40): this driver has never run on one; boot with nvc_untested=1 to try it", d->device);
        return 0;
    }
    d->family = f;
    return 1;
}

int nvc_lookup3(NvU64 (*rd)(NvU64 fb), NvU64 pdb, NvU64 va, NvU64 *fb)
{
    static const int shift[4] = { 56, 47, 38, 29 };
    const NvU64 addr = 0x000ffffffffff000ULL;
    NvU64 a = pdb, e = 0, big, small;
    int lv, page = 0;
    for (lv = 0; lv < 4 && !page; lv++) {
        e = rd(a + ((va >> shift[lv]) & (lv ? 0x1ff : 1)) * 8);
        if (e & 1) page = shift[lv];                    /* a large page ends the walk */
        else if (((e >> 1) & 3) != 1) return 0;         /* not a table in video memory */
        a = e & addr;
    }
    if (!page) {
        a += ((va >> 21) & 0xff) * 16;
        big = rd(a); small = rd(a + 8);
        e = big;
        if (big & 1) page = 21;
        if (!page && ((big >> 1) & 3) == 1) {
            e = rd((big & 0x000fffffffffff00ULL) + ((va >> 16) & 0x1f) * 8);
            if (e & 1) page = 16;
        }
        if (!page && ((small >> 1) & 3) == 1) {
            e = rd((small & addr) + ((va >> 12) & 0x1ff) * 8);
            if (e & 1) page = 12;
        }
    }
    if (!page || ((e >> 1) & 3) != 0) return 0;         /* a page's aperture 0 is video memory */
    *fb = (e & addr & ~((1ULL << page) - 1)) + (va & ((1ULL << page) - 1));
    return 1;
}
