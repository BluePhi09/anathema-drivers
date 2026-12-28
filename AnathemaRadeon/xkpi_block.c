/* SPDX-License-Identifier: MIT */
/* The third step against a hang on the Vega APUs, after the end of the shader's waves and the reset of the ring: the graphics block is reset by its
 * own registers (GRBM_SOFT_RESET) and started again. The copy engine, the display and the power controller are not touched. A packet that
 * uses a register it may not stops the graphics processor for good, and on a real Cezanne (2026-12-24) neither of the first two steps
 * freed it. amdgpu has the parts (gfx_v9_0_soft_reset, the block's resume) but never puts them together for gfx 9. */
#include "amdgpu.h"
#include "amdgpu_gmc.h"
#include "amdgpu_irq.h"
#include "amdgpu_job.h"
#include "amdgpu_reset.h"
#include "amdgpu_ring.h"
#include "amdgpu_vm.h"
#include "soc15.h"
#include "soc15_common.h"
#include "gc/gc_9_0_offset.h"
#include "gc/gc_9_0_sh_mask.h"
#include <drm/gpu_scheduler.h>
#include <sys/lock.h>
#include <sys/sx.h>
#include "xb/xb.h"
#include "xkpi_apps.h"
#include "xkpi_chip.h"

static struct sx kiq_lock;
static struct thread *resetter;

/* ---- who did it: the processor's own report names the address space, the ring's first job need not be the guilty one ---- */

static struct { u32 pasid; int set; } faults[AMDGPU_MAX_RINGS];
static const struct amdgpu_irq_src_funcs *reg_funcs, *op_funcs, *inst_funcs;

static void
note(struct amdgpu_device *adev, struct amdgpu_iv_entry *e, const char *what)
{
	int me = e->ring_id >> 2 & 3, i;

	printf("AnathemaRadeon: the chip refuses %s: ring id %#x, VMID %u, pasid %u\n", what, e->ring_id, e->vmid, e->pasid);
	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *r = adev->rings[i];

		if (r == NULL || r->no_scheduler)
			continue;
		if ((me == 0 && r->funcs->type == AMDGPU_RING_TYPE_GFX) || (me != 0 && r->funcs->type == AMDGPU_RING_TYPE_COMPUTE &&
		    r->me == me && r->pipe == (e->ring_id & 3) && r->queue == (e->ring_id >> 4 & 7))) {
			faults[r->idx].pasid = e->pasid;
			smp_wmb();
			WRITE_ONCE(faults[r->idx].set, 1);
			xkpi_fault_call(r);
		}
	}
}

