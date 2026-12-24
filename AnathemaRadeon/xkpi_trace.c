/* SPDX-License-Identifier: MIT */
/* What a stage past discovery puts around amdgpu, without changing its files (build.py RENAMES lets single callers reach the
 * wrappers below; the IP blocks are wrapped through their function tables at the stage gate):
 *  - every step and every register access is logged before it happens (radeontrace=1; without it: steps only);
 *  - three things amdgpu takes for granted because Linux never runs it with these blocks masked off:
 *      firmware.fw_size 0: amdgpu_ucode_create_bo gets no buffer and fails the whole init with -ENOMEM;
 *      mman.buffer_funcs_ring NULL without SDMA: amdgpu_device_ip_init reads ->sched.ready through it;
 *      gmc_v11_0_late_init writes GFXHUB (GC) registers, though nothing has powered GC up: such accesses are refused. */
#include "amdgpu.h"
#include "amdgpu_ring.h"
#include "amdgpu_ttm.h"
#include "amdgpu_ucode.h"
#include "amdgpu_doorbell.h"
#include "amd_shared.h"
#include "soc15_common.h"
#include "gc/gc_11_5_0_offset.h"
#include "gc/gc_9_0_offset.h"	/* mm... names, the 11.5 one has reg... */
#include "mp/mp_13_0_2_offset.h"	/* MP0, as psp_v13_0.c reads it on 14.0.x too; these three are the same on 10 and 12 */
#include "mp/mp_14_0_0_offset.h"
#include "vcn/vcn_4_0_5_offset.h"
#include "amdgpu_smu.h"
#include "xb/xb.h"
#include "lkpi/xkpi_steps.h"
#include "xkpi_chip.h"
#include "xkpi_smu_rules.h"

/* ---- registers ---- */

uint32_t xkpi_real_rreg(struct amdgpu_device *adev, uint32_t reg, uint32_t acc_flags);
void xkpi_real_wreg(struct amdgpu_device *adev, uint32_t reg, uint32_t v, uint32_t acc_flags);

/* per step, so that one long step (gfx) does not use up the lines of the ones behind it */
enum { TRACE_LINES = 1500 };
static int trace, lines, cut, refuse_gc, refused;
static uint32_t gc_base[2];
static uint32_t last_reg = ~0u, last_val;
static unsigned int repeats;

/* GC's two low register segments (GFXHUB, CP, GRBM, SDMA), dword offsets; no other block of the stage lies in them */
static bool
in_gc(uint32_t reg)
{
	return ((reg >= gc_base[0] && reg < gc_base[0] + 0x2000) || (reg >= gc_base[1] && reg < gc_base[1] + 0x5000));
}

static bool
gc_refused(const char *what, uint32_t reg)
{
	if (!refuse_gc || !in_gc(reg))
		return (false);
	if (refused++ < 4)
		printf("AnathemaRadeon: reg %s %#x refused: GC is not up in this stage\n", what, reg);
	return (true);
}

static bool
traced(void)
{
	if (!trace)
		return (false);
	if (lines++ < TRACE_LINES)
		return (true);
	if (!cut)
		printf("AnathemaRadeon: register trace pauses after %d lines, until the next step\n", TRACE_LINES);
	cut = 1;
	return (false);
}

static void
flush_repeats(void)
{
	if (repeats != 0)
		printf("AnathemaRadeon: reg R %#x same value %u more times\n", last_reg, repeats);
	repeats = 0;
}

/* the SMU's mailbox, known from IP discovery on; the same three registers on SMU 10, 12 and 14 */
static struct xkpi_smu_box smu_box;

static bool
smu_filtered(struct amdgpu_device *adev)
{
	if (xkpi_chip == NULL || xkpi_chip->smu == NULL)
		return (false);
	if (smu_box.msg_reg == 0 && adev->reg_offset[MP1_HWIP][0] != NULL) {
		smu_box.resp_reg = SOC15_REG_OFFSET(MP1, 0, regMP1_SMN_C2PMSG_90);
		smu_box.msg_reg = SOC15_REG_OFFSET(MP1, 0, regMP1_SMN_C2PMSG_66);
	}
	return (true);
}

