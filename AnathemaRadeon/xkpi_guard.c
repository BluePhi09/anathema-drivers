/* SPDX-License-Identifier: MIT */
/* The display guard on the hardware (the plan is lkpi/fbguard.c). It only reads registers: the chip's display pipes
 * (HUBP0-3, OTG0-3) and MMHUB's FB location and apertures (offsets: xkpi_regs_dcn*.c), through a mapping of the
 * register BAR of its own, so it can still compare after amdgpu unmapped its own on an error path.
 * xkpi_guard_setup runs between amdgpu's early_init and ip_init (the stage gate in xkpi_amdgpu.c): it plans the
 * reservation and hands it to amdgpu as the EFI framebuffer (amdgpu_gmc_efifb_size reads it in gmc sw_init).
 * Built with amdgpu's flags (build.py). */
#include "amdgpu.h"
#include "soc15_common.h"
#include "dcn/dcn_3_5_0_offset.h"
#include "dcn/dcn_3_5_0_sh_mask.h"
#include <linux/pci.h>
#include <linux/io.h>
#include "xb/xb.h"
#include "lkpi/xkpi_fbguard.h"
#include "lkpi/xkpi_screens.h"
#include "xkpi_chip.h"
#include "xkpi_guard_read.h"

_Static_assert(XKPI_PIPES == XKPI_FBGUARD_PIPES, "pipes");

static void __iomem *mmio;
static resource_size_t mmio_len;
static resource_size_t mmio_start;
static const struct pci_dev *mmio_owner;
static uint32_t dcn_base, mmhub_base;	/* dword offsets of DCN's segment 2 and of MMHUB's segment */
static struct xkpi_pipe before[XKPI_FBGUARD_PIPES];
static struct xkpi_fbguard_out plan;
static struct xkpi_screens screens;	/* AnathemaFB may flip the panel to these */
static uint64_t vram_mc;
static uint32_t mmhub_before[8];
static int ready;

static const struct xkpi_guard_regs *gr;

static const char *const mmhub_names[8] = {
	"FB_LOCATION_BASE", "FB_LOCATION_TOP", "FB_OFFSET", "AGP_BASE", "AGP_BOT", "AGP_TOP",
	"SYSTEM_APERTURE_LOW", "SYSTEM_APERTURE_HIGH",
};

static int
rd(uint32_t dw, uint32_t *v)
{
	if (((resource_size_t)dw + 1) * 4 > mmio_len)
		return (0);
	*v = readl((char __iomem *)mmio + 4 * (resource_size_t)dw);
	return (1);
}

/* What the firmware set the panel up with, for a later refresh rate change: timing, flip state and the DisplayPort encoder.
 * Reads only. The refresh rate itself is counted: frames between two calls. */
#define OTG(i, r)	(regOTG0_##r + (i) * (regOTG1_##r - regOTG0_##r))
#define REQ(i, r)	(regHUBPREQ0_##r + (i) * (regHUBPREQ1_##r - regHUBPREQ0_##r))
#define DP(i, r)	(regDP0_##r + (i) * (regDP1_##r - regDP0_##r))

_Static_assert(regOTG0_OTG_STATUS_FRAME_COUNT_BASE_IDX == 2 && regHUBPREQ0_DCSURF_FLIP_CONTROL_BASE_IDX == 2 &&
    regDP0_DP_VID_M_BASE_IDX == 2 && regOTG3_OTG_V_TOTAL == regOTG0_OTG_V_TOTAL + 3 * (regOTG1_OTG_V_TOTAL -
    regOTG0_OTG_V_TOTAL) && regDP3_DP_VID_M == regDP0_DP_VID_M + 3 * (regDP1_DP_VID_M - regDP0_DP_VID_M), "display strides");

static uint32_t
rd0(uint32_t reg)
{
	uint32_t v;

	return (rd(dcn_base + reg, &v) ? v : 0xdeadbeef);
}

