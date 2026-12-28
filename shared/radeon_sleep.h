// SPDX-License-Identifier: MIT
// May a PC with this Radeon sleep, and how? AnathemaFB (which keeps the PC awake otherwise) and AnathemaRadeon (which brings the chip to rest)
// both ask here, so that they never disagree. The boot argument radeonsleep=, until a real laptop has slept:
//   absent, 0  no: macOS doesn't sleep on this chip
//   1  where the devices keep their power in macOS's sleep (AnathemaACPIPlatform's AnathemaIdleSleep: a PC without S3)
//   2  also with S3, for a machine whose chip keeps its power there: a virtual machine with the real chip
//   3  S3 as a laptop does it: the chip is off meanwhile, and the driver starts it again with its firmware. Its panel stays dark unless the PC's
//      firmware lights it (AnathemaFB can't yet), so nothing for a user's PC
#pragma once
#include <stdint.h>
#include "radeon_desk.h"
static inline bool radeonSleeps(uint16_t vendor, uint16_t device, uint32_t arg, bool idleSleep)
{
	return radeonPanelChip(vendor, device) && ((arg == 1 && idleSleep) || arg == 2 || (arg == 3 && !idleSleep));
}
#ifdef KERNEL
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <pexpert/pexpert.h>
static inline bool radeonSleepsHere(uint16_t vendor, uint16_t device)
{
	IOPlatformExpert *platform = IOService::getPlatform();
	uint32_t arg = 0;
	PE_parse_boot_argn("radeonsleep", &arg, sizeof(arg));
	return radeonSleeps(vendor, device, arg, platform && platform->getProperty("AnathemaIdleSleep") == kOSBooleanTrue);
}
static inline bool radeonSleepsOff()
{
	uint32_t arg = 0;
	return PE_parse_boot_argn("radeonsleep", &arg, sizeof(arg)) && arg == 3;
}
#endif
