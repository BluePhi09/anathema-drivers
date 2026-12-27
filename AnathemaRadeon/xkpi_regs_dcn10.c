/* SPDX-License-Identifier: MIT */
/* The display guard's registers: Raven, Raven2, Picasso (Raven2 has three pipes; the fourth reads as off). */
#include "amdgpu.h"
#include "dcn/dcn_1_0_offset.h"
#include "dcn/dcn_1_0_sh_mask.h"
#include "mmhub/mmhub_1_0_offset.h"
#include "xkpi_chip.h"

#define R(x) R_(x)
#define R_(x) mm##x
#include "xkpi_regs_dcn.h"
_Static_assert(mmMC_VM_FB_LOCATION_BASE_BASE_IDX == 0 && mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR_BASE_IDX == 0, "register segments");

const struct xkpi_guard_regs xkpi_regs_dcn10 = {
	.name = "DCN 1.0",
	.pipe = { PIPE(0), PIPE(1), PIPE(2), PIPE(3) },
	.mmhub_seg = 0,
	.mmhub = { mmMC_VM_FB_LOCATION_BASE, mmMC_VM_FB_LOCATION_TOP, mmMC_VM_FB_OFFSET, mmMC_VM_AGP_BASE, mmMC_VM_AGP_BOT,
	    mmMC_VM_AGP_TOP, mmMC_VM_SYSTEM_APERTURE_LOW_ADDR, mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR },
};