static void
log_display(const char *when, const struct xkpi_pipe *p)
{
	static uint32_t frames0;
	static uint64_t t0;
	static int pipe0 = -1;
	int i;

	if (gr != &xkpi_regs_dcn35)	/* the offsets below are DCN 3.5's */
		return;

	for (i = 0; i < XKPI_FBGUARD_PIPES; i++) {
		uint32_t frames;
		uint64_t t;

		if (!p[i].otg_enabled)
			continue;
		frames = rd0(OTG(i, OTG_STATUS_FRAME_COUNT)) & 0xffffff;
		t = ktime_get_ns();
		if (pipe0 == i && t > t0) {
			printf("AnathemaRadeon: display %s: otg%d %u frames in %llu us\n", when, i, (frames - frames0) & 0xffffff,
			    (unsigned long long)((t - t0) / 1000));
			return;
		}
		pipe0 = i;
		frames0 = frames;
		t0 = t;
		printf("AnathemaRadeon: display %s: otg%d h total %#x blank %#x sync %#x, v total %#x min %#x max %#x control %#x "
		    "blank %#x sync %#x\n", when, i, rd0(OTG(i, OTG_H_TOTAL)), rd0(OTG(i, OTG_H_BLANK_START_END)),
		    rd0(OTG(i, OTG_H_SYNC_A)), rd0(OTG(i, OTG_V_TOTAL)), rd0(OTG(i, OTG_V_TOTAL_MIN)),
		    rd0(OTG(i, OTG_V_TOTAL_MAX)), rd0(OTG(i, OTG_V_TOTAL_CONTROL)), rd0(OTG(i, OTG_V_BLANK_START_END)),
		    rd0(OTG(i, OTG_V_SYNC_A)));
		printf("AnathemaRadeon: display %s: hubp%d surface control %#x flip control %#x in use %#x:%#x\n", when, i,
		    rd0(REQ(i, DCSURF_SURFACE_CONTROL)), rd0(REQ(i, DCSURF_FLIP_CONTROL)),
		    rd0(REQ(i, DCSURF_SURFACE_INUSE_HIGH)), rd0(REQ(i, DCSURF_SURFACE_INUSE)));
	}
	for (i = 0; i < 4; i++)
		printf("AnathemaRadeon: display %s: dp%d stream %#x link %#x config %#x M %#x N %#x format %#x\n", when, i,
		    rd0(DP(i, DP_VID_STREAM_CNTL)), rd0(DP(i, DP_LINK_CNTL)), rd0(DP(i, DP_CONFIG)), rd0(DP(i, DP_VID_M)),
		    rd0(DP(i, DP_VID_N)), rd0(DP(i, DP_PIXEL_FORMAT)));
	printf("AnathemaRadeon: display %s: dp0 msa1 %#x msa2 %#x msa3 %#x msa4 %#x vbid_misc %#x vid_timing %#x\n", when,
	    rd0(DP(0, DP_MSA_TIMING_PARAM1)), rd0(DP(0, DP_MSA_TIMING_PARAM2)),
	    rd0(DP(0, DP_MSA_TIMING_PARAM3)), rd0(DP(0, DP_MSA_TIMING_PARAM4)),
	    rd0(DP(0, DP_MSA_VBID_MISC)), rd0(DP(0, DP_VID_TIMING)));
}

static void
wr0(uint32_t reg, uint32_t val)
{
	if (((resource_size_t)(dcn_base + reg) + 1) * 4 <= mmio_len)
		writel(val, (char __iomem *)mmio + 4 * (resource_size_t)(dcn_base + reg));
}