uint32_t
amdgpu_device_rreg(struct amdgpu_device *adev, uint32_t reg, uint32_t acc_flags)
{
	uint32_t v;
	bool again;

	if (smu_filtered(adev) && xkpi_smu_read(&smu_box, reg, &v))
		return (v);

	if (gc_refused("R", reg))
		return (0);
	if (!trace)
		return (xkpi_real_rreg(adev, reg, acc_flags));
	again = reg == last_reg;	/* a poll: only its changes are worth a line */
	if (!again) {
		flush_repeats();
		if (traced())
			printf("AnathemaRadeon: reg R %#x\n", reg);
	}
	v = xkpi_real_rreg(adev, reg, acc_flags);
	if (again && v == last_val)
		repeats++;
	else if (traced())
		printf("AnathemaRadeon: reg R %#x = %#x\n", reg, v);
	last_reg = reg;
	last_val = v;
	return (v);
}

void
amdgpu_device_wreg(struct amdgpu_device *adev, uint32_t reg, uint32_t v, uint32_t acc_flags)
{
	int first;

	if (gc_refused("W", reg))
		return;
	if (smu_filtered(adev) && !xkpi_smu_write(&smu_box, xkpi_chip->smu, reg, v, &first)) {
		if (first)
			printf("AnathemaRadeon: SMU message %#x is not on the list, answered as done without sending it\n", v);
		return;
	}
	if (trace) {
		flush_repeats();
		last_reg = ~0u;
		if (traced())
			printf("AnathemaRadeon: reg W %#x = %#x\n", reg, v);
	}
	xkpi_real_wreg(adev, reg, v, acc_flags);
}

/* ---- single calls inside amdgpu (build.py RENAMES) ---- */

#define STEP_INT(fn, step)				\
int xkpi_s_##fn(struct amdgpu_device *adev);		\
int xkpi_s_##fn(struct amdgpu_device *adev)		\
{							\
	int r;						\
							\
	xkpi_step(step);				\
	r = fn(adev);					\
	if (r != 0 && xkpi_steps_on())			\
		printf("AnathemaRadeon: step %s returned %d\n", step, r); \
	if (r != 0)					\
		xkpi_step_failed(step);			\
	return (r);					\
}

STEP_INT(amdgpu_bo_init, "bo-init")
STEP_INT(amdgpu_vram_mgr_init, "vram-mgr")
STEP_INT(amdgpu_doorbell_create_kernel_doorbells, "doorbells")
STEP_INT(amdgpu_ib_pool_init, "ib-pool")
STEP_INT(amdgpu_ucode_create_bo, "fw-buffer")

/* The table comes out of VRAM as the last owner of that memory left it, and amdgpu enters pages one by one: until then an old
 * entry that looks valid sends the GPU to any page of the machine (no IOMMU here). Later Linux clears it here too (e6c2e6c2e1fa). */
int xkpi_s_amdgpu_gart_table_vram_alloc(struct amdgpu_device *adev);
int
xkpi_s_amdgpu_gart_table_vram_alloc(struct amdgpu_device *adev)
{
	uint64_t *pte;
	unsigned int i, old = 0;
	int r;

	xkpi_step("gart-table");
	r = amdgpu_gart_table_vram_alloc(adev);
	if (r != 0) {
		printf("AnathemaRadeon: step gart-table returned %d\n", r);
		xkpi_step_failed("gart-table");
		return (r);
	}
	pte = adev->gart.ptr;
	for (i = 0; i < adev->gart.table_size / sizeof(*pte); i++)
		old += (pte[i] & AMDGPU_PTE_VALID) != 0;
	memset(pte, 0, adev->gart.table_size);
	mb();
	printf("AnathemaRadeon: GART table cleared, %u of %u old entries looked valid\n", old, i);
	return (0);
}

int xkpi_s_amdgpu_gtt_mgr_init(struct amdgpu_device *adev, uint64_t gtt_size);
int
xkpi_s_amdgpu_gtt_mgr_init(struct amdgpu_device *adev, uint64_t gtt_size)
{
	xkpi_step("gtt-mgr");
	return (amdgpu_gtt_mgr_init(adev, gtt_size));
}

