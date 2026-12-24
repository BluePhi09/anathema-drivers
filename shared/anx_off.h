// SPDX-License-Identifier: MIT
// The off switch of a driver: the boot argument anx_off=msk,ix leaves AnathemaMSK and AnathemaIX out of this start. The
// driver asks before it touches its device, so a card whose driver stops the start can still be left alone.
#pragma once

/* `list` is names with commas between them */
static inline bool anxOffIn(const char *list, const char *name)
{
	while (*list) {
		const char *n = name;
		while (*list && *list != ',' && *list == *n) { list++; n++; }
		if (!*n && (!*list || *list == ',')) return true;
		while (*list && *list != ',') list++;
		if (*list) list++;
	}
	return false;
}

#ifdef KERNEL
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
static inline bool anxOff(const char *name)
{
	char v[128] = "";
	if (!PE_parse_boot_argn("anx_off", v, sizeof(v)) || !anxOffIn(v, name)) return false;
	IOLog("Anathema: driver %s left out (anx_off)\n", name);
	return true;
}
#endif
