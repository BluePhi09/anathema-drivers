/* SPDX-License-Identifier: MIT */
/* host test of lkpi/xkpi_screens.h: cc -Wall -Wextra -Werror -I.. screens_test.c */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "lkpi/xkpi_screens.h"
int main(void)
{
	const uint64_t M = 1 << 20, mc = 0xf400000000ULL;
	struct xkpi_screens s;
	assert(xkpi_screens_plan(&s, 0x7e9000, 512 * M, 1920, 1080));
	assert(s.n == 3 && s.off == 0x7f0000 && s.room == 0x7f0000);
	for (int i = 0; i < 3; i++) assert(xkpi_screens_ours(&s, mc, mc + s.off + i * s.room));
	assert(!xkpi_screens_ours(&s, mc, mc));				/* the firmware's own is compared by the guard itself */
	assert(!xkpi_screens_ours(&s, mc, mc + s.off + 4096));		/* inside, but no screen starts there */
	assert(!xkpi_screens_ours(&s, mc, mc + s.off + 3 * s.room));
	assert(!xkpi_screens_ours(&s, mc, s.off));				/* an offset is no address */
	assert(!xkpi_screens_plan(&s, 0x7e9000, 63 * M, 1920, 1080) && s.n == 0);	/* 4 x 0x7f0000 is just over half of it */
	assert(!xkpi_screens_ours(&s, mc, mc + 0x7f0000));
	assert(xkpi_screens_plan(&s, 0x7e9000, 64 * M, 1920, 1080));
	assert(!xkpi_screens_plan(&s, 0, 512 * M, 1920, 1080) && !xkpi_screens_plan(&s, 513 * M, 512 * M, 1920, 1080));
	assert(!xkpi_screens_plan(&s, 4096, 512 * M, 0, 1080) && !xkpi_screens_plan(&s, 4096, 512 * M, 1920, 0));
	assert(!xkpi_screens_plan(&s, 4096, 1ULL << 40, 0x4000, 0x4000 + 1));
	assert(!xkpi_screens_plan(&s, 0xf0000000ULL, 1ULL << 40, 0x4000, 0x4000));	/* past amdgpu's 32-bit size */
	puts("screens: ok");
	return 0;
}