void xkpi_s_amdgpu_fence_driver_hw_init(struct amdgpu_device *adev);
void
xkpi_s_amdgpu_fence_driver_hw_init(struct amdgpu_device *adev)
{
	xkpi_step("fences");
	amdgpu_fence_driver_hw_init(adev);
}

/* ---- the IP blocks' own functions ---- */

static const struct amd_ip_funcs *real[AMDGPU_MAX_IP_NUM];
static struct amd_ip_funcs funcs[AMDGPU_MAX_IP_NUM];
static char version_mem[AMDGPU_MAX_IP_NUM][sizeof(struct amdgpu_ip_block_version)] __aligned(8);

static const char *
short_name(enum amd_ip_block_type t)
{
	switch (t) {
	case AMD_IP_BLOCK_TYPE_COMMON: return ("common");
	case AMD_IP_BLOCK_TYPE_GMC: return ("gmc");
	case AMD_IP_BLOCK_TYPE_IH: return ("ih");
	case AMD_IP_BLOCK_TYPE_PSP: return ("psp");
	case AMD_IP_BLOCK_TYPE_SMC: return ("smu");
	case AMD_IP_BLOCK_TYPE_GFX: return ("gfx");
	case AMD_IP_BLOCK_TYPE_MES: return ("mes");
	case AMD_IP_BLOCK_TYPE_SDMA: return ("sdma");
	case AMD_IP_BLOCK_TYPE_VCN: return ("vcn");
	default: return ("other");
	}
}

/* ---- what the chip says when something goes wrong ---- */

/* RLC's boot loader status, not in gc_11_5_0_offset.h: gfx_v11_0 reads GC 11.5 at 11.0.1's offset, not at 11.0.0's 0x4e82 */
#define regRLC_RLCS_BOOTLOAD_STATUS		0x4e7e
#define regRLC_RLCS_BOOTLOAD_STATUS_BASE_IDX	1

static int gc_up;	/* SMU's hw_init succeeded with GFX in the stage: only then are GC's registers read */

/* Do the GPU's interrupts arrive? The chip counts what it raised in IH's write pointer; lx_pci.c counts what XNU delivered. */
extern unsigned int xkpi_irq_count;
void xkpi_irq_state(struct amdgpu_device *adev);
void
xkpi_irq_state(struct amdgpu_device *adev)
{
	uint32_t w;

	if (!adev->irq.ih.enabled) {
		printf("AnathemaRadeon: interrupts: %u delivered, IH is off\n", xkpi_irq_count);
		return;
	}
	w = RREG32(adev->irq.ih.ih_regs.ih_rb_wptr);
	printf("AnathemaRadeon: interrupts: %u delivered, IH ring written to %#x, handled to %#x%s\n", xkpi_irq_count, w,
	    adev->irq.ih.rptr, w == 0 && xkpi_irq_count == 0 ? " (the chip has raised none)" :
	    xkpi_irq_count == 0 ? ": RAISED BUT NOT DELIVERED" : "");
}

