/*
 * regs_rm.c: NVIDIA's functions for register access and for "the card has fallen off the bus", with src/nvos/card.c in between. Theirs are compiled as they are, under
 * the names nvc_rm_* (build/nvrm.mk).
 *
 * SPDX-License-Identifier: MIT
 */
#include <core/core.h>
#include <gpu/gpu.h>
#include <os/os.h>
#include <nv.h>
#include <nv-priv.h>
#include "card_rm.h"

void nvc_rm_osDevWriteReg008(OBJGPU *, DEVICE_MAPPING *, NvU32, NvV8);
void nvc_rm_osDevWriteReg016(OBJGPU *, DEVICE_MAPPING *, NvU32, NvV16);
void nvc_rm_osDevWriteReg032(OBJGPU *, DEVICE_MAPPING *, NvU32, NvV32);
NvU8 nvc_rm_osDevReadReg008(OBJGPU *, DEVICE_MAPPING *, NvU32);
NvU16 nvc_rm_osDevReadReg016(OBJGPU *, DEVICE_MAPPING *, NvU32);
NvU32 nvc_rm_osDevReadReg032(OBJGPU *, DEVICE_MAPPING *, NvU32);
NV_STATUS nvc_rm_osHandleGpuLost(OBJGPU *, NvBool);

/* An address outside the registers is theirs to complain about. */
#define IN(m, at) ((at) < (m)->gpuNvLength)
#define AT(m, at) ((volatile NvU8 *)(m)->gpuNvAddr + (at))

NvU8 osDevReadReg008(OBJGPU *g, DEVICE_MAPPING *m, NvU32 at) { return IN(m, at) ? (NvU8)nvc_card_read(AT(m, at), 1, at) : nvc_rm_osDevReadReg008(g, m, at); }
NvU16 osDevReadReg016(OBJGPU *g, DEVICE_MAPPING *m, NvU32 at) { return IN(m, at) ? (NvU16)nvc_card_read(AT(m, at), 2, at) : nvc_rm_osDevReadReg016(g, m, at); }
NvU32 osDevReadReg032(OBJGPU *g, DEVICE_MAPPING *m, NvU32 at) { return IN(m, at) ? nvc_card_read(AT(m, at), 4, at) : nvc_rm_osDevReadReg032(g, m, at); }
void osDevWriteReg008(OBJGPU *g, DEVICE_MAPPING *m, NvU32 at, NvV8 v) { if (nvc_card_here()) nvc_rm_osDevWriteReg008(g, m, at, v); }
void osDevWriteReg016(OBJGPU *g, DEVICE_MAPPING *m, NvU32 at, NvV16 v) { if (nvc_card_here()) nvc_rm_osDevWriteReg016(g, m, at, v); }
void osDevWriteReg032(OBJGPU *g, DEVICE_MAPPING *m, NvU32 at, NvV32 v) { if (nvc_card_here()) nvc_rm_osDevWriteReg032(g, m, at, v); }

/* NVIDIA's function looks at PMC_BOOT_0 itself, once. When the card was given up here, it has to see all ones even if the card is there again:
 * writes were left out meanwhile. RM reads PMC_BOOT_* only through this mapping (osinit.c, osapi.c), and only this one time it is another page. */
NV_STATUS osHandleGpuLost(OBJGPU *pGpu, NvBool bEmitXid)
{
    static NvU32 none[1024];
    static volatile NvU32 done;
    nv_state_t *nv = NV_GET_NV_STATE(pGpu);
    NvU32 *regs = nv->regs->map_u, i;
    NV_STATUS st;
    if (!nvc_card_id()) return nvc_rm_osHandleGpuLost(pGpu, bEmitXid);
    if (nvc_card_ask() == nvc_card_id()) return NV_OK;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL)) return NV_OK;
    for (i = 0; i < 1024; i++) none[i] = ~0u;
    nv->regs->map_u = none;
    st = nvc_rm_osHandleGpuLost(pGpu, bEmitXid);
    nv->regs->map_u = regs;
    return st;
}