static int
aux0_xfer(uint8_t cmd, uint32_t addr, uint8_t *val, int is_write)
{
	uint32_t arb, st = 0, ic, ctl, dw, rep;
	int i;

	arb = rd0(regDP_AUX0_AUX_ARB_CONTROL);
	wr0(regDP_AUX0_AUX_ARB_CONTROL, arb | DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK);
	/* Acknowledge any stale done bit and wait until AUX_SW_DONE == 0 */
	ic = rd0(regDP_AUX0_AUX_INTERRUPT_CONTROL);
	wr0(regDP_AUX0_AUX_INTERRUPT_CONTROL, ic | DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK);
	for (i = 0; i < 200; i++) {
		if (!(rd0(regDP_AUX0_AUX_SW_STATUS) & DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK))
			break;
		udelay(10);
	}
	/* Set AUX_SW_WR_BYTES (4 for read, 5 for write) */
	ctl = (is_write ? 5u : 4u) << DP_AUX0_AUX_SW_CONTROL__AUX_SW_WR_BYTES__SHIFT;
	wr0(regDP_AUX0_AUX_SW_CONTROL, ctl);
	/* Write header bytes matching dce_aux.c:243-275: RW=0, INDEX=0, AUTOINCREMENT_DISABLE=1 first then 0 */
	dw = DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK |
	    ((((uint32_t)cmd << 4) | ((addr >> 16) & 0xfu)) << DP_AUX0_AUX_SW_DATA__AUX_SW_DATA__SHIFT);
	wr0(regDP_AUX0_AUX_SW_DATA, dw);
	wr0(regDP_AUX0_AUX_SW_DATA, ((addr >> 8) & 0xffu) << DP_AUX0_AUX_SW_DATA__AUX_SW_DATA__SHIFT);
	wr0(regDP_AUX0_AUX_SW_DATA, (addr & 0xffu) << DP_AUX0_AUX_SW_DATA__AUX_SW_DATA__SHIFT);
	wr0(regDP_AUX0_AUX_SW_DATA, 0); /* len - 1 = 0 (1 byte) */
	if (is_write)
		wr0(regDP_AUX0_AUX_SW_DATA, ((uint32_t)*val) << DP_AUX0_AUX_SW_DATA__AUX_SW_DATA__SHIFT);
	/* Start transaction */
	wr0(regDP_AUX0_AUX_SW_CONTROL, ctl | DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK);
	for (i = 0; i < 2000; i++) {
		st = rd0(regDP_AUX0_AUX_SW_STATUS);
		if (st & DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK)
			break;
		udelay(10);
	}
	if (!(st & DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK)) {
		printf("AnathemaRadeon: drr120: aux0 timeout cmd=%#x addr=%#x st=%#x\n", cmd, addr, st);
		wr0(regDP_AUX0_AUX_ARB_CONTROL, arb);
		return -1;
	}
	if (!is_write) {
		/* dce_aux.c:307-332: INDEX=0, AUTOINCREMENT_DISABLE=1, RW=1 */
		wr0(regDP_AUX0_AUX_SW_DATA,
		    DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK |
		    DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK);
		rep = (rd0(regDP_AUX0_AUX_SW_DATA) & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK) >>
		    (DP_AUX0_AUX_SW_DATA__AUX_SW_DATA__SHIFT + 4);
		if (rep != 0) {
			printf("AnathemaRadeon: drr120: aux0 reply=%#x st=%#x addr=%#x\n", rep, st, addr);
			wr0(regDP_AUX0_AUX_ARB_CONTROL, arb);
			return -1;
		}
		*val = (uint8_t)((rd0(regDP_AUX0_AUX_SW_DATA) & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK) >>
		    DP_AUX0_AUX_SW_DATA__AUX_SW_DATA__SHIFT);
	}
	wr0(regDP_AUX0_AUX_INTERRUPT_CONTROL, ic | DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK);
	wr0(regDP_AUX0_AUX_ARB_CONTROL, arb);
	return 0;
}

/* 120 Hz by a shorter vertical total (what optc1_set_drr writes), only with the boot argument an120hz=drr.
 * KNOWN ISSUE: the timing generator then runs at 120 Hz (frame counts in the log), but the Zenbook's OLED stays black. Leave it off.
 * Does NOT stop DP0 stream and does NOT touch OTG_V_BLANK_START_END or MSA. */
