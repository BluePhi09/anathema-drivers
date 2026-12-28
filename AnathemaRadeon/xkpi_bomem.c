/* SPDX-License-Identifier: MIT */
/* The system memory of amdgpu's buffers: each buffer's is one allocation of XNU's, never pages from TTM's pool (build.py RENAMES sends amdgpu_ttm.c
 * here). xkpi_gate.c maps it into a program through the descriptor that owns it, so a mapping the program makes for itself keeps its own memory
 * alive, and what is given back goes to macOS at once instead of lying in the pool, where the next program would get it. */
#include "amdgpu.h"
#include "amdgpu_gmc.h"
#include "amdgpu_vm.h"
#include <drm/ttm/ttm_device.h>
#include <drm/ttm/ttm_pool.h>
#include <drm/ttm/ttm_tt.h>
#include <linux/dma-fence.h>
#include <linux/dma-mapping.h>
#include <linux/dma-resv.h>
#include <linux/workqueue.h>
#include "lkpi/xkpi_buffer.h"
#include "xkpi_apps.h"

int xkpi_vm_setup(struct amdgpu_vm *vm);	/* xkpi_gate.c calls it */

int xkpi_tt_alloc(struct ttm_pool *pool, struct ttm_tt *tt, struct ttm_operation_ctx *ctx);
int
xkpi_tt_alloc(struct ttm_pool *pool, struct ttm_tt *tt, struct ttm_operation_ctx *ctx)
{
	size_t i;

	if (tt->caching != ttm_cached || pool->use_dma_alloc)	/* KCONFIG has no X86_PAT, so amdgpu never asks for it */
		return (-EINVAL);
	if (xkpi_buffer_alloc(tt->num_pages, tt->pages) == NULL)
		return (-ENOMEM);
	if (tt->dma_address == NULL)
		return (0);
	for (i = 0; i < tt->num_pages; i++) {
		tt->dma_address[i] = dma_map_page(pool->dev, tt->pages[i], 0, PAGE_SIZE, DMA_BIDIRECTIONAL);
		if (!dma_mapping_error(pool->dev, tt->dma_address[i]))
			continue;
		while (i-- > 0)
			dma_unmap_page(pool->dev, tt->dma_address[i], PAGE_SIZE, DMA_BIDIRECTIONAL);
		xkpi_buffer_free(tt->pages[0]);
		return (-EFAULT);
	}
	return (0);
}

void xkpi_tt_free(struct ttm_pool *pool, struct ttm_tt *tt);
void
xkpi_tt_free(struct ttm_pool *pool, struct ttm_tt *tt)
{
	size_t i;

	if (tt->dma_address != NULL)
		for (i = 0; i < tt->num_pages; i++)
			dma_unmap_page(pool->dev, tt->dma_address[i], PAGE_SIZE, DMA_BIDIRECTIONAL);
	xkpi_buffer_free(tt->pages[0]);
}

/* ---- no page goes back while the GPU may still have its address ---- */

/* amdgpu clears the page table when a buffer goes, and lets the next job begin with an invalidation of the GPU's own copy (the TLB). A job
 * that runs at that moment has the old copy, though, and nothing makes the buffer wait for it when it was sent after the buffer was closed. Linux
 * has a remedy only for compute processes (amdgpu_vm_tlb_fence.c), and it asks for the invalidation by PASID, which finds no job of ours. So each
 * change that takes something away ends here with an invalidation of its own, and the buffer, which waits for all of its address space's fences, gets
 * one that is done after that. */
struct flush {
	struct dma_fence base;
	spinlock_t lock;
	struct dma_fence_cb cb;
	struct work_struct work;
	struct dma_fence *update;	/* the page table's change */
	struct amdgpu_device *adev;
	u32 pasid;
};
static struct workqueue_struct *flush_wq;

