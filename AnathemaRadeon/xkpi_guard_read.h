/* SPDX-License-Identifier: MIT */
#ifndef XKPI_GUARD_READ_H
#define XKPI_GUARD_READ_H

/* A stable pipe address can refer to different memory if the framebuffer
 * moved. AGP and system aperture programming can legitimately change. */
static inline int
xkpi_guard_same_fb(const uint32_t before[8], const uint32_t after[8])
{
	return (before[0] == after[0] && before[1] == after[1] && before[2] == after[2]);
}

static inline int
xkpi_guard_can_submit(int kept, int intact, int unloading)
{
	return (kept && intact && !unloading);
}

/* Register offsets are dwords relative to a discovery segment. Check both
 * the addition and the complete dword against the byte length of BAR5. */
static inline int
xkpi_guard_dw(uint64_t bytes, uint32_t segment, uint32_t offset, uint32_t *dw)
{
	uint64_t index = (uint64_t)segment + offset;

	if (index > 0xffffffffULL || index >= bytes / 4)
		return (0);
	*dw = (uint32_t)index;
	return (1);
}

/* The guard owns one persistent mapping. It cannot follow another GPU or
 * a remapped BAR without tearing down and reacquiring that mapping. */
static inline int
xkpi_guard_same_bar(const void *owner, uint64_t base, uint64_t bytes,
    const void *candidate, uint64_t start, uint64_t length)
{
	return (owner && owner == candidate && base && base == start && bytes && bytes == length);
}

/* An accessible register BAR does not guarantee an accessible DCN.
 * On a passed-through Navi 31 both controls read all ones even with a
 * valid IP table. Decoding those bits would silently skip a "blank" pipe.
 * Real blank/disabled controls are valid. Do not apply this to addresses. */
static inline int
xkpi_guard_pipe_controls(uint32_t cntl, uint32_t otg)
{
	return (cntl != 0xffffffffu && otg != 0xffffffffu);
}

static inline int
xkpi_guard_mmhub(uint64_t bytes, uint32_t segment, const uint32_t offsets[8],
    int (*read_dw)(uint32_t, uint32_t *), uint32_t out[8])
{
	uint32_t dw[8], values[8];
	int i;

	for (i = 0; i < 8; ++i)
		if (!xkpi_guard_dw(bytes, segment, offsets[i], &dw[i]))
			return (0);
	for (i = 0; i < 8; ++i)
		if (!read_dw(dw[i], &values[i]))
			return (0);
	/* A disconnected BAR can read as all ones. Some individual aperture
	 * limits can legitimately be all ones, so check the FB location pair. */
	if (values[0] == 0xffffffffu && values[1] == 0xffffffffu)
		return (0);
	for (i = 0; i < 8; ++i)
		out[i] = values[i];
	return (1);
}
#endif
