/* SPDX-License-Identifier: MIT */
/* Compile once per candidate revision with AMD's MIT register definitions.
 * This verifies layout independently of the device ID. No live MMIO. */
#include <stdint.h>
#include <assert.h>
#include DCN_OFFSETS
#include DCN_MASKS
#include HUB_OFFSETS
#define R(x) R_(x)
#define R_(x) reg##x
#include "../xkpi_regs_dcn.h"

#define HUB(x) H_(x)
#ifdef HUB23
#define H_(x) mmMMMC_VM_##x
#define SEGMENT 1
#else
#define H_(x) regMMMC_VM_##x
#define SEGMENT 0
#endif
#define VERIFY(x, value) _Static_assert(HUB(x) == value && HUB(x##_BASE_IDX) == SEGMENT, #x)
VERIFY(FB_LOCATION_BASE,0x8ec);
VERIFY(FB_LOCATION_TOP,0x8ed);
VERIFY(FB_OFFSET,0x8d7);
VERIFY(AGP_BASE,0x8f0);
VERIFY(AGP_BOT,0x8ef);
VERIFY(AGP_TOP,0x8ee);
VERIFY(SYSTEM_APERTURE_LOW_ADDR,0x8f1);
VERIFY(SYSTEM_APERTURE_HIGH_ADDR,0x8f2);

int main(void)
{
	const uint32_t regs[4][7] = { PIPE(0), PIPE(1), PIPE(2), PIPE(3) };
	const uint32_t first[7] = { 0x5f3,0x5e5,0x5ea,0x607,0x60a,0x60b,0x1b41 };
	for (unsigned p=0;p<4;++p)
		for (unsigned i=0;i<7;++i)
			assert(regs[p][i] == first[i] + p * (i==6 ? 0x80 : 0xdc));
	return 0;
}
