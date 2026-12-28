/* SPDX-License-Identifier: MIT */
/* What the kext does with its PCI function, by boot argument radeon=<mode> (AnathemaRadeon.cpp reads it):
 *   selftest   layer self-tests, and a minimal DRM driver on the function (drm_dev_alloc/register/unregister)
 *   <stage>    amdgpu on a supported device, limited to the IP blocks of that stage (stages[] below)
 * Compiled with amdgpu's flags (build.py), so it can read struct amdgpu_device for the summary.
 * Stages use amdgpu's own module parameters (amdgpu_drv.c), set before probe as amdgpu.<name>=... would be;
 * nothing in amdgpu is changed. DC is always off: the panel stays with GOP / the NVIDIA proxy (P1a). */
#include "amdgpu.h"
#include "amdgpu_ring.h"
#include "amd_shared.h"
#include <drm/drm_gem_ttm_helper.h>
#include <linux/pci.h>
#include "xb/xb.h"
#include "lkpi/xkpi_steps.h"
#include "xkpi_sleep.h"
#include "xkpi_chip.h"
#include "xkpi_guard_read.h"
#include "xkpi_smu_rules.h"

int xkpi_init(int verbose);
int xkpi_pci_attach_driver(void *xb, struct pci_driver *only);
int xkpi_selftest_bsd(void);
int xkpi_selftest_linux(void);
int xkpi_selftest_guard(void);
int xkpi_selftest_drm(void *xb);
struct pci_dev *xkpi_pci_attached(void);

/* devices P1a is meant for; anything else is left alone.
 * Krackan (GC 11.5.2, PSP/SMU 14.0.4, SDMA 6.1.2, VPE 6.1.3) and Strix Point (GC 11.5.0, PSP/SMU 14.0.0, SDMA 6.1.0,
 * VPE 6.1.0) take the same amdgpu code paths (soc21, gmc_v11_0, ih_v6_1, psp_v13_0, smu_v14_0, gfx_v11_0, mes_v11_0,
 * sdma_v6_0) and the same DCN 3.5 / MMHUB 3.3 registers the display guard reads; only the firmware names differ.
 * The Vega APUs share soc15, gmc_v9_0, vega10_ih, gfx_v9_0 and sdma_v4_0. Raven and Picasso (PSP and SMU 10, DCN 1.0) have no IP
 * discovery table, amdgpu knows their blocks by heart; Renoir to Barcelo (PSP and SMU 12, DCN 2.1) have one.
 * None of the Vega ones has run on the hardware. */
static const struct xkpi_chip chips[] = {
	{ 0x1114, XKPI_GC115, "Krackan (Radeon 860M)", &xkpi_regs_dcn35, NULL },
	{ 0x150E, XKPI_GC115, "Strix Point (Radeon 880M/890M)", &xkpi_regs_dcn35, NULL },	/* Zenbook S16: 1043:1df3 */
	{ 0x15DD, XKPI_GC9, "Raven (Vega 8/11)", &xkpi_regs_dcn10, xkpi_smu10_rules },	/* and Raven2, by revision */
	{ 0x15D8, XKPI_GC9, "Picasso or Raven2 (Vega 3 to 11)", &xkpi_regs_dcn10, xkpi_smu10_rules },
	{ 0x1636, XKPI_GC9, "Renoir (Vega 5 to 8)", &xkpi_regs_dcn21, xkpi_smu12_rules },
	{ 0x164C, XKPI_GC9, "Lucienne (Vega 6 to 8)", &xkpi_regs_dcn21, xkpi_smu12_rules },
	{ 0x1638, XKPI_GC9, "Cezanne (Vega 6 to 8)", &xkpi_regs_dcn21, xkpi_smu12_rules },
	{ 0x15E7, XKPI_GC9, "Barcelo (Vega 6 to 8)", &xkpi_regs_dcn21, xkpi_smu12_rules },
};
const struct xkpi_chip *xkpi_chip;