/* reads only. The SMU mailbox and the hubs' fault status are reachable whatever is powered */
static void
dump_state(struct amdgpu_device *adev)
{
	xkpi_irq_state(adev);
	printf("AnathemaRadeon: state: PSP alive %#x, ring %#x written to %#x\n", RREG32_SOC15(MP0, 0, regMP0_SMN_C2PMSG_81),
	    RREG32_SOC15(MP0, 0, regMP0_SMN_C2PMSG_64), RREG32_SOC15(MP0, 0, regMP0_SMN_C2PMSG_67));
	printf("AnathemaRadeon: state: SMU message %#x argument %#x response %#x\n", RREG32_SOC15(MP1, 0, regMP1_SMN_C2PMSG_66),
	    RREG32_SOC15(MP1, 0, regMP1_SMN_C2PMSG_82), RREG32_SOC15(MP1, 0, regMP1_SMN_C2PMSG_90));
	if (adev->vmhub[AMDGPU_MMHUB0(0)].vm_l2_pro_fault_status)
		printf("AnathemaRadeon: state: MMHUB fault status %#x\n",
		    RREG32(adev->vmhub[AMDGPU_MMHUB0(0)].vm_l2_pro_fault_status));
	if (!gc_up) {
		printf("AnathemaRadeon: state: GC not read, the SMU step that powers it has not succeeded\n");
		return;
	}
	if (adev->vmhub[AMDGPU_GFXHUB(0)].vm_l2_pro_fault_status)
		printf("AnathemaRadeon: state: GFXHUB fault status %#x\n",
		    RREG32(adev->vmhub[AMDGPU_GFXHUB(0)].vm_l2_pro_fault_status));
	if (xkpi_chip->gc == XKPI_GC9) {
		printf("AnathemaRadeon: state: GRBM_STATUS %#x GRBM_STATUS2 %#x CP_STAT %#x\n", RREG32_SOC15(GC, 0, mmGRBM_STATUS),
		    RREG32_SOC15(GC, 0, mmGRBM_STATUS2), RREG32_SOC15(GC, 0, mmCP_STAT));
		return;
	}
	printf("AnathemaRadeon: state: GRBM_STATUS %#x GRBM_STATUS2 %#x CP_STAT %#x\n", RREG32_SOC15(GC, 0, regGRBM_STATUS),
	    RREG32_SOC15(GC, 0, regGRBM_STATUS2), RREG32_SOC15(GC, 0, regCP_STAT));
	printf("AnathemaRadeon: state: IMU reset control %#x, RLC boot load status %#x\n",
	    RREG32_SOC15(GC, 0, regGFX_IMU_GFX_RESET_CTRL), RREG32_SOC15(GC, 0, regRLC_RLCS_BOOTLOAD_STATUS));
}

/* what the PSP is about to be given: a block missing here (IMU, RLC, ...) never gets its firmware */
static void
list_firmware(struct amdgpu_device *adev)
{
	int i, n = 0;

	for (i = 0; i < AMDGPU_UCODE_ID_MAXIMUM; i++) {
		const struct amdgpu_firmware_info *u = &adev->firmware.ucode[i];

		if (u->fw == NULL)	/* ucode_size is filled in later, by psp's own hw_init */
			continue;
		printf("AnathemaRadeon: firmware for the PSP: id %d, from a file of %zu bytes\n", i, (size_t)u->fw->size);
		n++;
	}
	printf("AnathemaRadeon: firmware for the PSP: %d images\n", n);
}

static const struct amd_ip_funcs *
enter(struct amdgpu_ip_block *b, const char *what)
{
	char name[24];

	snprintf(name, sizeof(name), "%s-%s", short_name(b->version->type), what);
	if (strcmp(name, "psp-hw") == 0 && xkpi_steps_on())
		list_firmware(b->adev);		/* before the step: radeonstop=psp-hw shows it too */
	xkpi_step(name);
	lines = cut = 0;
	return (real[b - b->adev->ip_blocks]);
}

extern int xkpi_keep_pages;	/* lkpi/lx_page.c */

static int
leave(struct amdgpu_ip_block *b, const char *what, int r)
{
	char name[24];

	if (xkpi_steps_on())
		printf("AnathemaRadeon: %s-%s done: %d\n", short_name(b->version->type), what, r);
	/* a failed init unwinds with buffers still mapped: Linux frees their pages anyway, XNU panics on that */
	if (r != 0 && !xkpi_keep_pages) {
		xkpi_keep_pages = 1;
		printf("AnathemaRadeon: a step failed; page allocations are not freed from here on\n");
		dump_state(b->adev);	/* the first failure only: the unwinding would repeat it */
		snprintf(name, sizeof(name), "%s-%s", short_name(b->version->type), what);
		xkpi_step_failed(name);
	}
	if (r == 0 && !refuse_gc && b->version->type == AMD_IP_BLOCK_TYPE_SMC && strcmp(what, "hw") == 0)
		gc_up = 1;
	return (r);
}

