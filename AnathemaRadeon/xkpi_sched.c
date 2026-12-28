/* SPDX-License-Identifier: MIT */
/* Around the job scheduler (drm/scheduler, amdgpu_job.c): a fault in how it takes a context down, and what happens to a job that never ends. It
 * costs the program that sent it its connection. The steps are amdgpu's: end the shader's waves, then reset the queue; then ours, the reset
 * of the graphics block (xkpi_block.c). A reset of the whole GPU isn't tried (xkpi_amdgpu.c, no_chip_reset): then the GPU is given up,
 * and says so. */
#include "amdgpu.h"
#include "amdgpu_ctx.h"
#include "amdgpu_job.h"
#include "amdgpu_reset.h"
#include "amdgpu_ring.h"
#include "amdgpu_vm.h"
#include <drm/gpu_scheduler.h>
#include <linux/workqueue.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/taskqueue.h>
#include "xb/xb.h"
#include "xkpi_apps.h"
#include "xkpi_chip.h"

/* sched_entity.c: the queue of a context that is being torn down must not come back into the scheduler's tree. drm_sched_entity_pop_job puts it
 * there when another job waits behind the one it took, also when drm_sched_entity_kill took the queue out at that moment; the tree
 * would then hold freed memory. Both hold the entity's lock. */
void xkpi_rq_update_fifo(struct drm_sched_entity *entity, struct drm_sched_rq *rq, ktime_t ts);
void
xkpi_rq_update_fifo(struct drm_sched_entity *entity, struct drm_sched_rq *rq, ktime_t ts)
{
	if (!entity->stopped)
		drm_sched_rq_update_fifo_locked(entity, rq, ts);
}

/* amdgpu_ids.c, instead of the inline function in amdgpu_vm.h (own/tlb_seq.h). That one takes the lock of the address space's last fence after it has let go of the
 * fence, because "the lock is static after initially setting it up". A scheduler's fence has its lock inside itself, so with a program that
 * changes its address space while the scheduler begins a job of its, the lock was in memory given back. Here the fence is held. */
uint64_t
xkpi_vm_tlb_seq(struct amdgpu_vm *vm)
{
	struct dma_fence *f;
	unsigned long flags;

	for (;;) {
		rcu_read_lock();
		f = dma_fence_get_rcu(READ_ONCE(vm->last_tlb_flush));
		rcu_read_unlock();
		if (f != NULL)
			break;
		cond_resched();		/* amdgpu_vm.c puts the old one first, then writes the new one */
	}
	/* whoever signals the fence just now has counted the sequence up when the lock is free again */
	spin_lock_irqsave(f->lock, flags);
	spin_unlock_irqrestore(f->lock, flags);
	dma_fence_put(f);
	return (atomic64_read(&vm->tlb_seq));
}

/* amdgpu_ctx.c, amdgpu_vm.c: drm_sched_entity_fini takes the callback off the fence the queue waits for. When that fence is signalled at the same moment, its
 * callback lets go of it in between, and the lock taken is in memory given back. A fence's memory goes back after a grace period, so it
 * stays while we read (readers may sleep here, lkpi/lx_rcu.c); the callback runs under the fence's lock, and has cleared the pointer when that is free */
void xkpi_entity_fini(struct drm_sched_entity *entity);
void
xkpi_entity_fini(struct drm_sched_entity *entity)
{
	rcu_read_lock();
	drm_sched_entity_fini(entity);
	rcu_read_unlock();
}

void xkpi_entity_destroy(struct drm_sched_entity *entity);
void
xkpi_entity_destroy(struct drm_sched_entity *entity)
{
	rcu_read_lock();
	drm_sched_entity_destroy(entity);
	rcu_read_unlock();
}

/* The kernel's own queue (KIQ) takes packets from several threads, each under its ring_lock. Only its test writes without the lock after a queue's
 * reset (gfx_v9_0_reset_kcq and _kgq, amdgpu_gfx_disable_kcq); with an invalidation of the TLB at the same time the write pointer went
 * backwards. amdgpu_gfx.c calls the test with the lock held in other places. */
static const struct amdgpu_ring_funcs *kiq_funcs;