#define FAULT(name, what) \
static int name(struct amdgpu_device *adev, struct amdgpu_irq_src *s, struct amdgpu_iv_entry *e) \
{ note(adev, e, what); return (name##_funcs->process(adev, s, e)); }
FAULT(reg, "a register")
FAULT(op, "a packet")
FAULT(inst, "an instruction")

/* 1: the ring's processor stopped at something it refuses. *pasid: whose, 0 when the chip didn't say */
int
xkpi_fault_of(struct amdgpu_ring *ring, u32 *pasid)
{
	if (!READ_ONCE(faults[ring->idx].set))
		return (0);
	smp_rmb();
	*pasid = faults[ring->idx].pasid;
	return (1);
}

void xkpi_fault_done(struct amdgpu_ring *ring) { WRITE_ONCE(faults[ring->idx].set, 0); }

/* radeonprivint=0, a trial for a real chip: does a processor whose report of a refused register is switched off pass over it, or stand all the same?
 * The register is refused either way. */
static int
no_report(struct amdgpu_device *adev, struct amdgpu_irq_src *s, unsigned int type, enum amdgpu_interrupt_state state)
{
	return (reg_funcs->set(adev, s, type, AMDGPU_IRQ_STATE_DISABLE));
}

/* at the stage gate: early_init has set the tables, nothing is on yet */
void xkpi_block_setup(struct amdgpu_device *adev);
void
xkpi_block_setup(struct amdgpu_device *adev)
{
	static struct amdgpu_irq_src_funcs f[3];
	static int ready;
	char arg[4];

	if (!ready)
		sx_init(&kiq_lock, "radeon kiq");	/* on every chip: the invalidations take it */
	ready = 1;
	if (xkpi_chip->gc != XKPI_GC9 || adev->gfx.priv_reg_irq.funcs == NULL || adev->gfx.priv_reg_irq.funcs == &f[0])
		return;
	reg_funcs = adev->gfx.priv_reg_irq.funcs, f[0] = *reg_funcs, f[0].process = reg, adev->gfx.priv_reg_irq.funcs = &f[0];
	if (xb_boot_arg("radeonprivint", arg, sizeof(arg)) > 0 && arg[0] == '0') {
		f[0].set = no_report;
		printf("AnathemaRadeon: radeonprivint=0: no report of refused registers\n");
	}
	op_funcs = adev->gfx.bad_op_irq.funcs, f[1] = *op_funcs, f[1].process = op, adev->gfx.bad_op_irq.funcs = &f[1];
	inst_funcs = adev->gfx.priv_inst_irq.funcs, f[2] = *inst_funcs, f[2].process = inst, adev->gfx.priv_inst_irq.funcs = &f[2];
}

/* ---- the kernel's queue must not be used while it is away ---- */

/* amdgpu_vm.c, amdgpu_vm_tlb_fence.c, amdgpu_gart.c, xkpi_bomem.c: every invalidation goes through that queue. While amdgpu resets, its own function says "done" without an invalidation, because the reset will do
 * one; but the pages would go back to macOS before that. So the callers wait here until the block is there again. */
int xkpi_flush_pasid(struct amdgpu_device *adev, uint16_t pasid, uint32_t type, bool all_hub, uint32_t inst);
int
xkpi_flush_pasid(struct amdgpu_device *adev, uint16_t pasid, uint32_t type, bool all_hub, uint32_t inst)
{
	int r;

	if (READ_ONCE(resetter) == curthread)
		return (amdgpu_gmc_flush_gpu_tlb_pasid(adev, pasid, type, all_hub, inst));
	sx_slock(&kiq_lock);
	r = amdgpu_gmc_flush_gpu_tlb_pasid(adev, pasid, type, all_hub, inst);
	sx_sunlock(&kiq_lock);
	return (r);
}

void
xkpi_flush_vmid(struct amdgpu_device *adev, uint32_t vmid, uint32_t hub, uint32_t type)
{
	if (READ_ONCE(resetter) == curthread) {
		amdgpu_gmc_flush_gpu_tlb(adev, vmid, hub, type);
		return;
	}
	sx_slock(&kiq_lock);
	amdgpu_gmc_flush_gpu_tlb(adev, vmid, hub, type);
	sx_sunlock(&kiq_lock);
}

/* ---- the reset ---- */

static int
user_ring(struct amdgpu_ring *r)
{
	return (r != NULL && !r->no_scheduler && r->fence_drv.initialized &&
	    (r->funcs->type == AMDGPU_RING_TYPE_GFX || r->funcs->type == AMDGPU_RING_TYPE_COMPUTE));
}

/* jobs of others that are still on the rings and can end by themselves: not those behind the guilty one on its ring */
static int
others(struct amdgpu_device *adev, struct amdgpu_ring *hung, struct amdgpu_job *bad, u32 pasid)
{
	struct drm_sched_job *j;
	int i, n = 0;

	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *r = adev->rings[i];

		if (!user_ring(r) || (r == hung && bad->pasid == pasid))	/* bad, off the list, was the first one: all the rest is behind it */
			continue;
		amdgpu_fence_process(r);
		spin_lock(&r->sched.job_list_lock);
		list_for_each_entry(j, &r->sched.pending_list, list) {
			if (to_amdgpu_job(j)->pasid == pasid) {
				if (r == hung)
					break;
				continue;
			}
			n += j->s_fence->parent != NULL && !dma_fence_is_signaled(j->s_fence->parent);
		}
		spin_unlock(&r->sched.job_list_lock);
	}
	return (n);
}

/* The compute queues the processor holds as active, a bit each: two processors, four pipes, eight queues */
static u64
active(struct amdgpu_device *adev)
{
	u64 m = 0;
	int i;

	mutex_lock(&adev->srbm_mutex);
	for (i = 0; i < 64; i++) {
		soc15_grbm_select(adev, 1 + (i >> 5), i >> 3 & 3, i & 7, 0, 0);
		if ((RREG32_SOC15(GC, 0, mmCP_HQD_ACTIVE) & 1) != 0)
			m |= 1ull << i;
	}
	soc15_grbm_select(adev, 0, 0, 0, 0, 0);
	mutex_unlock(&adev->srbm_mutex);
	return (m);
}

/* The reset stops the compute processor but leaves its queues' places active (all of them on a real Cezanne, 2026-12-27). The kernel's queue then
 * mapped ours onto occupied places, and once in about ten resets the place for reports (end of pipe) kept the old queue's position: a job had done
 * its work, nobody was told, and its program was taken for the guilty one. So each place is given up by hand, as gfx_v9_0_kiq_fini_register does
 * when a queue doesn't answer; only while the processors are halted. Not amdgpu's way through its queue of the kernel: that has no processor now */
static void
give_up(struct amdgpu_device *adev, struct amdgpu_ring *r)
{
	soc15_grbm_select(adev, r->me, r->pipe, r->queue, 0, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_ACTIVE, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_DEQUEUE_REQUEST, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_IQ_TIMER, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_IB_CONTROL, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_PERSISTENT_STATE, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_PQ_DOORBELL_CONTROL, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_PQ_RPTR, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_PQ_WPTR_HI, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_PQ_WPTR_LO, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_EOP_RPTR, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_EOP_WPTR, 0);
	WREG32_SOC15(GC, 0, mmCP_HQD_EOP_WPTR_MEM, 0);
}

/* a queue that stands: on which packet, and for a compute queue what its processor holds of it */
void
xkpi_standing(struct amdgpu_ring *r)
{
	struct amdgpu_device *adev = r->adev;
	static const struct { const char *name; u32 reg; } q[] = {	/* offsets as SOC15_REG_ENTRY has them */
#define Q(n) { #n, mm##n }
		Q(CP_HQD_ACTIVE), Q(CP_HQD_VMID), Q(CP_HQD_PQ_RPTR), Q(CP_HQD_PQ_WPTR_LO), Q(CP_HQD_IB_RPTR), Q(CP_HQD_IB_CONTROL), Q(CP_HQD_EOP_RPTR), Q(CP_HQD_EOP_WPTR), Q(CP_HQD_EOP_WPTR_MEM),
		Q(CP_HQD_EOP_EVENTS), Q(CP_HQD_EOP_CONTROL), Q(CP_HQD_DEQUEUE_REQUEST), Q(CP_HQD_ERROR), Q(CP_HQD_HQ_STATUS0), Q(CP_HQD_PERSISTENT_STATE), Q(CP_HQD_PQ_CONTROL)
#undef Q
	};
	u32 rp, w[24];
	int k;

	if (xkpi_chip->gc != XKPI_GC9 || !user_ring(r))
		return;
	rp = amdgpu_ring_get_rptr(r) & r->buf_mask;
	for (k = 0; k < ARRAY_SIZE(w); k++)
		w[k] = le32_to_cpu(r->ring[(rp + k - 16) & r->buf_mask]);
	printf("AnathemaRadeon: %s stands: fence %u of %u, read %#x, written %#x; from 16 words before the read place: "
	    "%x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x | %x %x %x %x %x %x %x %x\n", r->name, le32_to_cpu(*r->fence_drv.cpu_addr), r->fence_drv.sync_seq, rp, (u32)r->wptr & r->buf_mask,
	    w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19], w[20], w[21], w[22], w[23]);
	if (r->funcs->type != AMDGPU_RING_TYPE_COMPUTE)
		return;
	printf("AnathemaRadeon: compute: CPC STATUS %#x BUSY %#x STALLED %#x, CPF STATUS %#x BUSY %#x STALLED %#x, GRBM_STATUS %#x STATUS2 %#x, VMID_RESET %#x\n",
	    RREG32_SOC15(GC, 0, mmCP_CPC_STATUS), RREG32_SOC15(GC, 0, mmCP_CPC_BUSY_STAT), RREG32_SOC15(GC, 0, mmCP_CPC_STALLED_STAT1),
	    RREG32_SOC15(GC, 0, mmCP_CPF_STATUS), RREG32_SOC15(GC, 0, mmCP_CPF_BUSY_STAT), RREG32_SOC15(GC, 0, mmCP_CPF_STALLED_STAT1),
	    RREG32_SOC15(GC, 0, mmGRBM_STATUS), RREG32_SOC15(GC, 0, mmGRBM_STATUS2), RREG32_SOC15(GC, 0, mmCP_VMID_RESET));
	mutex_lock(&adev->srbm_mutex);
	soc15_grbm_select(adev, r->me, r->pipe, r->queue, 0, 0);
	for (k = 0; k < ARRAY_SIZE(q); k++)
		printf("AnathemaRadeon: %s: %s %#x\n", r->name, q[k].name, RREG32(adev->reg_offset[GC_HWIP][0][mmCP_HQD_ACTIVE_BASE_IDX] + q[k].reg));
	soc15_grbm_select(adev, 0, 0, 0, 0, 0);
	mutex_unlock(&adev->srbm_mutex);
}