/* amdgpu's IP block order on Krackan and Strix Point with dc=0 (amdgpu_discovery_set_ip_blocks: common, gmc, ih, psp, smu,
 * [display: none], gfx, sdma, vcn, jpeg, mes, vpe); the discovery stage prints amdgpu's own list to check it */
enum { B_COMMON = 1 << 0, B_GMC = 1 << 1, B_IH = 1 << 2, B_PSP = 1 << 3, B_SMU = 1 << 4, B_GFX = 1 << 5,
       B_SDMA = 1 << 6, B_VCN = 1 << 7, B_JPEG = 1 << 8, B_MES = 1 << 9, B_VPE = 1 << 10,
       /* GC 9: the same order up to SDMA, then VCN and JPEG; no MES, so its bit must not be asked for */
       B_GC9 = B_COMMON | B_GMC | B_IH | B_PSP | B_SMU | B_GFX | B_SDMA };

struct stage {
	const char *name;
	unsigned int ip_block_mask;
	int stop_after_discovery;	/* the testenv gate below */
	const char *what;
};

static const struct stage stages[] = {
	{ "discovery", B_COMMON | B_GMC | B_IH | B_PSP | B_SMU | B_GFX | B_MES | B_SDMA, 1,
	  "IP discovery, VBIOS (VFCT), ATOM, early_init of every block up to sdma with its firmware files; stops before the first "
	  "hardware init (only MM_INDEX is written)" },
	{ "gmc", B_COMMON | B_GMC | B_IH, 0,
	  "+ hw_init of COMMON (NBIO), IH (interrupt ring, MSI) and GMC (GART, MMHUB/GFXHUB); no firmware" },
	{ "psp", B_COMMON | B_GMC | B_IH | B_PSP, 0, "+ PSP: TOC and TA through the PSP ring" },
	{ "smu", B_COMMON | B_GMC | B_IH | B_PSP | B_SMU, 0, "+ SMU (14.0.4, 14.0.0; Vega: 10, 12), firmware from the BIOS" },
	{ "gfx", B_COMMON | B_GMC | B_IH | B_PSP | B_SMU | B_GFX | B_MES, 0, "+ GFX (11.5.2, 11.5.0 with MES; Vega: 9): ring tests" },
	{ "sdma", B_COMMON | B_GMC | B_IH | B_PSP | B_SMU | B_GFX | B_MES | B_SDMA, 0, "+ SDMA (6.1.2, 6.1.0; Vega: 4): ring test" },
	{ "vcn", B_COMMON | B_GMC | B_IH | B_PSP | B_SMU | B_GFX | B_MES | B_SDMA | B_VCN, 0,
	  "+ Strix Point VCN 4.0.5 unified video ring" },
	{ NULL, 0, 0, NULL }
};

static const struct stage *active;

/* drm-kmod asks the kernel environment whether this GPU was used before (amdgpu_fbsd_used_before, right after
 * IP discovery and the early_init of every block) and fails the init with -EBUSY when it was: the discovery
 * stage answers yes, and amdgpu unwinds through its own error path. bsd_misc.c's testenv asks here first. */
extern int (*xkpi_testenv_hook)(const char *name);

int xkpi_guard_setup(struct amdgpu_device *adev, struct pci_dev *pdev);
int xkpi_guard_check(const char *when);
int xkpi_guard_verify(struct amdgpu_device *adev);
int xkpi_guard_screens(uint64_t *off, uint64_t *room);

/* For the desktop, once the stage is over (AnathemaRadeon.cpp): bit 0, the panel's hidden screens are set aside and the
 * picture came through the stage unharmed; bit 1, programs may use the GPU. */