static int
kiq_test(struct amdgpu_ring *ring)
{
	struct amdgpu_kiq *kiq = container_of(ring, struct amdgpu_kiq, ring);
	unsigned long f;
	int r;

	if (mtx_owned(&kiq->ring_lock))
		return (kiq_funcs->test_ring(ring));
	spin_lock_irqsave(&kiq->ring_lock, f);
	r = kiq_funcs->test_ring(ring);
	spin_unlock_irqrestore(&kiq->ring_lock, f);
	return (r);
}

/* at the stage gate, when amdgpu has made its rings */
void xkpi_kiq_setup(struct amdgpu_device *adev);
void
xkpi_kiq_setup(struct amdgpu_device *adev)
{
	static struct amdgpu_ring_funcs f;
	struct amdgpu_ring *ring = &adev->gfx.kiq[0].ring;

	if (ring->funcs == NULL || ring->funcs == &f || ring->funcs->test_ring == NULL)
		return;
	kiq_funcs = ring->funcs;
	f = *kiq_funcs;
	f.test_ring = kiq_test;
	ring->funcs = &f;
}

/* ---- jobs that don't end ---- */

static int lost;
int xkpi_gpu_is_lost(void) { return (READ_ONCE(lost)); }

/* whose job, by its address space: 0 nobody's we know, 1 a program's, 2 one's that is out or closing. *pid for the log */
static int
whose(u32 pasid, int mark, int *pid, int *system)
{
	struct xkpi_app *a;
	unsigned long f;
	int r = 0;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	list_for_each_entry(a, &xkpi_apps, link) {
		if (a->fpriv == NULL || pasid != a->fpriv->vm.pasid)	/* job->vm is gone once it has a VMID */
			continue;
		r = a->out || a->closing ? 2 : 1;
		*pid = a->pid;
		*system = a->system;
		if (mark && !a->out && !a->closing && !a->system) {
			a->out = 1;
			xkpi_struck(a->pid, 1);
		}
		break;
	}
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	return (r);
}

int
xkpi_is_out(u32 pasid)
{
	int pid, system;

	return (whose(pasid, 0, &pid, &system) == 2);
}

/* every context of the connection: what waits in its queues is dropped (sched_entity.c), and amdgpu_cs takes nothing more */
static void
mark_guilty(struct amdgpu_fpriv *fpriv)
{
	struct amdgpu_ctx *ctx;
	uint32_t id;

	mutex_lock(&fpriv->ctx_mgr.lock);
	idr_for_each_entry(&fpriv->ctx_mgr.ctx_handles, ctx, id)
		atomic_set(&ctx->guilty, 1);
	mutex_unlock(&fpriv->ctx_mgr.lock);
}

/* Waits until w is not running and not queued. linuxkpi's flush_work looks at w's state, which says idle while w still runs when somebody set
 * and cancelled its timer meanwhile, as the scheduler does with work_tdr. And taskqueue_drain of w alone is never woken when somebody
 * cancels w while it waits: a program's exit then stood for good. So everything queued before is waited for, w with it */
static void
settle(struct work_struct *w)
{
	struct workqueue_struct *q = READ_ONCE(w->work_queue);

	if (q != NULL)
		flush_workqueue(q);
}

/* what is known about the jobs of a connection that do not come back, for the log */
static void
describe(struct amdgpu_device *adev, u32 pasid)
{
	int i;

	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *ring = adev->rings[i];
		struct drm_sched_job *j;

		if (ring == NULL || ring->no_scheduler)
			continue;
		spin_lock(&ring->sched.job_list_lock);
		list_for_each_entry(j, &ring->sched.pending_list, list) {
			struct amdgpu_job *job = to_amdgpu_job(j);
			struct dma_fence *p = j->s_fence->parent;

			if (job->pasid != pasid)
				continue;
			printf("AnathemaRadeon: %s: job %u (VMID %u): fence flags %#lx, hardware's %#lx, error %d, runs %d; ring done %u of %u, seen %u; "
			    "queue %d, credits %d, work states run %d free %d time-out %d\n", ring->name, (u32)job->hw_fence.seqno, job->vmid,
			    j->s_fence->finished.flags, p != NULL ? p->flags : 0, j->s_fence->finished.error, job->job_run_counter,
			    le32_to_cpu(READ_ONCE(*ring->fence_drv.cpu_addr)), ring->fence_drv.sync_seq, atomic_read(&ring->fence_drv.last_seq),
			    READ_ONCE(ring->sched.pause_submit), atomic_read(&ring->sched.credit_count), atomic_read(&ring->sched.work_run_job.state),
			    atomic_read(&ring->sched.work_free_job.state), atomic_read(&ring->sched.work_tdr.work.state));
		}
		spin_unlock(&ring->sched.job_list_lock);
	}
}