static int
registers(struct amdgpu_device *adev, struct amdgpu_ip_block *gfx)
{
	u32 bits = GRBM_SOFT_RESET__SOFT_RESET_CP_MASK | GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK, v, ic[3], now[3];
	u64 before, after;
	int i, r;

	printf("AnathemaRadeon: the graphics block before its reset: GRBM_STATUS %#x, STATUS2 %#x, CP_STAT %#x, CP_STALLED %#x %#x %#x\n",
	    RREG32_SOC15(GC, 0, mmGRBM_STATUS), RREG32_SOC15(GC, 0, mmGRBM_STATUS2), RREG32_SOC15(GC, 0, mmCP_STAT),
	    RREG32_SOC15(GC, 0, mmCP_STALLED_STAT1), RREG32_SOC15(GC, 0, mmCP_STALLED_STAT2), RREG32_SOC15(GC, 0, mmCP_STALLED_STAT3));
	before = active(adev);
	ic[0] = RREG32_SOC15(GC, 0, mmCP_CPC_IC_BASE_LO), ic[1] = RREG32_SOC15(GC, 0, mmCP_CPC_IC_BASE_HI), ic[2] = RREG32_SOC15(GC, 0, mmCP_CPC_IC_BASE_CNTL);
	/* the order of gfx_v9_0_soft_reset: RLC, then both processors, then the reset. That function takes from GRBM_STATUS what to reset; here it is
	 * always both, since waves may still run whose program is gone */
	adev->gfx.rlc.funcs->stop(adev);
	WREG32_SOC15(GC, 0, mmCP_ME_CNTL, CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK | CP_ME_CNTL__CE_HALT_MASK);
	WREG32_SOC15(GC, 0, mmCP_MEC_CNTL, CP_MEC_CNTL__MEC_ME1_HALT_MASK | CP_MEC_CNTL__MEC_ME2_HALT_MASK);
	udelay(50);
	v = RREG32_SOC15(GC, 0, mmGRBM_SOFT_RESET);
	WREG32_SOC15(GC, 0, mmGRBM_SOFT_RESET, v | bits);
	RREG32_SOC15(GC, 0, mmGRBM_SOFT_RESET);
	udelay(50);
	WREG32_SOC15(GC, 0, mmGRBM_SOFT_RESET, v & ~bits);
	RREG32_SOC15(GC, 0, mmGRBM_SOFT_RESET);
	udelay(50);
	/* a request of the ring's own reset that could not be carried out. It outlives this reset (0x4 on a real Cezanne, 2026-12-27), and the next program's work hung */
	v = RREG32_SOC15(GC, 0, mmCP_VMID_RESET);
	if (v != 0) {
		printf("AnathemaRadeon: CP_VMID_RESET still asks for %#x, taken back\n", v);
		WREG32_SOC15(GC, 0, mmCP_VMID_RESET, 0);
	}
	after = active(adev);
	mutex_lock(&adev->srbm_mutex);
	for (i = 0; i < adev->gfx.num_compute_rings; i++)
		give_up(adev, &adev->gfx.compute_ring[i]);
	give_up(adev, &adev->gfx.kiq[0].ring);
	soc15_grbm_select(adev, 0, 0, 0, 0, 0);
	mutex_unlock(&adev->srbm_mutex);
	printf("AnathemaRadeon: compute queues active: %#llx, after the reset %#llx, given up by hand: left %#llx\n",
	    (unsigned long long)before, (unsigned long long)after, (unsigned long long)active(adev));
	now[0] = RREG32_SOC15(GC, 0, mmCP_CPC_IC_BASE_LO), now[1] = RREG32_SOC15(GC, 0, mmCP_CPC_IC_BASE_HI), now[2] = RREG32_SOC15(GC, 0, mmCP_CPC_IC_BASE_CNTL);
	printf("AnathemaRadeon: after it: GRBM_STATUS %#x, STATUS2 %#x; the compute firmware's place %s (%#x %#x %#x, before %#x %#x %#x)\n",
	    RREG32_SOC15(GC, 0, mmGRBM_STATUS), RREG32_SOC15(GC, 0, mmGRBM_STATUS2), memcmp(ic, now, sizeof(ic)) == 0 ? "is as it was" : "CHANGED",
	    now[0], now[1], now[2], ic[0], ic[1], ic[2]);
	r = gfx->version->funcs->resume(gfx);	/* golden registers, RLC, the kernel's queue, graphics, compute; each ring tested */
	if (r != 0)
		return (r);
	for (i = 0; i < adev->num_rings; i++)
		if (user_ring(adev->rings[i]) && !adev->rings[i]->sched.ready)
			return (-EIO);
	if (!adev->gfx.kiq[0].ring.sched.ready)
		return (-EIO);
	amdgpu_irq_gpu_reset_resume_helper(adev);	/* the reset cleared the processors' interrupt enables */
	return (0);
}