static void
try_drr_120hz(void)
{
	char mode[16] = {};
	uint32_t vtotal;
	uint8_t dp007 = 0, dp107 = 0, dp107_rb = 0;

	if (gr != &xkpi_regs_dcn35 || xb_boot_arg("an120hz", mode, sizeof(mode)) <= 0 || strcmp(mode, "drr") != 0)
		return;
	vtotal = rd0(OTG(0, OTG_V_TOTAL));
	if (vtotal != 0xe3f) {
		printf("AnathemaRadeon: drr120: unexpected OTG0_V_TOTAL %#x (want 0xe3f), skipping\n", vtotal);
		return;
	}
	if (aux0_xfer(0x9, 0x00007, &dp007, 0) != 0 || !(dp007 & 0x40)) {
		printf("AnathemaRadeon: drr120: DPCD 0x007=%#x lacks MSA_TIMING_PAR_IGNORED, skipping\n", dp007);
		return;
	}
	if (aux0_xfer(0x9, 0x00107, &dp107, 0) == 0) {
		uint8_t want = dp107 | 0x80;
		aux0_xfer(0x8, 0x00107, &want, 1);
		aux0_xfer(0x9, 0x00107, &dp107_rb, 0);
		printf("AnathemaRadeon: drr120: DPCD 0x107 %#x -> %#x (readback %#x)\n", dp107, want, dp107_rb);
	}
	/* optc1_set_drr: V_TOTAL_MIN = V_TOTAL_MAX = 0x71f, a fixed 120 Hz (0xe3f is 60 Hz),
	 * OTG_V_TOTAL_CONTROL: MIN_SEL=1, MAX_SEL=1, FORCE_LOCK_ON_EVENT=0, SET_V_TOTAL_MIN_MASK=(1<<1) */
	wr0(OTG(0, OTG_V_TOTAL_MIN), 0x71f);
	wr0(OTG(0, OTG_V_TOTAL_MAX), 0x71f);
	wr0(OTG(0, OTG_V_TOTAL_CONTROL), 0x00020003u);
	printf("AnathemaRadeon: drr120: APPLIED min=%#x max=%#x ctrl=%#x (vtotal=%#x untouched)\n",
	    rd0(OTG(0, OTG_V_TOTAL_MIN)), rd0(OTG(0, OTG_V_TOTAL_MAX)),
	    rd0(OTG(0, OTG_V_TOTAL_CONTROL)), rd0(OTG(0, OTG_V_TOTAL)));
}

static int
read_pipe_reg(uint32_t offset, uint32_t *value)
{
	uint32_t dw;
	return (xkpi_guard_dw(mmio_len, dcn_base, offset, &dw) && rd(dw, value));
}

static int
read_pipes(struct xkpi_pipe *p)
{
	uint32_t cntl, cfg, vp, pitch, lo, hi, otg;
	int i;

	memset(p, 0, sizeof(*p) * XKPI_FBGUARD_PIPES);
	for (i = 0; i < XKPI_FBGUARD_PIPES; i++) {
		if (!read_pipe_reg(gr->pipe[i].cntl, &cntl) || !read_pipe_reg(gr->pipe[i].config, &cfg) ||
		    !read_pipe_reg(gr->pipe[i].viewport, &vp) || !read_pipe_reg(gr->pipe[i].pitch, &pitch) ||
		    !read_pipe_reg(gr->pipe[i].addr, &lo) || !read_pipe_reg(gr->pipe[i].addr_hi, &hi) ||
		    !read_pipe_reg(gr->pipe[i].otg, &otg) || !xkpi_guard_pipe_controls(cntl, otg))
			return (0);
		p[i] = xkpi_fbguard_decode(cntl, cfg, vp, pitch, lo, hi, otg);
	}
	return (1);
}