static struct amdgpu_device *the_dev;
static unsigned long stopped;		/* a bit for each ring: amdgpu put the job back itself (drm_sched_stop) */
static uint64_t called_at[AMDGPU_MAX_RINGS];	/* when the time-out was last called for */
static u32 guilty;			/* the address space the time-out under way is about */
static void kill_scan(struct work_struct *w);
static DECLARE_DELAYED_WORK(kill_work, kill_scan);

static void
call(struct amdgpu_ring *ring)
{
	WRITE_ONCE(called_at[ring->idx], xb_uptime_ns());
	drm_sched_fault(&ring->sched);
}

/* 1: the job's time has not run out, somebody called. A call always sets the scheduler's timer back to the full time, so a real end of it comes that much later than the last
 * call, and than the job itself. A mark that the time-out takes away was not enough: of two calls close together the second had none, and
 * cost a program its connection whose job had only just begun. */
static int
was_called(struct amdgpu_ring *ring, struct drm_sched_job *s_job)
{
	uint64_t full = ring->sched.timeout == MAX_SCHEDULE_TIMEOUT ? 5000 : jiffies_to_msecs(ring->sched.timeout);
	uint64_t t = READ_ONCE(called_at[ring->idx]);

	full = full * 900000;		/* nine tenths, in ns */
	if (t != 0 && xb_uptime_ns() - t < full)
		return (1);
	return (t != 0 && test_bit(DMA_FENCE_FLAG_TIMESTAMP_BIT, &s_job->s_fence->scheduled.flags) &&
	    ktime_to_ns(ktime_sub(ktime_get(), s_job->s_fence->scheduled.timestamp)) < (int64_t)full);
}

/* The ring stands at something the chip refuses (xkpi_block.c, the interrupt's own report). amdgpu calls the time-out once then, and that call
 * gets lost when the job before the refused one ends at the same moment: the scheduler sets its timer back to the full time for the next
 * job, and everybody waited five seconds. So the scan calls as long as the report stands. */
void
xkpi_fault_call(struct amdgpu_ring *ring)
{
	the_dev = ring->adev;
	WRITE_ONCE(called_at[ring->idx], xb_uptime_ns());	/* amdgpu calls next */
	schedule_delayed_work(&kill_work, msecs_to_jiffies(1));
}

void xkpi_settle(struct work_struct *w) { settle(w); }

/* everything the ring was given has ended. The scheduler's list doesn't tell: the first job is off it while the time-out looks at it */
static int
at_its_end(struct amdgpu_ring *ring)
{
	amdgpu_fence_process(ring);
	return ((uint32_t)atomic_read(&ring->fence_drv.last_seq) == READ_ONCE(ring->fence_drv.sync_seq));
}

int xkpi_ring_empty(struct amdgpu_ring *ring) { return (at_its_end(ring)); }

/* the first job of each ring, when its program is out or closing: no need to wait for its time-out. Returns how many there are */
static int
kill_heads(struct amdgpu_device *adev)
{
	int i, n = 0, pid, system;
	u32 by;

	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *ring = adev->rings[i];
		struct drm_sched_job *j;
		int kill = 0;

		if (ring == NULL || ring->no_scheduler || !ring->sched.ready ||
		    (ring->funcs->type != AMDGPU_RING_TYPE_GFX && ring->funcs->type != AMDGPU_RING_TYPE_COMPUTE))
			continue;
		spin_lock(&ring->sched.job_list_lock);
		j = list_first_entry_or_null(&ring->sched.pending_list, struct drm_sched_job, list);
		if (xkpi_fault_of(ring, &by)) {
			spin_unlock(&ring->sched.job_list_lock);
			if (at_its_end(ring)) {
				xkpi_fault_done(ring);
				continue;
			}
			call(ring);
			n++;
			continue;
		}
		if (j != NULL && !dma_fence_is_signaled(&j->s_fence->finished))
			kill = whose(to_amdgpu_job(j)->pasid, 0, &pid, &system) == 2;
		spin_unlock(&ring->sched.job_list_lock);
		if (kill) {
			/* again at each scan: a job that starts or ends sets the scheduler's timer back to the full time */
			n++;
			call(ring);
		}
	}
	return (n);
}