/* A ring works through its jobs one after the other, and a job of another program waits for the fence before it (need_pipe_sync in
 * amdgpu_ib_schedule): what stands behind a job of the guilty program that has not ended has not begun either, and can run again */
static void
keep_behind(struct amdgpu_ring *ring, u32 pasid, struct drm_sched_job **keep, int max)
{
	struct drm_sched_job *j;
	int n = 0, behind = 0;

	list_for_each_entry(j, &ring->sched.pending_list, list) {
		struct amdgpu_job *job = to_amdgpu_job(j);
		struct dma_fence *old, __rcu **slot;

		if (job->pasid == pasid) {
			behind = 1;
			continue;
		}
		if (!behind || n == max || job->gang_submit != NULL || dma_fence_is_signaled(&job->hw_fence) || xkpi_is_out(job->pasid))
			continue;
		/* out of the ring's table, or the end of all fences below would end this one too (amdgpu_fence_driver_clear_job_fences) */
		slot = &ring->fence_drv.fences[job->hw_fence.seqno & ring->fence_drv.num_fences_mask];
		old = rcu_dereference_protected(*slot, 1);
		if (old != &job->hw_fence)
			continue;
		RCU_INIT_POINTER(*slot, NULL);
		dma_fence_put(old);
		keep[n++] = j;
	}
}