static void
log_pipes(const char *when, const struct xkpi_pipe *p)
{
	int i;

	for (i = 0; i < XKPI_FBGUARD_PIPES; i++)
		printf("AnathemaRadeon: guard %s: pipe %d otg %d blank %d surface %#llx pitch %u %ux%u format %u\n",
		    when, i, p[i].otg_enabled, p[i].hubp_blank, (unsigned long long)p[i].addr, p[i].pitch, p[i].width,
		    p[i].height, p[i].format);
}

static int
read_mmhub(uint32_t *v)
{
	return (xkpi_guard_mmhub(mmio_len, mmhub_base, gr->mmhub, rd, v));
}

/* 1 when the panel is protected (or nothing of VRAM is scanned out); 0: the stage must stop before ip_init */
int
xkpi_guard_setup(struct amdgpu_device *adev, struct pci_dev *pdev)
{
	struct xkpi_fbguard_in in;
	resource_size_t start = pci_resource_start(pdev, 5), length = pci_resource_len(pdev, 5);
	uint64_t gop_addr = 0, gop_size = 0;
	uint32_t gw = 0, gh = 0, grow = 0, gdepth = 0;
	int i;

	if (!start || !length || (mmio && !xkpi_guard_same_bar(mmio_owner, mmio_start, mmio_len,
	    pdev, start, length))) {
		printf("AnathemaRadeon: guard: missing BAR5 or a different owner or mapping, refusing\n");
		return (0);
	}
	ready = 0;
	memset(&screens, 0, sizeof(screens));
	memset(&in, 0, sizeof(in));
	xkpi_fbguard_set_efifb(0, 0, 0, 0, 0);
	/* DC must not be among the blocks: nothing may start DCN or DMCUB */
	for (i = 0; i < adev->num_ip_blocks; i++)
		if (adev->ip_blocks[i].version->type == AMD_IP_BLOCK_TYPE_DCE && adev->ip_blocks[i].status.valid) {
			printf("AnathemaRadeon: guard: display block %s is enabled, refusing\n",
			    adev->ip_blocks[i].version->funcs->name);
			return (0);
		}
	if (adev->reg_offset[DCE_HWIP][0] == NULL || adev->reg_offset[MMHUB_HWIP][0] == NULL ||
	    adev->mmhub.funcs == NULL || adev->mmhub.funcs->get_fb_location == NULL ||
	    adev->nbio.funcs == NULL ||
	    adev->nbio.funcs->get_memsize == NULL) {
		printf("AnathemaRadeon: guard: DCN/MMHUB/NBIO not known after early_init, refusing\n");
		return (0);
	}
	gr = xkpi_chip->guard;
	dcn_base = adev->reg_offset[DCE_HWIP][0][2];
	mmhub_base = adev->reg_offset[MMHUB_HWIP][0][gr->mmhub_seg];
	if (mmio == NULL) {
		mmio_len = length;
		mmio_start = start;
		mmio = ioremap(start, length);
		if (mmio)
			mmio_owner = pdev;
	}
	printf("AnathemaRadeon: guard: %s\n", gr->name);
	if (mmio == NULL || !read_pipes(before)) {
		printf("AnathemaRadeon: guard: DCN registers not readable (base %#x, BAR5 %#llx bytes), refusing\n",
		    dcn_base, (unsigned long long)mmio_len);
		return (0);
	}
	if (!read_mmhub(mmhub_before)) {
		printf("AnathemaRadeon: guard: MMHUB unavailable, refusing\n");
		return (0);
	}
	/* Before anything is written: such a chip has a running PSP and power controller that this driver can't reset. On the real 1002:1638
	 * the next start failed at psp-hw, and during the one after that the whole PC hung. */
	if (xkpi_fbguard_used(xkpi_chip->gc == XKPI_GC9, mmhub_before[4])) {
		printf("AnathemaRadeon: guard: the GPU wasn't reset since a driver last ran it (AGP_BOT %#x), left alone; "
		    "switch the PC off and on for acceleration\n", mmhub_before[4]);
		return (0);
	}
	in.fb_base_mc = adev->mmhub.funcs->get_fb_location(adev);
	/* FB_OFFSET, in 16 MiB: what get_mc_fb_offset of MMHUB 3.3 and of GC 9's hub (MMHUB 1.0 has none) work out */
	in.aper_base = (uint64_t)(mmhub_before[2] & 0xffffff) << 24;
	in.vram_size = (uint64_t)adev->nbio.funcs->get_memsize(adev) << 20;
	if (xb_boot_fb(&gop_addr, &gop_size, &gw, &gh, &grow, &gdepth) == 0) {
		in.gop_addr = gop_addr;
		in.gop_size = gop_size;
	}
	memcpy(in.pipe, before, sizeof(before));
	in.bar0_base = pci_resource_start(pdev, 0);
	in.bar0_size = pci_resource_len(pdev, 0);
	printf("AnathemaRadeon: guard: BAR0 %#llx+%#llx\n", (unsigned long long)in.bar0_base,
	    (unsigned long long)in.bar0_size);
	printf("AnathemaRadeon: guard: VRAM %llu MiB at MC %#llx, CPU %#llx; boot framebuffer %#llx+%#llx (%ux%u, "
	    "row %u, depth %u)\n", (unsigned long long)(in.vram_size >> 20), (unsigned long long)in.fb_base_mc,
	    (unsigned long long)in.aper_base, (unsigned long long)gop_addr, (unsigned long long)gop_size, gw, gh,
	    grow, gdepth);
	log_pipes("before", before);
	log_display("before", before);
	for (i = 0; i < 8; i++)
		printf("AnathemaRadeon: guard before: MMMC_VM_%s %#x\n", mmhub_names[i], mmhub_before[i]);
	xkpi_fbguard_plan(&in, &plan);
	printf("AnathemaRadeon: guard: %s%s\n", plan.ok ? "" : "cannot protect the panel: ", plan.why);
	if (!plan.ok)
		return (0);
	try_drr_120hz();
	vram_mc = in.fb_base_mc;
	/* adisp knows DCN 2.1 only, and one lit pipe */
	for (i = 0; xkpi_chip->gc == XKPI_GC9 && plan.scanning == 1 && i < XKPI_FBGUARD_PIPES; i++)
		if (before[i].otg_enabled && !before[i].hubp_blank && before[i].format == 8 && before[i].addr >= vram_mc &&
		    before[i].addr - vram_mc < plan.reserve_end &&
		    xkpi_screens_plan(&screens, plan.reserve_end, in.vram_size, before[i].pitch, before[i].height)) {
			plan.reserve_end = screens.off + screens.n * screens.room;
			printf("AnathemaRadeon: guard: %u screens of %#llx bytes for flips at VRAM %#llx\n", screens.n,
			    (unsigned long long)screens.room, (unsigned long long)screens.off);
			break;
		}
	/* amdgpu counts this from its own idea of where VRAM starts, and leaves it out when that isn't the same: in a virtual
	 * machine that is BAR 0, not the carve-out (gmc_v9_0_mc_init and gmc_v11_0's) */
	if (plan.reserve_end != 0)
		xkpi_fbguard_set_efifb(amdgpu_passthrough(adev) ? in.bar0_base : in.aper_base, plan.reserve_end, gw, gh, grow);
	ready = 1;
	return (1);
}