static void
kill_scan(struct work_struct *w)
{
	static int scans;

	if (the_dev == NULL || lost)
		return;
	if (kill_heads(the_dev) != 0) {
		schedule_delayed_work(&kill_work, msecs_to_jiffies(scans < 20 ? 2 : 20));
		scans++;
		return;
	}
	scans = 0;
}

/* back on the scheduler's list: a job that did end is freed from there, and one we leave alone goes on (its first lines take it off) */
static void
put_back(struct drm_sched_job *s_job)
{
	struct drm_gpu_scheduler *sched = s_job->sched;

	spin_lock(&sched->job_list_lock);
	list_add(&s_job->list, &sched->pending_list);
	spin_unlock(&sched->job_list_lock);
	queue_work(sched->submit_wq, &sched->work_free_job);
}

/* is a job of this address space still on the ring? */
static int
has_job(struct amdgpu_ring *ring, u32 pasid)
{
	struct drm_sched_job *j;
	int r = 0;

	spin_lock(&ring->sched.job_list_lock);
	list_for_each_entry(j, &ring->sched.pending_list, list)
		r |= to_amdgpu_job(j)->pasid == pasid && !dma_fence_is_signaled(&j->s_fence->finished);
	spin_unlock(&ring->sched.job_list_lock);
	return (r);
}

int xkpi_ended_left, xkpi_ended_hung;

static enum drm_gpu_sched_stat
job_timedout(struct drm_sched_job *s_job)
{
	struct amdgpu_ring *ring = to_amdgpu_ring(s_job->sched);
	struct amdgpu_job *job = to_amdgpu_job(s_job);
	enum drm_gpu_sched_stat r;
	struct xkpi_app *a;
	struct amdgpu_fpriv *fpriv = NULL;
	struct dma_fence *parent;
	unsigned long f;
	int called = was_called(ring, s_job), pid = 0, system = 0, who;
	u32 pasid = job->pasid, by = 0;
	int refused = xkpi_fault_of(ring, &by);
	int64_t ran = -1;
	uint64_t t1;

	parent = s_job->s_fence->parent;
	/* a refusal whose program has nothing on the ring any more: the ring got over it. This job is off the list, so it is asked separately */
	if (refused && by != 0 && by != pasid && !has_job(ring, by)) {
		xkpi_fault_done(ring);
		refused = 0;
	}
	/* It has ended by now, and only waits to be freed. A second look at it would blame somebody for nothing, and keep it from being freed: the
	 * kill scan sees the job behind it as the first one meanwhile, and calls again. */
	if (dma_fence_is_signaled(&s_job->s_fence->finished) || (parent != NULL && dma_fence_is_signaled(parent))) {
		if (refused && (by == 0 || !has_job(ring, by)))
			xkpi_fault_done(ring);
		put_back(s_job);
		return (DRM_GPU_SCHED_STAT_NOMINAL);
	}
	/* The chip refused something, and says whose. If that isn't this job, this one was begun before and may still end */
	if (refused && by != 0 && by != pasid) {
		uint64_t t0 = xb_uptime_ns();

		while (xb_uptime_ns() - t0 < 500000000ull && !(parent != NULL && dma_fence_is_signaled(parent))) {
			amdgpu_fence_process(ring);
			xb_sleep_ns(1000000);
		}
		if (parent != NULL && dma_fence_is_signaled(parent)) {
			put_back(s_job);	/* the scan calls for the next one */
			return (DRM_GPU_SCHED_STAT_NOMINAL);
		}
		pasid = by;
	}
	who = whose(pasid, !called || refused, &pid, &system);
	/* called for a job that ended meanwhile, and this is the next one, of somebody else */
	if (called && who != 2 && !refused) {
		put_back(s_job);
		return (DRM_GPU_SCHED_STAT_NOMINAL);
	}
	if (who == 1 && !system) {
		printf("AnathemaRadeon: a job of process %d on %s has not ended in time: the program's connection is out\n", pid, ring->name);
		spin_lock_irqsave(&xkpi_apps_lock, f);
		list_for_each_entry(a, &xkpi_apps, link)
			if (a->fpriv != NULL && pasid == a->fpriv->vm.pasid && !a->closing) {
				fpriv = a->fpriv;
				a->busy++;
				break;
			}
		spin_unlock_irqrestore(&xkpi_apps_lock, f);
		if (fpriv != NULL) {
			mark_guilty(fpriv);
			spin_lock_irqsave(&xkpi_apps_lock, f);
			a->busy--;
			spin_unlock_irqrestore(&xkpi_apps_lock, f);
		}
	}
	clear_bit(ring->idx, &stopped);
	guilty = pasid;
	if (!refused)
		xkpi_standing(ring);
	/* before the job may be freed. s_job is the program's own only when the ring didn't refuse somebody else's */
	if (pasid == job->pasid && test_bit(DMA_FENCE_FLAG_TIMESTAMP_BIT, &s_job->s_fence->scheduled.flags))
		ran = ktime_to_ms(ktime_sub(ktime_get(), s_job->s_fence->scheduled.timestamp));
	t1 = xb_uptime_ns();
	r = amdgpu_sched_ops.timedout_job(s_job);
	__sync_fetch_and_add(who == 2 ? &xkpi_ended_left : &xkpi_ended_hung, 1);
	/* amdgpu says "timeout" to each of these. Most are none: a program was closed with work under way, and only its own work ends */
	printf("AnathemaRadeon: %s: %s %d%s, begun %lld ms ago, ended by the driver in %llu ms\n", ring->name,
	    who == 2 ? "work left behind by process" : who == 1 ? "a job that hung, of process" : "a job of nobody known, process", pid,
	    system ? " (the system's)" : "", (long long)ran, (unsigned long long)((xb_uptime_ns() - t1) / 1000000));
	/* After a queue's reset the scheduler has the job again, and may have freed it by now. After the end of its waves, and when nothing
	 * helped, amdgpu leaves it off the list, and nobody would free it */
	if (!test_bit(ring->idx, &stopped))
		put_back(s_job);
	the_dev = ring->adev;
	schedule_delayed_work(&kill_work, msecs_to_jiffies(1));	/* its next one may be first in line now */
	return (r);
}

