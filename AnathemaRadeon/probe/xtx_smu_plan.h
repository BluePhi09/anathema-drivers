// SPDX-License-Identifier: MIT
#ifndef RP_XTX_SMU_PLAN_H
#define RP_XTX_SMU_PLAN_H
#include "xtx_firmware.h"

// Offline byte comparison for the first SMU upload after LOAD_TOC on Navi 31.
// No MMIO, allocation, firmware authentication or submission. The MC addresses
// name separate reservations in the same VRAM window, never PCI BAR addresses.
// Layout reference: tinygrad a65049c3d2c8bb025b05ab706630c6c42f49cc06
// tinygrad/runtime/autogen/am/am.py, struct_psp_gfx_cmd_resp and struct_psp_gfx_rb_frame.
struct rp_xtx_smu_plan {
    uint8_t cmd[1024], frame[64];
};

static inline void rp_xtx_put32(uint8_t *p, uint32_t v)
{
    for (unsigned i=0; i<4; ++i) p[i]=(uint8_t)(v >> (8*i));
}

static inline void rp_xtx_put64(uint8_t *p, uint64_t v)
{
    rp_xtx_put32(p,(uint32_t)v);
    rp_xtx_put32(p+4,(uint32_t)(v>>32));
}

// Only model the observed page-backed command and fence, 1 MiB staging
// allocation and 64 KiB ring. Preserve output on rejection. Caller owns
// storage and must not alias the input file with the output.
static inline int rp_xtx_plan_smu(const uint8_t *file, size_t n, uint64_t base,
    uint64_t bytes, uint64_t image, uint64_t command, uint64_t fence,
    uint64_t ring, uint32_t wptr_dw, struct rp_xtx_smu_plan *out)
{
    struct rp_xtx_layout l;
    if (!out || !base || bytes > UINT64_MAX-base || wptr_dw!=16 ||
        rp_xtx_layout_read(RP_XTX_SMU,file,n,&l) || l.length!=261632 ||
        (l.version!=0x4e8500 && l.version!=0x4e8700)) return -1;
    const uint64_t addr[]={image,command,fence,ring};
    const uint32_t size[]={1u<<20,4096,4096,65536};
    for (unsigned i=0; i<4; ++i) {
        if ((addr[i] & (i ? 4095u : 1048575u)) || addr[i]<base ||
            bytes<size[i] || addr[i]-base>bytes-size[i]) return -1;
        for (unsigned j=0; j<i; ++j)
            if (addr[i]<addr[j]+size[j] && addr[j]<addr[i]+size[i]) return -1;
    }
    for (size_t i=0; i<sizeof(out->cmd); ++i) out->cmd[i]=0;
    for (size_t i=0; i<sizeof(out->frame); ++i) out->frame[i]=0;
    rp_xtx_put32(out->cmd+8,6); // LOAD_IP_FW
    rp_xtx_put64(out->cmd+28,image);
    rp_xtx_put32(out->cmd+36,l.length);
    rp_xtx_put32(out->cmd+40,0x12); // GFX_FW_TYPE_SMU
    rp_xtx_put64(out->frame,command);
    rp_xtx_put64(out->frame+12,fence);
    rp_xtx_put32(out->frame+20,wptr_dw+1);
    return 0;
}
#endif
