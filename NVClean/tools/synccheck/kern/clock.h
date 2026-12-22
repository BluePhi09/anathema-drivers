/* host stand-in. SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
static inline void clock_interval_to_deadline(uint32_t, uint32_t, uint64_t *d) { *d = 1; }
