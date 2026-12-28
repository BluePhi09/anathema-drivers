/* SPDX-License-Identifier: MIT */
/* The display guard's plan (fbguard.c): from what scans out now (DCN pipes, read only) and the boot framebuffer,
 * how much of VRAM, counted from offset 0, amdgpu must keep reserved. Plain types: tested on the host. */
#ifndef XKPI_FBGUARD_H
#define XKPI_FBGUARD_H

#define XKPI_FBGUARD_PIPES 4

struct xkpi_pipe {		/* one DCN pipe, decoded from HUBPn/HUBPREQn/OTGn */
	int otg_enabled;	/* OTG_MASTER_EN */
	int hubp_blank;		/* HUBP_BLANK_EN */
	uint64_t addr;		/* primary surface, MC address */
	uint32_t pitch;		/* pixels */
	uint32_t width, height;	/* viewport */
	uint32_t format;	/* SURFACE_PIXEL_FORMAT */
};

struct xkpi_fbguard_in {
	uint64_t fb_base_mc;	/* MC address of VRAM offset 0 (MMHUB FB location) */
	uint64_t aper_base;	/* CPU physical address of VRAM offset 0 (the APU's carve-out) */
	uint64_t vram_size;
	uint64_t gop_addr, gop_size;	/* the boot framebuffer, CPU physical; 0 when unknown */
	uint64_t bar0_base, bar0_size;	/* the CPU window onto VRAM from offset 0 (where GOP's framebuffer is) */
	struct xkpi_pipe pipe[XKPI_FBGUARD_PIPES];
};

struct xkpi_fbguard_out {
	uint64_t reserve_end;	/* reserve VRAM [0, reserve_end); 0: nothing of VRAM is scanned out */
	int scanning;		/* pipes that scan out now */
	int ok;			/* the reservation covers everything and amdgpu will make it */
	int gop_counted;	/* the boot framebuffer lies in VRAM (carve-out or BAR0) and is part of reserve_end */
	char why[160];
};

/* raw register values of one pipe (DCN 3.5: HUBPn_DCHUBP_CNTL, _DCSURF_SURFACE_CONFIG, _PRI_VIEWPORT_DIMENSION,
 * HUBPREQn_DCSURF_SURFACE_PITCH, _PRIMARY_SURFACE_ADDRESS(_HIGH), OTGn_OTG_CONTROL) to what the plan uses. The pitch
 * register holds pitch - 1 (DC programs surface_pitch - 1, hubp/dcn10/dcn10_hubp.c). */
struct xkpi_pipe xkpi_fbguard_decode(uint32_t cntl, uint32_t config, uint32_t viewport, uint32_t pitch, uint32_t addr,
    uint32_t addr_hi, uint32_t otg);

/* bytes per pixel of a DCN surface format; 0 when unknown */
unsigned int xkpi_fbguard_bpp(uint32_t format);
int xkpi_fbguard_plan(const struct xkpi_fbguard_in *in, struct xkpi_fbguard_out *out);
/* 1 when the pipes scan out the same surfaces as before (enable, blank, address, pitch, viewport, format) */
int xkpi_fbguard_same(const struct xkpi_pipe *a, const struct xkpi_pipe *b);

/* 1: a driver ran this Vega APU since its last reset. The register behind it is 0 after a reset and amdgpu's memory hub code writes ones
 * into it (mmhub_v1_0.c: agp_start >> 24, no AGP window); neither its clean-up nor the end of a virtual machine takes them away. */
int xkpi_fbguard_used(int gc9, uint32_t agp_bot);

/* what preload_search_info(…MODINFOMD_EFI_FB) answers (lx_misc.c); fb_size 0 = no answer */
void xkpi_fbguard_set_efifb(uint64_t fb_addr, uint64_t fb_size, uint32_t width, uint32_t height, uint32_t stride);
#endif
