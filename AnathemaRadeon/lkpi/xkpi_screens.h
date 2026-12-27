/* SPDX-License-Identifier: MIT */
/* The three hidden screens AnathemaFB flips the panel between: right behind what the firmware shows, in the part of VRAM amdgpu
 * keeps away from. The display guard takes an address of one of them for "unchanged", and no other. No OS calls: xkpi_guard.c and
 * tests/screens_test.c. */
#ifndef XKPI_SCREENS_H
#define XKPI_SCREENS_H
#ifdef _KERNEL
#include <sys/types.h>
#else
#include <stdint.h>
#endif

struct xkpi_screens {
	uint64_t off;	/* of the first one, from the start of VRAM */
	uint64_t room;	/* bytes from one to the next */
	uint32_t n;	/* 3, or 0: none */
};

/* end: what the plan reserves without them. 1 when there is room: at most half of VRAM, and a size that fits amdgpu's 32 bits */
static inline int
xkpi_screens_plan(struct xkpi_screens *s, uint64_t end, uint64_t vram, uint32_t pitch, uint32_t height)
{
	const uint64_t row = (uint64_t)pitch * 4, big = 0xffff;

	s->off = s->room = 0;
	s->n = 0;
	if (end == 0 || end > vram || pitch == 0 || height == 0 || pitch > 0x4000 || height > 0x4000)
		return (0);
	const uint64_t off = (end + big) & ~big, room = (row * height + big) & ~big;
	if (off + 3 * room > vram / 2 || off + 3 * room > 0xffffffffULL)
		return (0);
	s->off = off;
	s->room = room;
	s->n = 3;
	return (1);
}

static inline int
xkpi_screens_ours(const struct xkpi_screens *s, uint64_t vram_mc, uint64_t addr)
{
	for (uint32_t i = 0; i < s->n; i++)
		if (addr == vram_mc + s->off + i * s->room)
			return (1);
	return (0);
}
#endif