/* as drm_sched_resubmit_jobs, for these only. 1: it is on the ring again */
static int
run_again(struct amdgpu_ring *ring, struct drm_sched_job *j)
{
	struct amdgpu_job *job = to_amdgpu_job(j);
	struct dma_fence *f;
	int i;

	/* amdgpu_fence_emit takes the job's own fence for a struct amdgpu_fence and writes the time into its start_timestamp, which it hasn't got:
	 * that lands on these two. Nobody reads them after the first run, but in a second one a bit of the time said "was preempted", and the
	 * packets were copied from a save area that isn't there */
	job->preemption_status = job->preamble_status = 0;
	for (i = 0; i < job->num_ibs; i++)
		if (job->ibs[i].flags & AMDGPU_IB_FLAG_PREAMBLE)
			job->preamble_status |= AMDGPU_PREAMBLE_IB_PRESENT;
	f = ring->sched.ops->run_job(j);
	if (IS_ERR_OR_NULL(f)) {
		if (IS_ERR(f))
			dma_fence_set_error(&j->s_fence->finished, PTR_ERR(f));
		return (0);
	}
	j->s_fence->parent = dma_fence_get(f);
	dma_fence_put(f);
	return (1);
}

/* After a reset, between drm_sched_stop and drm_sched_start: what was on the ring ends with an error, but for the jobs of others that stood behind one of
 * pasid's; those run again. Returns how many */