static int screens_kept, picture_whole, gate_open;
int xkpi_desk_state(uint64_t *off, uint64_t *room);
int
xkpi_desk_state(uint64_t *off, uint64_t *room)
{
	return ((screens_kept && picture_whole && xkpi_guard_screens(off, room) == 3 ? 1 : 0) | (gate_open ? 2 : 0));
}
int xkpi_trace_setup(struct amdgpu_device *adev, int has_gfx, int has_sdma);
void xkpi_trace_end(void);
void xkpi_irq_state(struct amdgpu_device *adev);
int xkpi_gate_enable(struct amdgpu_device *adev);
/* xkpi_present.c */
int xkpi_present_enable(struct amdgpu_device *adev);
void xkpi_pci_detach(void);
void xkpi_kiq_setup(struct amdgpu_device *adev);	/* xkpi_sched.c */
void xkpi_sched_ops_setup(void);	/* xkpi_apps.c */
void xkpi_ring_setup(struct amdgpu_device *adev);
void xkpi_block_setup(struct amdgpu_device *adev);	/* xkpi_block.c */
void xkpi_pci_test_override(uint16_t device, int bar_to, int bar_from);

/* The stage gate. drm-kmod asks the kernel environment right after IP discovery and every block's early_init,
 * before any block's sw_init or hw_init: "hw.amdgpu.used.<pci>" (amdgpu_fbsd_used_before). Answering yes makes
 * amdgpu fail with -EBUSY through its own error path. Here the display guard plans and arranges the reservation;
 * the discovery stage, and any stage the guard cannot make safe, stop. */
/* the DCN block's segment 2 base from IP discovery, for radeonbl= (radeon_bl.h); 0 until the gate has seen it */
unsigned int xkpi_dcn_base;

/* No reset of the whole chip on the Vega APUs. Theirs is a message to the power controller (mode 2) that the list in xkpi_smu_rules.h holds
 * back, and "done" would be taken for a reset that never happened. So amdgpu gets a plain no, here, where every way to such a reset ends
 * (soc15.c: asic_funcs). need_reset_on_init has to say no as well: Renoir's says yes at every start, for a reload of the driver without a
 * restart, which we don't do; and with a yes amdgpu goes on into that reset although the stage gate told it to stop. */
static int
no_chip_reset(struct amdgpu_device *adev)
{
	printf("AnathemaRadeon: reset of the whole GPU refused: it isn't allowed on this chip, nothing was reset\n");
	return (-EOPNOTSUPP);
}

static bool
no_reset_on_init(struct amdgpu_device *adev)
{
	return (false);
}

static void
forbid_chip_reset(struct amdgpu_device *adev)
{
	static struct amdgpu_asic_funcs f;

	if (xkpi_chip->gc != XKPI_GC9 || adev->asic_funcs == NULL || adev->asic_funcs == &f)
		return;
	f = *adev->asic_funcs;
	f.reset = no_chip_reset;
	f.need_reset_on_init = no_reset_on_init;
	adev->asic_funcs = &f;
}

