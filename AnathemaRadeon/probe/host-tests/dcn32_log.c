// SPDX-License-Identifier: MIT
// Use distinct values even when the same register on different pipes
// usually reads identically. A swapped label or index must be visible.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "../dcn32_log.h"

static const char *const lines[] = {
	"AnathemaRadeonP0: DCN32 pipe0 OTG=0x00000000 HUBP=0x80000001\n",
	"AnathemaRadeonP0: DCN32 pipe1 OTG=0x00000002 HUBP=0x80000003\n",
	"AnathemaRadeonP0: DCN32 pipe2 OTG=0x00000004 HUBP=0x80000005\n",
	"AnathemaRadeonP0: DCN32 pipe3 OTG=0x00000006 HUBP=0x80000007\n",
	"AnathemaRadeonP0: DCN32 HPD0 STATUS=0x00000008 CONTROL=0x80000009\n",
	"AnathemaRadeonP0: DCN32 HPD1 STATUS=0x0000000a CONTROL=0x8000000b\n",
	"AnathemaRadeonP0: DCN32 HPD2 STATUS=0x0000000c CONTROL=0x8000000d\n",
	"AnathemaRadeonP0: DCN32 HPD3 STATUS=0x0000000e CONTROL=0x8000000f\n",
	"AnathemaRadeonP0: DCN32 HPD4 STATUS=0x00000010 CONTROL=0x80000011\n",
	"AnathemaRadeonP0: DCN32 timing 0 blank 0x2 HPD enabled 0x4 sense 0x8 delayed 0x10\n",
	"AnathemaRadeonP0: DCN32 snapshot unavailable (-5)\n",
};
static unsigned next;

static void check(const char *fmt, ...)
{
	char line[128];
	va_list args;
	va_start(args, fmt);
	int n = vsnprintf(line, sizeof(line), fmt, args);
	va_end(args);
	assert(n > 0 && (size_t)n < sizeof(line));
	assert(next < sizeof(lines) / sizeof(lines[0]));
	assert(!strcmp(line, lines[next]));
	next++;
}

int main(void)
{
	const struct rp_dcn_snapshot s = {
		.masks = {0, 2, 4, 8, 16},
		.otg = {0, 2, 4, 6},
		.hubp = {0x80000001, 0x80000003, 0x80000005, 0x80000007},
		.hpd_status = {8, 10, 12, 14, 16},
		.hpd_control = {0x80000009, 0x8000000b, 0x8000000d, 0x8000000f, 0x80000011},
	};
	rp_log_dcn32(check, 0, &s);
	assert(next == 10);
	rp_log_dcn32(check, -5, NULL);
	assert(next == 11);
	puts("DCN32 log lines passed");
	return 0;
}