/* The video block has to be powered before its registers are touched. amdgpu asks the SMU for that through
 * smu_dpm_set_vcn_enable, which does nothing when the JPEG block is masked off (is_vcn_enabled), as it is in the vcn stage:
 * the first radeon=vcn boot read ones from every VCN register, the PSP could not load its firmware and the machine stopped.
 * So the request is sent from here, and the block is left alone unless its power status register then answers. */
static int
vcn_power_up(struct amdgpu_device *adev)
{
	struct smu_context *smu = adev->powerplay.pp_handle;
	uint32_t v;
	int i, r, t, up = 0;

	if (!adev->pm.dpm_enabled || smu == NULL || smu->ppt_funcs == NULL || smu->ppt_funcs->dpm_set_vcn_enable == NULL) {
		printf("AnathemaRadeon: vcn: no SMU to power it up with\n");
		return (-ENODEV);
	}
	for (i = 0; i < adev->vcn.num_vcn_inst; i++) {
		if (adev->vcn.harvest_config & (1 << i)) {
			printf("AnathemaRadeon: vcn%d: not in this chip\n", i);
			continue;
		}
		r = smu->ppt_funcs->dpm_set_vcn_enable(smu, true, i);
		printf("AnathemaRadeon: vcn%d: SMU power up returned %d\n", i, r);
		if (r != 0)
			return (r);
		atomic_set(&smu->smu_power.power_gate.vcn_gated[i], 0);
		for (t = 0; (v = RREG32_SOC15(VCN, i, regUVD_POWER_STATUS)) == 0xffffffff && t < 20; t++)
			msleep(1);
		printf("AnathemaRadeon: vcn%d: power status %#x after %d ms\n", i, v, t);
		if (v == 0xffffffff)
			return (-EIO);
		up++;
	}
	return (up != 0 ? 0 : -ENODEV);
}

#define WRAP(field, what)				\
static int w_##field(struct amdgpu_ip_block *b) { return (leave(b, what, enter(b, what)->field(b))); }
WRAP(sw_init, "sw")
static int
w_hw_init(struct amdgpu_ip_block *b)
{
	const struct amd_ip_funcs *f = enter(b, "hw");
	int r;

	if (b->version->type == AMD_IP_BLOCK_TYPE_VCN && (r = vcn_power_up(b->adev)) != 0) {
		printf("AnathemaRadeon: vcn: not powered, its registers are left alone\n");
		return (leave(b, "hw", r));
	}
	return (leave(b, "hw", f->hw_init(b)));
}
static int
w_late_init(struct amdgpu_ip_block *b)
{
	const struct amd_ip_funcs *f = enter(b, "late");

	/* MES's late_init is only amdgpu_mes_self_test, which Linux 6.16 removed; the first radeon=gfx boot reset in it, and
	 * it makes an SDMA queue although a stage may have no SDMA */
	if (b->version->type == AMD_IP_BLOCK_TYPE_MES) {
		printf("AnathemaRadeon: mes-late: the self test is skipped\n");
		return (leave(b, "late", 0));
	}
	return (leave(b, "late", f->late_init(b)));
}
WRAP(hw_fini, "hw-fini")
WRAP(sw_fini, "sw-fini")

static int
w_cg(struct amdgpu_ip_block *b, enum amd_clockgating_state s)
{
	return (leave(b, "cg", enter(b, "cg")->set_clockgating_state(b, s)));
}

static int
w_pg(struct amdgpu_ip_block *b, enum amd_powergating_state s)
{
	return (leave(b, "pg", enter(b, "pg")->set_powergating_state(b, s)));
}

static void
no_hdp_flush(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
}

/* Linux 6.14 puts the HDP flush registers at 0x7f000 of the register BAR. On NBIO 7.11 that address is VPE's, which may be power
 * gated, says AMD's fix (79af0604eb80), which moves them to 0x44000; on the 860M every gmc boot read ones from it. Linux also no
 * longer flushes on an APU, where the CPU reaches VRAM without HDP (1d9bff4cf8c5). Same here. */
