/* SPDX-License-Identifier: MIT */
/* The display guard's registers: Krackan and Strix Point. */
#include "amdgpu.h"
#include "dcn/dcn_3_5_0_offset.h"
#include "dcn/dcn_3_5_0_sh_mask.h"
#include "mmhub/mmhub_3_3_0_offset.h"
#include "xkpi_chip.h"

#define R(x) R_(x)
#define R_(x) reg##x
#include "xkpi_regs_dcn.h"
_Static_assert(regMMMC_VM_FB_LOCATION_BASE_BASE_IDX == 1 && regMMMC_VM_SYSTEM_APERTURE_HIGH_ADDR_BASE_IDX == 1, "register segments");

const struct xkpi_guard_regs xkpi_regs_dcn35 = {
	.name = "DCN 3.5.0",
	.pipe = { PIPE(0), PIPE(1), PIPE(2), PIPE(3) },
	.mmhub_seg = 1,
	.mmhub = { regMMMC_VM_FB_LOCATION_BASE, regMMMC_VM_FB_LOCATION_TOP, regMMMC_VM_FB_OFFSET, regMMMC_VM_AGP_BASE, regMMMC_VM_AGP_BOT,
	    regMMMC_VM_AGP_TOP, regMMMC_VM_SYSTEM_APERTURE_LOW_ADDR, regMMMC_VM_SYSTEM_APERTURE_HIGH_ADDR },
};
