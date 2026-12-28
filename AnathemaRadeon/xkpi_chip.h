/* SPDX-License-Identifier: MIT */
/* What differs between the chips the kext drives, in one place. The table is in xkpi_amdgpu.c. */
#ifndef XKPI_CHIP_H
#define XKPI_CHIP_H
#include <linux/types.h>

#define XKPI_PIPES 4

/* the firmware's picture and the memory window, for the display guard: dword offsets in DCN's segment 2 and MMHUB's
 * segment mmhub_seg. One file for each DCN generation, as their offset headers use the same names (xkpi_regs_*.c). */
struct xkpi_guard_regs {
	const char *name;
	struct {
		uint32_t cntl, config, viewport, pitch, addr, addr_hi, otg;
	} pipe[XKPI_PIPES];
	int mmhub_seg;
	uint32_t mmhub[8];	/* FB_LOCATION_BASE, _TOP, FB_OFFSET, AGP_BASE, _BOT, _TOP, SYSTEM_APERTURE_LOW, _HIGH */
};
extern const struct xkpi_guard_regs xkpi_regs_dcn35, xkpi_regs_dcn21, xkpi_regs_dcn10;

enum { XKPI_GC115 = 115, XKPI_GC9 = 9 };

struct xkpi_smu_rule;

struct xkpi_chip {
	uint16_t device;
	uint8_t gc;			/* XKPI_GC115 or XKPI_GC9 */
	const char *name;
	const struct xkpi_guard_regs *guard;
	const struct xkpi_smu_rule *smu;	/* the messages that may reach the SMU (xkpi_smu_rules.h); NULL: no filter */
};

extern const struct xkpi_chip *xkpi_chip;	/* the one being driven; set before amdgpu's probe */

#endif