/* The graphics ring's reset (CP_VMID_RESET). On a real Cezanne (2026-12-27) it frees the ring from a job that waits for ever, but passes over
 * everything behind that job as well, whoever it belongs to. gfx_v9_0_reset_kgq then writes the number of the newest job as done, and so
 * another program was told that its picture was drawn when nothing had run. That number goes to a place of its own here: the ring's own says
 * what has really ended, and xkpi_ring_done lets the rest run again. If the ring doesn't come back (a tenth of a second, its test), nobody
 * behind is to blame: the block's reset is next, and takes the request back that still stands in the register. */
static const struct amdgpu_ring_funcs *gfx_funcs;

static int
gfx_reset(struct amdgpu_ring *ring, unsigned int vmid)
{
	u64 own = ring->fence_drv.gpu_addr;
	int r;
	u32 pasid, wb;

	if (xkpi_fault_of(ring, &pasid))	/* CP_VMID_RESET doesn't free the processor from that: seen on a real Cezanne */
		return (-EIO);
	if (amdgpu_device_wb_get(ring->adev, &wb) != 0)
		return (-ENOMEM);
	ring->fence_drv.gpu_addr = ring->adev->wb.gpu_addr + wb * 4;	/* the scheduler stands still: nobody else writes fences to this ring */
	r = gfx_funcs->reset(ring, vmid);
	ring->fence_drv.gpu_addr = own;
	amdgpu_device_wb_free(ring->adev, wb);
	return (r);
}

/* A chip that was given up has no translations worth emptying, and may not answer: each try is 10 s of waiting, and a program that is closed
 * makes nine. Whatever the chip still reaches by old ones is kept (xkpi_keep_pages) */
static const struct amdgpu_gmc_funcs *gmc_funcs;

static void
flush_tlb(struct amdgpu_device *adev, uint32_t vmid, uint32_t vmhub, uint32_t type)
{
	if (!READ_ONCE(lost))
		gmc_funcs->flush_gpu_tlb(adev, vmid, vmhub, type);
}

static void
flush_tlb_pasid(struct amdgpu_device *adev, uint16_t pasid, uint32_t type, bool all_hub, uint32_t inst)
{
	if (!READ_ONCE(lost))
		gmc_funcs->flush_gpu_tlb_pasid(adev, pasid, type, all_hub, inst);
}