static const char *flush_driver(struct dma_fence *f) { return ("radeon"); }
static const char *flush_line(struct dma_fence *f) { return ("tlb"); }
static const struct dma_fence_ops flush_ops = { .get_driver_name = flush_driver, .get_timeline_name = flush_line };

static void
flush_now(struct amdgpu_device *adev, u32 pasid)
{
	int hub, id;

	for_each_set_bit(hub, adev->vmhubs_mask, AMDGPU_MAX_VMHUBS)
		for (id = 1; id < adev->vm_manager.id_mgr[hub].num_ids; id++)
			if (adev->vm_manager.id_mgr[hub].ids[id].pasid == pasid)
				xkpi_flush_vmid(adev, id, hub, 0);
}

static void
flush_work_fn(struct work_struct *w)
{
	struct flush *f = container_of(w, struct flush, work);

	flush_now(f->adev, f->pasid);
	dma_fence_put(f->update);
	dma_fence_signal(&f->base);
	dma_fence_put(&f->base);
}

static void
flush_ready(struct dma_fence *update, struct dma_fence_cb *cb)
{
	queue_work(flush_wq, &container_of(cb, struct flush, cb)->work);
}

static struct amdgpu_vm_update_funcs vm_funcs;

static int
commit_and_flush(struct amdgpu_vm_update_params *p, struct dma_fence **fence)
{
	struct dma_resv *resv = p->vm->root.bo->tbo.base.resv;
	struct dma_fence *none = NULL, **out = fence != NULL ? fence : &none;
	struct flush *f;
	int r;

	r = amdgpu_vm_sdma_funcs.commit(p, out);
	if (r != 0 || p->unlocked || p->immediate || !p->needs_flush || *out == NULL)
		goto done;
	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (f == NULL || dma_resv_reserve_fences(resv, 1) != 0) {
		kfree(f);
		dma_fence_wait(*out, false);
		flush_now(p->adev, p->vm->pasid);
		goto done;
	}
	f->adev = p->adev;
	f->pasid = p->vm->pasid;
	spin_lock_init(&f->lock);
	INIT_WORK(&f->work, flush_work_fn);
	dma_fence_init(&f->base, &flush_ops, &f->lock, dma_fence_context_alloc(1), 1);
	dma_fence_get(&f->base);		/* one for the work, one for the caller */
	f->update = *out;
	*out = &f->base;
	dma_resv_add_fence(resv, &f->base, DMA_RESV_USAGE_BOOKKEEP);
	if (dma_fence_add_callback(f->update, &f->cb, flush_ready) != 0)
		queue_work(flush_wq, &f->work);
done:
	dma_fence_put(none);
	return (r);
}

/* a program's address space, before its first call. 0, or a negative errno */
int
xkpi_vm_setup(struct amdgpu_vm *vm)
{
	static DEFINE_MUTEX(once);

	mutex_lock(&once);
	if (flush_wq == NULL)
		flush_wq = alloc_workqueue("radeon tlb", 0, 0);
	if (vm_funcs.commit == NULL) {
		vm_funcs = amdgpu_vm_sdma_funcs;
		vm_funcs.commit = commit_and_flush;
	}
	mutex_unlock(&once);
	if (flush_wq == NULL || vm->update_funcs != &amdgpu_vm_sdma_funcs)
		return (-ENOTSUPP);
	vm->update_funcs = &vm_funcs;
	return (0);
}

/* amdgpu_device_fini_hw, at an unload and after a start that failed: Linux gives back the pages of every buffer here, to end their DMA
 * mappings, while the kernel's own mappings of them stay until the blocks are torn down. macOS panics when a page is given back that
 * is still mapped (pmap_recycle_page). There is no DMA mapping to end, as the bus address is the physical one, and each buffer is given back when
 * its owner frees it, a moment later. */
void xkpi_clear_dma_mappings(struct ttm_device *bdev);
void
xkpi_clear_dma_mappings(struct ttm_device *bdev)
{
}