static int
xkpi_testenv_gate(const char *name)
{
	struct pci_dev *pdev = xkpi_pci_attached();
	struct drm_device *ddev = pdev != NULL ? pci_get_drvdata(pdev) : NULL;
	int safe;

	if (active == NULL || strncmp(name, "hw.amdgpu.used.", 15) != 0)
		return (0);
	if (ddev == NULL) {
		printf("AnathemaRadeon: stage %s: no amdgpu device at the gate, stopping\n", active->name);
		return (1);
	}
	forbid_chip_reset(drm_to_adev(ddev));
	xkpi_ring_setup(drm_to_adev(ddev));
	xkpi_block_setup(drm_to_adev(ddev));
	/* the backlight code knows DCN 3.5's AUX registers only */
	if (xkpi_chip->guard == &xkpi_regs_dcn35 && drm_to_adev(ddev)->reg_offset[DCE_HWIP][0] != NULL)
		xkpi_dcn_base = drm_to_adev(ddev)->reg_offset[DCE_HWIP][0][2];
	xkpi_kiq_setup(drm_to_adev(ddev));
	safe = xkpi_guard_setup(drm_to_adev(ddev), pdev);
	if (active->ip_block_mask & B_VCN) {
		struct amdgpu_device *adev = drm_to_adev(ddev);
		/* The numeric mask depends on discovery order with DC disabled. */
		const struct amdgpu_ip_block_version *v =
		    adev->num_ip_blocks > 7 ? adev->ip_blocks[7].version : NULL;
		if (!v || v->type != AMD_IP_BLOCK_TYPE_VCN || v->major != 4 || v->minor != 0 ||
		    v->rev != 5 || !adev->ip_blocks[7].status.valid) {
			printf("AnathemaRadeon: expected enabled VCN 4.0.5 at block 7, stopping before hardware init\n");
			return (1);
		}
	}
	if (active->stop_after_discovery) {
		printf("AnathemaRadeon: stage %s stops here (amdgpu fails with -EBUSY on purpose)\n", active->name);
		return (1);
	}
	if (!safe) {
		printf("AnathemaRadeon: stage %s stops before any hardware init: the panel would not be protected\n",
		    active->name);
		return (1);
	}
	if (!xkpi_trace_setup(drm_to_adev(ddev), (active->ip_block_mask & B_GFX) != 0, (active->ip_block_mask & B_SDMA) != 0))
		return (1);
	return (0);
}

static void
before_park(const char *when)
{
	xkpi_trace_end();
	xkpi_guard_check(when);
}

static void
summary(void)
{
	struct pci_dev *pdev = xkpi_pci_attached();
	struct drm_device *ddev = pdev != NULL ? pci_get_drvdata(pdev) : NULL;
	struct amdgpu_device *adev;
	int i;

	if (ddev == NULL) {
		printf("AnathemaRadeon: no amdgpu device to summarize\n");
		return;
	}
	adev = drm_to_adev(ddev);
	screens_kept = xkpi_guard_verify(adev);
	printf("AnathemaRadeon: asic %s, family %u, rev %#x, apu %d, vram %llu MiB, gtt %llu MiB\n",
	    amdgpu_asic_name[adev->asic_type], adev->family, adev->rev_id, (adev->flags & AMD_IS_APU) != 0,
	    (unsigned long long)(adev->gmc.real_vram_size >> 20), (unsigned long long)(adev->gmc.gart_size >> 20));
	for (i = 0; i < adev->num_ip_blocks; i++)
		printf("AnathemaRadeon:   ip %d %s: valid %d sw %d hw %d late %d\n", i,
		    adev->ip_blocks[i].version->funcs->name, adev->ip_blocks[i].status.valid,
		    adev->ip_blocks[i].status.sw, adev->ip_blocks[i].status.hw,
		    adev->ip_blocks[i].status.late_initialized);
	for (i = 0; i < adev->num_rings; i++)
		if (adev->rings[i] != NULL)
			printf("AnathemaRadeon:   ring %s: ready %d\n", adev->rings[i]->name, adev->rings[i]->sched.ready);
	xkpi_irq_state(adev);
	if (active->ip_block_mask & B_VCN) {
		unsigned int live = 0, ready = 0;
		for (i = 0; i < adev->vcn.num_vcn_inst; ++i) {
			if (adev->vcn.harvest_config & (1u << i))
				continue;
			++live;
			if (adev->vcn.inst[i].ring_enc[0].sched.ready)
				++ready;
		}
		printf("AnathemaRadeon: VCN 4.0.5: sw=%d hw=%d unified rings ready=%u/%u\n",
		    adev->ip_blocks[7].status.sw, adev->ip_blocks[7].status.hw, ready, live);
	}
}

int xkpi_apps_default;	/* AnathemaRadeon.cpp: a chip whose desktop is ours by default */
void *xkpi_xb;	/* xb's handle for the card, for xkpi_gpu_lost */

