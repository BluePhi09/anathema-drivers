/*
 * regs.h: the registers the driver touches itself, per card family (family.c). Plain C with NVIDIA's integer types
 * only, so that the host check (tools/hostcheck.c) builds it without NVIDIA's headers.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_REGS_H
#define NVCLEAN_REGS_H

/* family.c: the registers the driver touches itself, per family (offsets into BAR0) */
typedef struct nvc_regs {
    const char *name;
    NvU32 bar1_block;           /* the register RM binds BAR1 through (Turing VF BAR1_BLOCK, GB20x VF FUNC ..._LOW_ADDR) */
    NvU32 bar1_block2;          /* a second copy that is put back as well (Turing NV_PBUS_BAR1_BLOCK); 0: none */
    NvU32 bar1_high;            /* the high half of the block pointer (GB20x); 0: none */
    NvU32 bar2_block, bar2_block2, bar2_high;
    NvU32 bind_status;          /* BAR1 bind pending (bit 0) and outstanding (bit 1) */
    NvU32 mode_mask;            /* bits of a bind register that are 0 in physical mode with video memory as target */
    NvU32 virt_bit;             /* the mode bit: set in virtual mode */
    NvU32 phys_keep;            /* physical mode = value & phys_keep (Turing writes 0) */
    NvU32 bar0_window;          /* PRAMIN's window register */
    NvU32 window_base;          /* its base field (64 KiB units, from bit 0) */
    NvU32 window_clear;         /* bits cleared before the base is put in (Turing: base and target) */
    int mmu_ver;                /* page table format: 2 (Turing) or 3 (Hopper and later) */
    /* the GPU user client's channels (accel.c) */
    NvU32 doorbell;             /* usermode NOTIFY_CHANNEL_PENDING: BAR0 offset the work-submit token is written to */
    NvU32 chan_class;           /* GPFIFO channel class; 0: user channels not supported on this family yet */
    int sem64;                  /* host SEM_EXECUTE PAYLOAD_SIZE_64BIT published for that class */
    int gp_get;                 /* the GPU writes GP_GET back to USERD; 0: how far it read follows from completions */
    int snoop;                  /* GPU mappings of system memory ask for CPU cache snooping (NVOS46 CACHE_SNOOP) */
    int ce_partner;             /* the copy engine object names GR0's partner engine as RM lists it */
    int interrupt;              /* jobs are interrupted in the middle (accel.c): only where a card has shown it, not by channel class */
} nvc_regs;
extern const nvc_regs *nvc_r;       /* the card's; set by nvc_gpu_start */
const nvc_regs *nvc_regs_for(int family);
NvU64 nvc_block_addr(const nvc_regs *r, NvU32 low, NvU32 high);
NvU32 nvc_block_target(const nvc_regs *r, NvU32 low);
int nvc_family_of_boot42(NvU32 boot42);
int nvc_desktop_by_default(int family);   /* the desktop is drawn on the card without being asked to (nvc_accel) */
int nvc_ampere_ran(NvU32 boot42);    /* an Ampere chip this driver has run on; the others need nvc_untested=1, and so does all of Ada */
/* Where a virtual address lands in video memory by page table format 3, read through rd (check.c walks and reports the
 * same tables): 1 and *fb, or 0 when it is not mapped to video memory. */
int nvc_lookup3(NvU64 (*rd)(NvU64 fb), NvU64 pdb, NvU64 va, NvU64 *fb);

#endif
