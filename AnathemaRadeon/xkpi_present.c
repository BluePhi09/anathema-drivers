/* SPDX-License-Identifier: MIT */
/* The desktop's finished frame, copied to the panel by the GPU's copy engine (after the gate opened; radeonpresent=0: never). The
 * processor reads such a frame at some 60 MB/s, the copy engine at memory speed.
 * The source is a surface in system memory, given as its physical pages: they are entered read-only and snooped in a range of
 * GART that amdgpu's own allocator gave us, so nothing of amdgpu's moves there. The destination is one of the hidden screens the
 * display guard set aside for AnathemaFB (xkpi_screens.h), no other place. Any failure is for the caller to answer with its own copy. */
#include "amdgpu.h"
#include "amdgpu_ttm.h"
#include "amdgpu_gart.h"
#include <drm/drm_mm.h>
#include <drm/ttm/ttm_range_manager.h>
#include <linux/dma-fence.h>
#include "xb/xb.h"
#include "lkpi/xkpi_screens.h"

int xkpi_desk_state(uint64_t *off, uint64_t *room);
int xkpi_guard_scanout(uint64_t *addr, uint32_t *pitch, uint32_t *w, uint32_t *h, uint64_t *reserved);	/* xkpi_guard.c */

/* After S3 amdgpu_gtt_mgr_recover takes every entry of its allocator for a ttm_range_mgr_node and enters its buffer's pages again. So ours is
 * one, of a buffer without pages of its own (nobody), which that function passes over. The table itself is in VRAM, the PC's memory on this
 * chip, and keeps our pages through the sleep */
struct source {
	uint32_t pages;
	struct ttm_range_mgr_node range;	/* the last one: it ends in its drm_mm_node, of pages of GART */
};
#define NODE(s)	((s)->range.mm_nodes[0])

static struct ttm_buffer_object nobody;

static struct amdgpu_device *present_dev;
static uint64_t panel_size;
static struct xkpi_screens screens;
static uint32_t panel_row, panel_w, panel_h;

/* after the gate opened: 1 when frames may be copied */
int
xkpi_present_enable(struct amdgpu_device *adev)
{
	struct amdgpu_ring *ring = adev->mman.buffer_funcs_ring;
	uint64_t addr = 0, reserved = 0;
	uint32_t pitch = 0, w = 0, h = 0;

	if (!adev->mman.buffer_funcs_enabled || ring == NULL || !ring->sched.ready || adev->gart.ptr == NULL) {
		printf("AnathemaRadeon: present: no copy engine\n");
		return (0);
	}
	if (!xkpi_guard_scanout(&addr, &pitch, &w, &h, &reserved)) {
		printf("AnathemaRadeon: present: not exactly one 32-bit pipe is scanning out\n");
		return (0);
	}
	pitch &= ~63u;	/* linear rows are whole 64 pixels; firmware leaves the pixels in the register, not pixels - 1 (AnathemaFB/adisp.cpp) */
	/* (u64) pitch is in pixels, 4 bytes each */
	if (!(xkpi_desk_state(&screens.off, &screens.room) & 1) || w > pitch || (uint64_t)pitch * 4 * h > screens.room) {
		printf("AnathemaRadeon: present: no screens for %ux%u, %u pixels a row\n", w, h, pitch);
		return (0);
	}
	screens.n = 3;
	panel_row = pitch * 4;
	panel_w = w;
	panel_h = h;
	panel_size = (uint64_t)panel_row * h;
	nobody.bdev = &adev->mman.bdev;
	smp_store_release(&present_dev, adev);
	printf("AnathemaRadeon: present: the copy engine (%s) may write the screens at %#llx, %ux%u, %u bytes/row\n", ring->name,
	    (unsigned long long)screens.off, w, h, panel_row);
	return (1);
}

/* enters n pages in GART; the caller keeps them wired until xkpi_present_unbind. Returns a positive errno. */
int xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out);
int
xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out)
{
	struct amdgpu_device *adev = smp_load_acquire(&present_dev);
	struct amdgpu_gtt_mgr *mgr;
	struct source *s;
	int r;

	if (adev == NULL)
		return (ENXIO);
	if (n == 0 || (uint64_t)n << PAGE_SHIFT > panel_size + 2 * PAGE_SIZE)
		return (EINVAL);
	s = kzalloc(sizeof(*s) + sizeof(NODE(s)), GFP_KERNEL);
	if (s == NULL)
		return (ENOMEM);
	s->range.base.bo = &nobody;
	mgr = &adev->mman.gtt_mgr;
	spin_lock(&mgr->lock);
	r = drm_mm_insert_node(&mgr->mm, &NODE(s), n);
	spin_unlock(&mgr->lock);
	if (r != 0) {
		kfree(s);
		return (-r);
	}
	s->pages = n;
	/* read-only: the copy engine has no business writing a program's surface */
	amdgpu_gart_map(adev, (uint64_t)NODE(s).start << PAGE_SHIFT, n, __DECONST(dma_addr_t *, phys),
	    adev->gart.gart_pte_flags | AMDGPU_PTE_VALID | AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED | AMDGPU_PTE_READABLE,
	    adev->gart.ptr);
	amdgpu_gart_invalidate_tlb(adev);
	*out = s;
	return (0);
}

void xkpi_present_unbind(void *cookie);
void
xkpi_present_unbind(void *cookie)
{
	struct amdgpu_device *adev = present_dev;
	struct amdgpu_gtt_mgr *mgr = &adev->mman.gtt_mgr;
	struct source *s = cookie;

	amdgpu_gart_unbind(adev, (uint64_t)NODE(s).start << PAGE_SHIFT, s->pages);
	spin_lock(&mgr->lock);
	drm_mm_remove_node(&NODE(s));
	spin_unlock(&mgr->lock);
	kfree(s);
}

/* Copies a whole frame from offset off of a bound source into the screen at offset to of VRAM and waits for the fence. Returns a
 * positive errno; after ETIMEDOUT the copy may still run, so the source must stay bound and wired for good, and nothing more is copied. */
int xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to);
int
xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to)
{
	struct amdgpu_device *adev = smp_load_acquire(&present_dev);
	struct source *s = cookie;
	struct dma_fence *fence = NULL;
	long t;
	int r;

	if (adev == NULL)
		return (ENXIO);
	if (row != panel_row || w != panel_w || h != panel_h || (off & 3) != 0 ||
	    off > (uint64_t)s->pages << PAGE_SHIFT || panel_size > ((uint64_t)s->pages << PAGE_SHIFT) - off)
		return (EINVAL);
	if (!xkpi_screens_ours(&screens, 0, to))
		return (EINVAL);
	mutex_lock(&adev->mman.gtt_window_lock);	/* amdgpu's own copies go to the same scheduler entity under it */
	r = amdgpu_copy_buffer(adev->mman.buffer_funcs_ring, adev->gmc.gart_start + ((uint64_t)NODE(s).start << PAGE_SHIFT) + off,
	    adev->gmc.vram_start + to, (uint32_t)panel_size, NULL, &fence, false, false, 0);
	mutex_unlock(&adev->mman.gtt_window_lock);
	if (r != 0 || fence == NULL)
		return (r < 0 ? -r : EIO);
	t = dma_fence_wait_timeout(fence, false, HZ / 2);
	r = t > 0 ? (fence->error != 0 ? EIO : 0) : ETIMEDOUT;
	dma_fence_put(fence);
	if (r != 0) {
		smp_store_release(&present_dev, NULL);
		printf("AnathemaRadeon: present: copy failed (%d), no more of them\n", r);
	}
	return (r);
}