/* the pipes as before, but for a flip of the pipe that was lit to one of our own screens */
static int
same_or_ours(const struct xkpi_pipe *now)
{
	struct xkpi_pipe n[XKPI_FBGUARD_PIPES];
	int i;

	memcpy(n, now, sizeof(n));
	for (i = 0; i < XKPI_FBGUARD_PIPES; i++)
		if (before[i].otg_enabled && !before[i].hubp_blank && xkpi_screens_ours(&screens, vram_mc, n[i].addr))
			n[i].addr = before[i].addr;
	return (xkpi_fbguard_same(before, n));
}

/* where they are, once amdgpu has kept its hands off them (xkpi_guard_verify); 0: none */
int xkpi_guard_screens(uint64_t *off, uint64_t *room);
int
xkpi_guard_screens(uint64_t *off, uint64_t *room)
{
	*off = screens.off;
	*room = screens.room;
	return (ready ? (int)screens.n : 0);
}

/* what the one live pipe scans out right now, and how much of VRAM amdgpu keeps away from; 0 when that is not one plain 32-bit pipe */
int xkpi_guard_scanout(uint64_t *addr, uint32_t *pitch, uint32_t *w, uint32_t *h, uint64_t *reserved);
int
xkpi_guard_scanout(uint64_t *addr, uint32_t *pitch, uint32_t *w, uint32_t *h, uint64_t *reserved)
{
	struct xkpi_pipe now[XKPI_FBGUARD_PIPES];
	uint32_t mm[8];
	int i, live = -1;

	if (!ready || !read_pipes(now) || !same_or_ours(now) ||
	    !read_mmhub(mm) || !xkpi_guard_same_fb(mmhub_before, mm))
		return (0);
	for (i = 0; i < XKPI_FBGUARD_PIPES; i++) {
		if (!now[i].otg_enabled || now[i].hubp_blank)
			continue;
		if (live >= 0)
			return (0);
		live = i;
	}
	if (live < 0 || now[live].format != 8)	/* 8: ARGB8888, what the firmware left */
		return (0);
	*addr = before[live].addr;	/* the firmware's screen, also while one of ours is shown */
	*pitch = now[live].pitch;
	*w = now[live].width;
	*h = now[live].height;
	*reserved = plan.reserve_end;
	return (1);
}

