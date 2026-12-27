/* SPDX-License-Identifier: MIT */
/* TEST MACHINES ONLY (AnathemaBTFirmware.cpp asks for a hypervisor): Apple's Bluetooth service (26C62) uses a USB adapter only
 * once two values of its own are in NVRAM, and it writes them when it meets an adapter with the name below. Machines that
 * keep no NVRAM never have them after a start. So the node carries that name until the values are there. A service that has
 * run for BTNAME_MS without writing them won't: then the own name comes back. Time without the service doesn't count: it may
 * start long after the adapter came (switched off, or a slow start). The values are the service's own, we only read whether they exist. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define BTNAME_SHOWN "Bluetooth USB Host Controller"
enum { BTNAME_MS = 120000 };

static const char *const btname_values[2] = { "bluetoothExternalDongleFailed", "bluetoothInternalControllerInfo" };

enum btname_next { BTNAME_WAIT, BTNAME_BACK_WRITTEN, BTNAME_BACK_LATE, BTNAME_LEFT };

/* is the name needed at all? */
static inline bool btname_wanted(bool virtual_machine, bool off, bool first, bool second) { return virtual_machine && !off && !(first && second); }

/* the creator macOS notes at a client of IOBluetoothHCIController ("pid 462, bluetoothd"): is it the service? */
static inline bool btname_service(const char *creator)
{
	static const char want[] = ", bluetoothd";
	size_t n = creator ? strlen(creator) : 0, w = sizeof want - 1;
	return n > w && !strcmp(creator + n - w, want);
}
/* the service's time so far; `passed` since the last look counts only if it ran, and a machine that slept in between counts little */
static inline uint64_t btname_ran(uint64_t ms, bool service, uint64_t passed) { return service ? ms + (passed < 1000 ? passed : 1000) : ms; }
/* asked again and again while the node carries it; `ms`: how long the service has run meanwhile; `gone`: the node ended, and the name with it */
static inline enum btname_next btname_next(bool gone, bool first, bool second, uint64_t ms)
{
	return gone ? BTNAME_LEFT : first && second ? BTNAME_BACK_WRITTEN : ms >= BTNAME_MS ? BTNAME_BACK_LATE : BTNAME_WAIT;
}