int
xkpi_main(void *dev, const char *mode)
{
	struct xb_pci_info i;
	const struct stage *s;
	char name[32], any[4];
	const char *opt;
	int k, r, unload = 0;
	unsigned int mask;

	xkpi_xb = dev;
	xkpi_init(0);
	k = xb_firmware_count();
	printf("AnathemaRadeon: firmware: %d files embedded%s\n", k,
	    k == 0 ? " - NONE: every stage stops at the first request_firmware (PSP early_init)" : "");
	if (strcmp(mode, "selftest") == 0) {
		r = xkpi_selftest_bsd();
		r += xkpi_selftest_linux();
		r += xkpi_selftest_guard();
		r += xkpi_selftest_drm(dev);
		printf("AnathemaRadeon: selftest %s\n", r ? "FAILED" : "ok");
		return (r);
	}
	xb_pci_info(dev, &i);
	for (k = 0; k < nitems(chips); k++)
		if (i.vendor == 0x1002 && i.device == chips[k].device)
			break;
	/* radeon_test_any=1: QEMU only, to run amdgpu's error paths on a device it cannot drive (ati-vga) */
	xkpi_chip = &chips[k == nitems(chips) ? 0 : k];	/* radeon_test_any: whatever, below */
	if (k == nitems(chips) && xb_boot_arg("radeon_test_any", any, sizeof(any)) > 0 && any[0] == '1') {
		char v[8];
		int id = 0, bar = -1;

		printf("AnathemaRadeon: radeon_test_any: probing %04x:%04x although P1a does not support it\n",
		    i.vendor, i.device);
		/* radeon_test_id=<hex device>, radeon_test_bar5=<BAR index>: get amdgpu further on QEMU's ati-vga */
		if (xb_boot_arg("radeon_test_id", v, sizeof(v)) > 0)
			id = (int)strtol(v, NULL, 16);
		if (xb_boot_arg("radeon_test_bar5", v, sizeof(v)) > 0)
			bar = (int)strtol(v, NULL, 10);
		for (k = 0; k < nitems(chips); k++)
			if (id == chips[k].device)
				xkpi_chip = &chips[k];
		xkpi_pci_test_override(id, 5, bar);
	} else if (k == nitems(chips)) {
		printf("AnathemaRadeon: %04x:%04x is not a device P1a supports, left alone\n", i.vendor, i.device);
		return (-ENODEV);
	}
	/* radeon=<stage>[,unload]: unload removes amdgpu after the stage (its own remove path, as modprobe -r) */
	strlcpy(name, mode, sizeof(name));
	if ((opt = strchr(name, ',')) != NULL) {
		name[opt - name] = '\0';
		if (strcmp(opt + 1, "unload") != 0) {
			printf("AnathemaRadeon: radeon=%s: unknown option %s, left alone\n", mode, opt + 1);
			return (-EINVAL);
		}
		unload = 1;
	}
	for (s = stages; s->name != NULL; s++)
		if (strcmp(s->name, name) == 0)
			break;
	if (s->name == NULL) {
		printf("AnathemaRadeon: radeon=%s is not a known stage, left alone\n", mode);
		return (-EINVAL);
	}
	if ((s->ip_block_mask & B_VCN) && (i.vendor != 0x1002 || i.device != 0x150e))
		return (-ENODEV);
	/* as amdgpu.dc=0 amdgpu.runpm=0 amdgpu.aspm=0 amdgpu.gpu_recovery=0 amdgpu.ppfeaturemask=<no GFXOFF> */
	amdgpu_dc = 0;
	amdgpu_runtime_pm = 0;
	amdgpu_aspm = 0;
	amdgpu_gpu_recovery = 0;
	if (xkpi_chip->gc == XKPI_GC9) {
		/* A job gets five seconds on any queue: with a longer limit on the compute queues, a shader that takes all units there would
		 * first run out the time of an innocent graphics job. Then amdgpu ends its waves, then resets its queue; the third step, the
		 * whole GPU, is refused (no_chip_reset, xkpi_gpu_lost). The 11.5 chips stay as they were: their owners' decision. */
		amdgpu_gpu_recovery = 1;
		strlcpy(amdgpu_lockup_timeout, "5000,5000,5000,5000", AMDGPU_MAX_TIMEOUT_PARAM_LENGTH);
	}
	xkpi_sched_ops_setup();
	amdgpu_pp_feature_mask &= ~PP_GFXOFF_MASK;
	mask = s->ip_block_mask;
	if (xkpi_chip->gc == XKPI_GC9)
		mask &= B_GC9;
	amdgpu_ip_block_mask = mask;
	if (!s->stop_after_discovery && (r = xkpi_steps_start(before_park)) != 0)
		return (r);
	active = s;
	xkpi_testenv_hook = xkpi_testenv_gate;
	printf("AnathemaRadeon: stage %s: %s; %s, ip_block_mask %#x\n", s->name, s->what, xkpi_chip->name, mask);
	r = xkpi_pci_attach_driver(dev, NULL);
	printf("AnathemaRadeon: stage %s: amdgpu probe returned %d\n", s->name, r);
	if (r != 0) {
		xkpi_trace_end();
		xkpi_guard_check("after amdgpu's error path");
		xkpi_steps_end();
		return (r);
	}
	pause("radeon", 3 * hz);	/* amdgpu's delayed init work runs the IB tests after 2 s */
	xkpi_trace_end();
	screens_kept = picture_whole = gate_open = 0;
	summary();
	picture_whole = !unload && xkpi_guard_check("after the stage");
	if (unload)
		xkpi_guard_check("after the stage");
	if (unload) {
		xkpi_pci_detach();
		printf("AnathemaRadeon: stage %s: amdgpu removed\n", s->name);
		xkpi_guard_check("after unload");
	}
	/* radeonapps=1 (or 2, no check of who asks): programs may use the GPU from here on (AnathemaRadeon.cpp's user client, xkpi_gate.c) */
	if (xkpi_guard_can_submit(screens_kept, picture_whole, unload) &&
	    (xb_boot_arg("radeonapps", any, sizeof(any)) > 0 ? any[0] == '1' || any[0] == '2' : xkpi_apps_default)) {
		xkpi_step("apps");
		r = gate_open = xkpi_gate_enable(drm_to_adev((struct drm_device *)pci_get_drvdata(xkpi_pci_attached())));
		/* the copy engine also takes the desktop's frames to the screens (xkpi_present.c). radeonpresent=0: the processor does */
		if (r && !(xb_boot_arg("radeonpresent", any, sizeof(any)) > 0 && any[0] == '0'))
			xkpi_present_enable(drm_to_adev((struct drm_device *)pci_get_drvdata(xkpi_pci_attached())));
	}
	xkpi_steps_end();
	return (0);
}

/* AnathemaRadeon.cpp, when the PC goes to sleep. Only a driver that is up with all its rings can come to rest */
int
xkpi_pc_sleeps(int power_off)
{
	struct pci_dev *pdev = xkpi_pci_attached();

	return (pdev != NULL && gate_open ? xkpi_sleep(drm_to_adev((struct drm_device *)pci_get_drvdata(pdev)), power_off) : ENXIO);
}

/* drm_gem_ttm_helper.c is GPL-only and not built (build.py GPL_ONLY); amdgpu_gem.c only takes the address of these two
 * for its GEM object functions. Kernel mappings of a GEM object (fbdev, DRM clients, dma-buf) are not part of P1a.
 * shortcut: vmap refuses, implement with ttm_bo_vmap/vunmap when a DRM client or dma-buf export needs it. */

int
drm_gem_ttm_vmap(struct drm_gem_object *gem, struct iosys_map *map)
{
	printf("xkpi: drm_gem_ttm_vmap refused (no kernel mappings of GEM objects in P1a)\n");
	return (-EOPNOTSUPP);
}

void
drm_gem_ttm_vunmap(struct drm_gem_object *gem, struct iosys_map *map)
{
}
