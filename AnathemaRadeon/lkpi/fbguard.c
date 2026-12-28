/* SPDX-License-Identifier: MIT */
/* The display guard's plan. amdgpu keeps VRAM [0, size) as "stolen VGA" memory for the pre-OS framebuffer and
 * only gives it back at unload (amdgpu_ttm_fini); drm-kmod grows size to the end of the EFI framebuffer the
 * loader names (amdgpu_gmc_efifb_size). amdgpu's own size comes from DCN registers it reads with DCN 3.2's
 * offsets, which on Krackan's DCN 3.5 do not all match, so it may come out small. The plan here covers every
 * surface a running pipe scans out of VRAM and the boot framebuffer, and refuses when amdgpu would not keep it:
 * amdgpu drops the reservation altogether when less than 8 MiB of VRAM would be left. */
#include <sys/param.h>
#include <sys/systm.h>
#include "xkpi_fbguard.h"

#define AMDGPU_KEEP_FREE (8ULL << 20)

/* masks and shifts of dcn_3_5_0_sh_mask.h (xkpi_guard.c checks them against the header at compile time) */
struct xkpi_pipe
xkpi_fbguard_decode(uint32_t cntl, uint32_t config, uint32_t viewport, uint32_t pitch, uint32_t addr, uint32_t addr_hi,
    uint32_t otg)
{
	struct xkpi_pipe p;

	p.otg_enabled = otg & 0x1;			/* OTG_MASTER_EN */
	p.hubp_blank = cntl & 0x1;			/* HUBP_BLANK_EN */
	p.format = config & 0x7f;			/* SURFACE_PIXEL_FORMAT */
	p.width = viewport & 0x3fff;			/* PRI_VIEWPORT_WIDTH */
	p.height = (viewport >> 16) & 0x3fff;		/* PRI_VIEWPORT_HEIGHT */
	p.pitch = (pitch & 0x3fff) + 1;			/* PITCH holds pitch - 1 */
	p.addr = (uint64_t)(addr_hi & 0xffff) << 32 | addr;
	return (p);
}

unsigned int
xkpi_fbguard_bpp(uint32_t format)
{
	switch (format) {
	case 1:		/* ARGB1555 */
	case 3:		/* RGB565 */
		return (2);
	case 8:		/* ARGB8888 */
	case 9:		/* ABGR8888 */
	case 10:	/* ARGB2101010 */
	case 11:	/* ABGR2101010 */
	case 12:	/* ABGR2101010_XR_BIAS */
		return (4);
	case 22:	/* ARGB16161616 */
	case 23:	/* ABGR16161616 */
	case 24:	/* ARGB16161616F */
	case 25:	/* ABGR16161616F */
		return (8);
	default:
		return (0);
	}
}

int
xkpi_fbguard_plan(const struct xkpi_fbguard_in *in, struct xkpi_fbguard_out *out)
{
	uint64_t end = 0, e, bpp;
	int i;

	memset(out, 0, sizeof(*out));
	if (in->vram_size == 0) {
		snprintf(out->why, sizeof(out->why), "VRAM size unknown");
		return (0);
	}
	for (i = 0; i < XKPI_FBGUARD_PIPES; i++) {
		const struct xkpi_pipe *p = &in->pipe[i];

		if (!p->otg_enabled || p->hubp_blank)
			continue;
		out->scanning++;
		bpp = xkpi_fbguard_bpp(p->format);
		if (bpp == 0)
			bpp = 8;	/* unknown format: assume the widest */
		if (p->pitch < p->width || p->height == 0) {
			snprintf(out->why, sizeof(out->why), "pipe %d scans out with pitch %u height %u", i, p->pitch,
			    p->height);
			return (0);
		}
		if (p->addr < in->fb_base_mc || p->addr >= in->fb_base_mc + in->vram_size)
			continue;	/* not in VRAM (system memory): amdgpu's VRAM allocations cannot hit it */
		e = p->addr - in->fb_base_mc + (uint64_t)p->pitch * p->height * bpp;
		if (e > end)
			end = e;
	}
	/* the boot framebuffer, seen by the CPU in the carve-out or through BAR0 (both map VRAM from offset 0) */
	e = 0;
	if (in->gop_size != 0 && in->gop_addr >= in->aper_base && in->gop_addr < in->aper_base + in->vram_size)
		e = in->gop_addr - in->aper_base + in->gop_size;
	else if (in->gop_size != 0 && in->bar0_size != 0 && in->gop_addr >= in->bar0_base &&
	    in->gop_addr < in->bar0_base + in->bar0_size)
		e = in->gop_addr - in->bar0_base + in->gop_size;
	if (e != 0) {
		out->gop_counted = 1;
		if (e > end)
			end = e;
	}
	end = roundup2(end, PAGE_SIZE);
	out->reserve_end = end;
	if (end > in->vram_size) {
		snprintf(out->why, sizeof(out->why), "scanout ends at %#jx, beyond VRAM (%#jx)", (uintmax_t)end,
		    (uintmax_t)in->vram_size);
		return (0);
	}
	if (end != 0 && in->vram_size - end < AMDGPU_KEEP_FREE) {
		snprintf(out->why, sizeof(out->why), "reserving %#jx would leave amdgpu less than 8 MiB, it would "
		    "reserve nothing", (uintmax_t)end);
		return (0);
	}
	if (end > 0xffffffffULL) {
		snprintf(out->why, sizeof(out->why), "reservation %#jx does not fit amdgpu's 32-bit size",
		    (uintmax_t)end);
		return (0);
	}
	out->ok = 1;
	if (end != 0)
		snprintf(out->why, sizeof(out->why), "VRAM [0, %#jx) reserved for %d scanning pipe(s)%s",
		    (uintmax_t)end, out->scanning, out->gop_counted ? ", boot framebuffer included" :
		    in->gop_size ? ", boot framebuffer outside VRAM (not counted)" : "");
	else
		snprintf(out->why, sizeof(out->why), "nothing of VRAM is scanned out (%d scanning pipe(s))",
		    out->scanning);
	return (1);
}

int
xkpi_fbguard_used(int gc9, uint32_t agp_bot)
{
	return (gc9 && agp_bot != 0);
}

int
xkpi_fbguard_same(const struct xkpi_pipe *a, const struct xkpi_pipe *b)
{
	int i;

	for (i = 0; i < XKPI_FBGUARD_PIPES; i++)
		if (a[i].otg_enabled != b[i].otg_enabled || a[i].hubp_blank != b[i].hubp_blank ||
		    a[i].addr != b[i].addr || a[i].pitch != b[i].pitch || a[i].width != b[i].width ||
		    a[i].height != b[i].height || a[i].format != b[i].format)
			return (0);
	return (1);
}