/* after a stage (or amdgpu's error path): the pipes must scan out what they did before */
int
xkpi_guard_check(const char *when)
{
	struct xkpi_pipe now[XKPI_FBGUARD_PIPES];
	uint32_t mm[8];
	int i, same;

	if (!ready)
		return (1);
	if (!read_pipes(now)) {
		printf("AnathemaRadeon: guard %s: DCN registers not readable\n", when);
		return (0);
	}
	same = same_or_ours(now);
	printf("AnathemaRadeon: guard %s: scanout %s\n", when, same ? "unchanged" : "CHANGED");
	if (!same)
		log_pipes(when, now);
	log_display(when, now);
	if (!read_mmhub(mm)) {
		printf("AnathemaRadeon: guard %s: MMHUB unavailable\n", when);
		return (0);
	}
	for (i = 0; i < 8; i++)
		if (mm[i] != mmhub_before[i])
			printf("AnathemaRadeon: guard %s: MMMC_VM_%s %#x -> %#x\n", when, mmhub_names[i], mmhub_before[i],
			    mm[i]);
	return (same && xkpi_guard_same_fb(mmhub_before, mm));
}

/* amdgpu kept what the plan asked for: stolen VGA + extended cover [0, reserve_end) */
int
xkpi_guard_verify(struct amdgpu_device *adev)
{
	uint64_t kept = (uint64_t)adev->mman.stolen_vga_size + adev->mman.stolen_extended_size;

	if (!ready)
		return (1);
	printf("AnathemaRadeon: guard: amdgpu keeps VRAM [0, %#llx) (stolen VGA %#x + extended %#x), plan %#llx\n",
	    (unsigned long long)kept, adev->mman.stolen_vga_size, adev->mman.stolen_extended_size,
	    (unsigned long long)plan.reserve_end);
	if (kept < plan.reserve_end || (plan.reserve_end != 0 && adev->mman.stolen_vga_memory == NULL)) {
		printf("AnathemaRadeon: guard: RESERVATION SHORT\n");
		return (0);
	}
	return (1);
}