int
xkpi_ring_restart(struct amdgpu_ring *ring, u32 pasid)
{
	struct drm_sched_job *keep[8] = { NULL };	/* two are on a ring at most (amdgpu_sched_hw_submission) */
	int k, n = 0;

	keep_behind(ring, pasid, keep, ARRAY_SIZE(keep));
	amdgpu_fence_driver_force_completion(ring);
	xkpi_fault_done(ring);		/* before the next job runs: it may be refused as well */
	ring->current_ctx = 0;		/* nobody's state is there any more */
	for (k = 0; k < ARRAY_SIZE(keep) && keep[k] != NULL; k++)
		n += run_again(ring, keep[k]);
	return (n);
}

/* Called with the hung ring's scheduler stopped and its job, bad, off the list. 0: the block works again, the guilty program's jobs have ended with
 * an error, those of others go on or say that they are lost. Time-outs run one at a time (reset_domain->wq), so this does, too. */
int xkpi_block_resets;

int
xkpi_block_reset(struct amdgpu_device *adev, struct amdgpu_job *bad, u32 pasid)
{
	struct amdgpu_ring *hung = to_amdgpu_ring(bad->base.sched), *r;
	struct amdgpu_ip_block *gfx = amdgpu_device_ip_get_ip_block(adev, AMD_IP_BLOCK_TYPE_GFX);
	uint64_t t0 = xb_uptime_ns();
	static unsigned int count;
	int i, n, ret, lost = 0, again = 0;

	if (xkpi_chip->gc != XKPI_GC9 || gfx == NULL || gfx->version->funcs->resume == NULL)
		return (-EOPNOTSUPP);
	for (i = 0; i < adev->num_rings; i++)
		if (user_ring(adev->rings[i]))
			drm_sched_wqueue_stop(&adev->rings[i]->sched);
	/* what is on the other queues gets half a second to end */
	while ((n = others(adev, hung, bad, pasid)) != 0 && xb_uptime_ns() - t0 < 500000000ull)
		xb_sleep_ns(1000000);
	for (i = 0; n != 0 && i < adev->num_rings; i++)
		if (user_ring(adev->rings[i]) && adev->rings[i] != hung && amdgpu_fence_count_emitted(adev->rings[i]) != 0)
			xkpi_standing(adev->rings[i]);

	sx_xlock(&kiq_lock);
	WRITE_ONCE(resetter, curthread);
	atomic_set(&adev->reset_domain->in_gpu_reset, 1);	/* the queues' descriptors come from their copies then (gfx_v9_0_kiq_init_queue) */
	ret = registers(adev, gfx);
	atomic_set(&adev->reset_domain->in_gpu_reset, 0);
	xkpi_block_resets++;					/* one at a time: kiq_lock */
	atomic_inc(&adev->gpu_reset_counter);			/* every address space is set up anew at its next job */
	for (i = 0; i < 16; i++)
		amdgpu_gmc_flush_gpu_tlb(adev, i, AMDGPU_GFXHUB(0), 0);
	WRITE_ONCE(resetter, NULL);
	sx_xunlock(&kiq_lock);
	if (ret != 0) {
		printf("AnathemaRadeon: the reset of the graphics block failed: %d\n", ret);
		return (ret);
	}

	for (i = 0; i < adev->num_rings; i++) {
		r = adev->rings[i];
		if (!user_ring(r))
			continue;
		drm_sched_stop(&r->sched, r == hung ? &bad->base : NULL);
		again += xkpi_ring_restart(r, pasid);
	}
	for (i = 0; i < adev->num_rings; i++) {
		struct drm_sched_job *j;

		if (!user_ring(adev->rings[i]))
			continue;
		list_for_each_entry(j, &adev->rings[i]->sched.pending_list, list)
			lost += j->s_fence->parent == NULL && to_amdgpu_job(j)->pasid != pasid;
		drm_sched_start(&adev->rings[i]->sched, 0);
	}
	printf("AnathemaRadeon: the graphics block was reset (%u since the start) and works again after %llu ms; of other programs' jobs %d run again, "
	    "%d are lost\n", ++count, (unsigned long long)((xb_uptime_ns() - t0) / 1000000), again, lost);
	return (0);
}