/* at the stage gate, too */
void xkpi_ring_setup(struct amdgpu_device *adev);
void
xkpi_ring_setup(struct amdgpu_device *adev)
{
	static struct amdgpu_ring_funcs f;
	static struct amdgpu_gmc_funcs g;
	struct amdgpu_ring *ring = &adev->gfx.gfx_ring[0];

	if (xkpi_chip->gc != XKPI_GC9 || ring->funcs == NULL || ring->funcs == &f || ring->funcs->reset == NULL)
		return;
	gfx_funcs = ring->funcs;
	f = *gfx_funcs;
	f.reset = gfx_reset;
	ring->funcs = &f;
	gmc_funcs = adev->gmc.gmc_funcs;
	g = *gmc_funcs;
	g.flush_gpu_tlb = flush_tlb;
	g.flush_gpu_tlb_pasid = flush_tlb_pasid;
	adev->gmc.gmc_funcs = &g;
}

/* amdgpu_device.c takes this table for its schedulers */
struct drm_sched_backend_ops xkpi_sched_ops;
void xkpi_sched_ops_setup(void);
void
xkpi_sched_ops_setup(void)
{
	xkpi_sched_ops = amdgpu_sched_ops;
	xkpi_sched_ops.timedout_job = job_timedout;
}

extern int xkpi_keep_pages;	/* lkpi/lx_page.c */
extern void *xkpi_xb;		/* xkpi_amdgpu.c */

/* The GPU is given up: the way in for programs shuts, everything under way ends with an error, and since the shader may still run, no page
 * goes back to macOS. The desktop goes over to software drawing: WindowServer ends over the errors, and the next one must not find this
 * card again. */
void
xkpi_end(struct amdgpu_device *adev, const char *why)
{
	int i;

	if (xchg(&lost, 1) != 0)
		return;
	xkpi_keep_pages = 1;
	adev->gfx.kiq[0].ring.sched.ready = false;	/* else the flushes go to its ring without asking flush_tlb */
	xkpi_gate_shut();
	xb_pci_lost(xkpi_xb, why);	/* before a job ends with an error */
	printf("AnathemaRadeon: THE GPU IS GIVEN UP: %s. The whole GPU is not reset on this chip. Programs can't use it until the PC restarts\n", why);
	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *ring = adev->rings[i];

		if (ring != NULL && ring->fence_drv.initialized && !ring->no_scheduler) {
			drm_sched_wqueue_stop(&ring->sched);
			ring->sched.ready = false;
			amdgpu_fence_driver_force_completion(ring);
			drm_sched_wqueue_start(&ring->sched);
		}
	}
}

/* amdgpu_job.c, when neither step helped: amdgpu would reset the whole GPU now. It isn't tried, so nobody may take it for done */
int xkpi_gpu_lost(struct amdgpu_device *adev, struct amdgpu_job *job, struct amdgpu_reset_context *ctx);
int
xkpi_gpu_lost(struct amdgpu_device *adev, struct amdgpu_job *job, struct amdgpu_reset_context *ctx)
{
	const u32 ring = to_amdgpu_ring(job->base.sched)->idx;	/* asked now: after the reset the scheduler runs again, and may free the job */

	if (!READ_ONCE(lost) && xkpi_block_reset(adev, job, guilty) == 0) {
		set_bit(ring, &stopped);
		return (0);
	}
	xkpi_end(adev, "the graphics part of the Radeon hung and could not be freed");
	return (-EIO);
}

static int
on_rings(struct amdgpu_device *adev, u32 pasid)
{
	int i, n = 0;

	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *ring = adev->rings[i];
		struct drm_sched_job *j;

		if (ring == NULL || ring->no_scheduler)
			continue;
		spin_lock(&ring->sched.job_list_lock);
		list_for_each_entry(j, &ring->sched.pending_list, list)
			n += to_amdgpu_job(j)->pasid == pasid && !dma_fence_is_signaled(&j->s_fence->finished);
		spin_unlock(&ring->sched.job_list_lock);
	}
	return (n);
}

/* no time-out looks at the connection any more, and none will */
static int
let_go(struct xkpi_app *a)
{
	unsigned long f;
	int free;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	free = a->busy == 0;
	if (free)
		a->fpriv = NULL;
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	return (free);
}

/* Ends what the connection has under way, so that the others needn't wait for a program that is gone: jobs that finish by themselves get
 * 200 ms, the rest is stopped as after a hang. Returns with none of its jobs on a ring, or after three seconds with the GPU stuck. */