static void
fix_hdp(struct amdgpu_device *adev)
{
	static struct amdgpu_hdp_funcs hdp;

	if (IP_VERSION_MAJ(amdgpu_ip_version(adev, NBIO_HWIP, 0)) != 7 || IP_VERSION_MIN(amdgpu_ip_version(adev, NBIO_HWIP, 0)) != 11 ||
	    !(adev->flags & AMD_IS_APU) || adev->hdp.funcs == NULL || adev->rmmio_remap.reg_offset != 0x7f000)
		return;
	adev->rmmio_remap.reg_offset = 0x44000;
	adev->rmmio_remap.bus_addr = adev->rmmio_base + 0x44000;
	hdp = *adev->hdp.funcs;
	hdp.flush_hdp = no_hdp_flush;
	adev->hdp.funcs = &hdp;
	printf("AnathemaRadeon: HDP flush registers moved from 0x7f000 to 0x44000, no flushes on an APU\n");
}

/* at the stage gate: after discovery and every early_init, before the first sw_init. has_gfx, has_sdma: in the stage's mask */
int xkpi_trace_setup(struct amdgpu_device *adev, int has_gfx, int has_sdma);
int
xkpi_trace_setup(struct amdgpu_device *adev, int has_gfx, int has_sdma)
{
	static struct amdgpu_ring no_ring;	/* sched.ready false: "no SDMA yet", as before SDMA's hw_init on Linux */
	char arg[4];
	int i;

	fix_hdp(adev);
	if (!has_gfx && adev->firmware.fw_size == 0) {
		adev->firmware.fw_size = PAGE_SIZE;
		printf("AnathemaRadeon: no firmware in this stage: a one-page firmware buffer instead of none\n");
	}
	/* Not on GC 9: it has power from the BIOS on, amdgpu sets up GFXHUB before the SMU's turn on Linux as well, and
	 * gmc_v9_0 takes the carve-out's address from a GC register. A 0 for it would point the CPU at address 0. */
	if (!has_gfx && xkpi_chip->gc != XKPI_GC9) {
		if (adev->reg_offset[GC_HWIP][0] == NULL) {
			printf("AnathemaRadeon: GC's registers are not known, refusing the stage\n");
			return (0);
		}
		gc_base[0] = adev->reg_offset[GC_HWIP][0][0];
		gc_base[1] = adev->reg_offset[GC_HWIP][0][1];
		refuse_gc = 1;
		printf("AnathemaRadeon: GC registers refused: %#x-%#x, %#x-%#x\n", gc_base[0], gc_base[0] + 0x1fff, gc_base[1],
		    gc_base[1] + 0x4fff);
	}
	if (!has_sdma && adev->mman.buffer_funcs_ring == NULL)
		adev->mman.buffer_funcs_ring = &no_ring;
	for (i = 0; i < adev->num_ip_blocks; i++) {
		const struct amdgpu_ip_block_version *v = adev->ip_blocks[i].version;
		struct amdgpu_ip_block_version nv = { v->type, v->major, v->minor, v->rev, &funcs[i] };

		if (!adev->ip_blocks[i].status.valid)
			continue;
		real[i] = v->funcs;
		funcs[i] = *v->funcs;
#define PUT(f, w) if (funcs[i].f != NULL) funcs[i].f = w
		PUT(sw_init, w_sw_init);
		PUT(hw_init, w_hw_init);
		PUT(late_init, w_late_init);
		PUT(hw_fini, w_hw_fini);
		PUT(sw_fini, w_sw_fini);
		PUT(set_clockgating_state, w_cg);
		PUT(set_powergating_state, w_pg);
#undef PUT
		memcpy(version_mem[i], &nv, sizeof(nv));
		adev->ip_blocks[i].version = (const struct amdgpu_ip_block_version *)version_mem[i];
	}
	trace = xb_boot_arg("radeontrace", arg, sizeof(arg)) > 0 && arg[0] != '0';
	return (1);
}

void xkpi_trace_end(void);
void
xkpi_trace_end(void)
{
	if (trace)
		flush_repeats();
	if (refused != 0)
		printf("AnathemaRadeon: %d GC register accesses refused\n", refused);
	trace = 0;	/* refuse_gc stays: amdgpu is still loaded */
}
