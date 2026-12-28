/* shared/net_card.h's clock, for the host tests of re and rge: it stands still, so register reads cost nothing and a call's time is used up
 * by the waits the driver asks for alone. The tests count those, and the result doesn't depend on how busy the computer is. */
#pragma once
#include <stdint.h>
static inline uint64_t mach_absolute_time(void) { return 0; }
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