void
xkpi_app_close(struct amdgpu_device *adev, struct xkpi_app *a)
{
	uint64_t t0 = xb_uptime_ns(), t;
	unsigned long f;
	int i, n, marked = 0;

	for (;;) {
		n = on_rings(adev, a->fpriv->vm.pasid);
		if (n == 0) {	/* one on its way to the ring is on no list, nor is one whose time ran out while that is dealt with */
			for (i = 0; i < adev->num_rings; i++)
				if (adev->rings[i] != NULL && !adev->rings[i]->no_scheduler) {
					settle(&adev->rings[i]->sched.work_run_job);
					settle(&adev->rings[i]->sched.work_tdr.work);
				}
			n = on_rings(adev, a->fpriv->vm.pasid);
		}
		t = xb_uptime_ns() - t0;
		if (marked == 0 && (n == 0 || t > 200000000ull || a->out)) {
			spin_lock_irqsave(&xkpi_apps_lock, f);
			a->closing = 1;
			spin_unlock_irqrestore(&xkpi_apps_lock, f);
			mark_guilty(a->fpriv);
			the_dev = adev;
			schedule_delayed_work(&kill_work, 0);
			marked = 1;
		} else if (marked && (n == 0 || lost || t > 3000000000ull)) {
			if (n != 0 && !lost)
				describe(adev, a->fpriv->vm.pasid);
			if (!let_go(a))
				goto again;
			if (n != 0 && !lost)
				printf("AnathemaRadeon: %d jobs of process %d are still on the chip after three seconds\n", n, a->pid);
			break;
		}
again:
		xb_sleep_ns(1000000);
	}
}

/* amdgpu_job.c, after a queue's reset and before it gives up what was on the ring. What the graphics ring did end by then counts (gfx_reset).
 * On both kinds another program's job behind the guilty one has not begun, and runs again. */
void xkpi_sched_stop(struct drm_gpu_scheduler *sched, struct drm_sched_job *bad);
void
xkpi_sched_stop(struct drm_gpu_scheduler *sched, struct drm_sched_job *bad)
{
	struct amdgpu_ring *ring = to_amdgpu_ring(sched);

	if (xkpi_chip->gc == XKPI_GC9 && ring->funcs->type == AMDGPU_RING_TYPE_GFX)
		amdgpu_fence_process(ring);
	set_bit(ring->idx, &stopped);
	drm_sched_stop(sched, bad);
}

void xkpi_ring_done(struct amdgpu_ring *ring);
void
xkpi_ring_done(struct amdgpu_ring *ring)
{
	int n;

	if (xkpi_chip->gc != XKPI_GC9) {
		amdgpu_fence_driver_force_completion(ring);
		return;
	}
	n = xkpi_ring_restart(ring, guilty);
	if (n != 0)
		printf("AnathemaRadeon: %s: %d jobs of other programs run again after the queue's reset\n", ring->name, n);
}

/* amdgpu_cs.c: the copy engine of the Vega APUs has no reset of its own, so a program that hangs it takes the GPU from everybody. Programs
 * don't need it: they copy with the graphics and compute queues, and the driver keeps the engine for page tables and moves. */
int xkpi_ctx_get_entity(struct amdgpu_ctx *ctx, u32 hw_ip, u32 instance, u32 ring, struct drm_sched_entity **entity);
int
xkpi_ctx_get_entity(struct amdgpu_ctx *ctx, u32 hw_ip, u32 instance, u32 ring, struct drm_sched_entity **entity)
{
	if (xkpi_chip->gc == XKPI_GC9 && hw_ip != AMDGPU_HW_IP_GFX && hw_ip != AMDGPU_HW_IP_COMPUTE)
		return (-EINVAL);
	return (amdgpu_ctx_get_entity(ctx, hw_ip, instance, ring, entity));
}

/* amdgpu_ctx.c and amdgpu_job.c: a context takes no more jobs after one of them failed. Not when it was lost with somebody else's on a
 * compute queue: that program has been told, and goes on. */
int xkpi_entity_error(struct drm_sched_entity *entity);
int
xkpi_entity_error(struct drm_sched_entity *entity)
{
	int r = drm_sched_entity_error(entity);

	if (xkpi_chip->gc == XKPI_GC9 && r == -ECANCELED && entity->guilty != NULL && !atomic_read(entity->guilty) && !lost)
		return (0);
	return (r);
}
