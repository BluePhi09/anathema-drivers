/* SPDX-License-Identifier: MIT */
/* The number a Bluetooth controller is shown under. Apple's Bluetooth service (26C62) drives a USB controller only when the
 * vendor and product of its node are on its list, and every maker's chip speaks the same HCI. The list as observed: all of
 * 0a12 and 0a5c, and the few below. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { BTID_SHOWN = 0x0a120001 };

/* makers all of whose controllers the service takes as they are: this driver has no business with them */
static inline bool btid_untouched(uint32_t vendor) { return vendor == 0x0a12 || vendor == 0x0a5c; }

static inline bool btid_listed(uint32_t ids)            /* vendor << 16 | product */
{
	static const uint32_t one[] = { 0x0b05190e, 0x0489e0d8, 0x0489e0e0, 0x0489e0f1, 0x0489e0f2, 0x0489e0f6, 0x0e8d7922, 0x13d33568 };
	if (btid_untouched(ids >> 16))
		return true;
	for (unsigned i = 0; i < sizeof one / sizeof *one; i++)
		if (ids == one[i])
			return true;
	return false;
}

/* what the node should say: its own number when the service knows it */
static inline uint32_t btid_shown(uint32_t ids) { return btid_listed(ids) ? ids : (uint32_t)BTID_SHOWN; }
