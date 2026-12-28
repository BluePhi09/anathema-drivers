/* SPDX-License-Identifier: MIT */
/* struct page (FreeBSD's struct vm_page, as linuxkpi defines it), kernel page allocations, vmap and DMA.
 * Pages come from XNU (xb_pages_alloc); each allocation gets an array of vm_page with phys_addr filled in, so
 * page + i is the next page of a higher-order allocation, as TTM expects. A radix tree by page frame number finds the
 * vm_page of a physical address (PHYS_TO_VM_PAGE); a page nobody allocated here gets a vm_page made on demand.
 * page_address() is FreeBSD's direct map, which is XNU's physmap (lx_misc.c). All pages stay write-back:
 * attribute changes are accepted and ignored (KCONFIG has no X86_PAT, so amdgpu asks for none).
 * DMA: no IOMMU (xkpi_pci_attach refuses a device that has one), so a bus address is the physical one. */
#include "xkpi.h"
#include "xkpi_buffer.h"
#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_page.h>
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/vmalloc.h>
#include <linux/dma-mapping.h>
#include <linux/scatterlist.h>
#include <linux/device.h>

MALLOC_DEFINE(M_XKPI_PAGE, "xkpi_page", "struct page bookkeeping");

struct palloc {			/* one xb_pages_alloc */
	struct palloc *next;	/* in the va hash */
	void *va;
	size_t size;
	void *handle;
	struct vm_page *pages;	/* size / PAGE_SIZE of them, or NULL (kmem, dma) */
	struct vm_page **made;	/* the vm_pages made on demand that these frames had before, or NULL when none had one (nearly always) */
};

struct pslot {			/* pfn -> vm_page */
	struct vm_page *m;
	struct palloc *owner;	/* NULL for a vm_page made on demand */
};

#define HASH 4096
static struct palloc *by_va[HASH];
/* four levels of 9 bits, as in a page table: a GPU can own millions of pages, and a lookup must not get slower with them.
 * The nodes are never freed (at most 16 bytes for a page that was used once) */
#define NODE 512
static void *by_pfn[NODE];
static void *spin;
static volatile u_long pages_live;
int xkpi_keep_pages;		/* set after a failed GPU init: XNU keeps the pages (xkpi_trace.c) */

static unsigned
vhash(const void *va)
{
	return ((unsigned)(((uintptr_t)va >> PAGE_SHIFT) % HASH));
}

static void
page_init(void *arg)
{
	spin = xb_spin_new();
}
SYSINIT(xkpi_page, SI_SUB_VM, SI_ORDER_ANY, page_init, NULL);

static struct pslot *
pfn_slot(vm_paddr_t pfn, int make)
{
	void *volatile *t = by_pfn;
	unsigned long s;
	void *n, *fresh;
	int shift;

	if (pfn >> 36)
		panic("xkpi: page frame %#jx is out of range", (uintmax_t)pfn);
	for (shift = 27; shift > 0; shift -= 9) {
		t += pfn >> shift & (NODE - 1);
		n = *t;
		if (n == NULL) {
			if (!make)
				return (NULL);
			fresh = malloc(NODE * (shift == 9 ? sizeof(struct pslot) : sizeof(void *)), M_XKPI_PAGE,
			    M_WAITOK | M_ZERO);
			s = xb_spin_lock(spin);
			n = *t;
			if (n == NULL) {
				*t = n = fresh;
				fresh = NULL;
			}
			xb_spin_unlock(spin, s);
			free(fresh, M_XKPI_PAGE);
		}
		t = n;
	}
	return ((struct pslot *)t + (pfn & (NODE - 1)));
}

/* returns the vm_page made on demand that was there: someone may still hold it, so it is put back when the pages go */
static struct vm_page *
pfn_set(vm_paddr_t pfn, struct vm_page *m, struct palloc *owner)
{
	struct pslot *p = pfn_slot(pfn, 1);
	unsigned long s = xb_spin_lock(spin);
	struct vm_page *made = p->owner == NULL ? p->m : NULL;

	p->m = m;
	p->owner = owner;
	xb_spin_unlock(spin, s);
	return (made);
}

static struct vm_page *
pfn_find(vm_paddr_t pfn, struct palloc **owner)
{
	struct pslot *p = pfn_slot(pfn, 0), v = { NULL, NULL };
	unsigned long s;

	if (p != NULL) {
		s = xb_spin_lock(spin);
		v = *p;
		xb_spin_unlock(spin, s);
	}
	if (owner != NULL)
		*owner = v.owner;
	return (v.m);
}

/* allocates size bytes of pages; with pages != 0 also their vm_page array */
static struct palloc *
palloc_new(size_t size, int contig, vm_paddr_t max, int zero, int pages)
{
	struct palloc *a;
	struct vm_page *made;
	unsigned long s;
	size_t i, n = size / PAGE_SIZE;

	a = malloc(sizeof(*a), M_XKPI_PAGE, M_WAITOK | M_ZERO);
	a->size = size;
	/* first the list: a program chooses the size of a buffer, and malloc has a largest block (about 2.5 GB of pages) */
	if (pages && (a->pages = malloc(n * sizeof(struct vm_page), M_XKPI_PAGE, M_NOWAIT | M_ZERO)) == NULL) {
		free(a, M_XKPI_PAGE);
		return (NULL);
	}
	a->va = xb_pages_alloc(size, contig, max, &a->handle);
	if (a->va == NULL) {
		free(a->pages, M_XKPI_PAGE);
		free(a, M_XKPI_PAGE);
		return (NULL);
	}
	if (zero)
		bzero(a->va, size);
	if (pages) {
		for (i = 0; i < n; i++) {
			a->pages[i].phys_addr = xb_vtophys((char *)a->va + i * PAGE_SIZE);
			a->pages[i].order = i == 0 ? ilog2(n) : VM_NFREEORDER;
			made = pfn_set(atop(a->pages[i].phys_addr), &a->pages[i], a);
			if (made == NULL)
				continue;
			if (a->made == NULL)
				a->made = malloc(n * sizeof(*a->made), M_XKPI_PAGE, M_WAITOK | M_ZERO);
			a->made[i] = made;
		}
	}
	s = xb_spin_lock(spin);
	if (!pages) {		/* the others are found by their page */
		a->next = by_va[vhash(a->va)];
		by_va[vhash(a->va)] = a;
	}
	pages_live += n;
	xb_spin_unlock(spin, s);
	return (a);
}

static struct palloc *
palloc_take(const void *va)
{
	struct palloc **p, *a = NULL;
	unsigned long s = xb_spin_lock(spin);

	for (p = &by_va[vhash(va)]; *p != NULL; p = &(*p)->next)
		if ((*p)->va == va) {
			a = *p;
			*p = a->next;
			break;
		}
	xb_spin_unlock(spin, s);
	return (a);
}

static void
palloc_free(struct palloc *a)
{
	unsigned long s = xb_spin_lock(spin);
	size_t i;

	pages_live -= a->size / PAGE_SIZE;
	xb_spin_unlock(spin, s);

	if (a->pages != NULL) {
		for (i = 0; i < a->size / PAGE_SIZE; i++)
			pfn_set(atop(a->pages[i].phys_addr), a->made != NULL ? a->made[i] : NULL, NULL);
		free(a->made, M_XKPI_PAGE);
		free(a->pages, M_XKPI_PAGE);
	}
	if (!xkpi_keep_pages)
		xb_pages_free(a->handle);
	free(a, M_XKPI_PAGE);
}

static vm_paddr_t
gfp_max(gfp_t flags)
{
	return ((flags & GFP_DMA32) ? 0xffffffffULL : ~(vm_paddr_t)0);
}

struct page *
linux_alloc_pages(gfp_t flags, unsigned int order)
{
	struct palloc *a = palloc_new(PAGE_SIZE << order, 1, gfp_max(flags), (flags & __GFP_ZERO) != 0, 1);

	return (a != NULL ? a->pages : NULL);
}

void
linux_free_pages(struct page *page, unsigned int order)
{
	struct palloc *a = NULL;

	if (page == NULL)
		return;
	if (pfn_find(atop(page->phys_addr), &a) == NULL || a == NULL || a->pages != page ||
	    a->size != (PAGE_SIZE << order))
		panic("xkpi: free_pages(%p, %u): not an allocation of that order", page, order);
	palloc_free(a);
}

vm_offset_t
linux_alloc_kmem(gfp_t flags, unsigned int order)
{
	struct palloc *a = palloc_new(PAGE_SIZE << order, 1, gfp_max(flags), (flags & __GFP_ZERO) != 0, 0);

	return (a != NULL ? (vm_offset_t)a->va : 0);
}

void
kmem_free(void *addr, vm_size_t size)
{
	struct palloc *a;

	if (addr == NULL)
		return;
	a = palloc_take(addr);
	if (a == NULL)
		panic("xkpi: kmem_free(%p): not a page allocation", addr);
	palloc_free(a);
}

void
linux_free_kmem(vm_offset_t addr, unsigned int order)
{
	kmem_free((void *)addr, PAGE_SIZE << order);
}

/* our page allocations are reached through the direct map, so page_address works for every page */
void *
linux_page_address(const struct page *page)
{
	return (PHYS_TO_DMAP(page->phys_addr));
}

vm_page_t
PHYS_TO_VM_PAGE(vm_paddr_t pa)
{
	struct vm_page *m = pfn_find(atop(pa), NULL);

	if (m == NULL) {
		/* a page of XNU's (kmalloc'd, a stack, ...): give it a vm_page that lives forever */
		m = malloc(sizeof(*m), M_XKPI_PAGE, M_WAITOK | M_ZERO);
		m->phys_addr = trunc_page(pa);
		m->flags = PG_FICTITIOUS;
		pfn_set(atop(pa), m, NULL);
	}
	return (m);
}

vm_paddr_t
pmap_kextract(vm_offset_t va)
{
	if (va >= kva_layout.dmap_low && va < kva_layout.dmap_high)
		return (va - kva_layout.dmap_low);
	return (xb_vtophys((void *)va));
}

int
pmap_change_attr(void *va, vm_size_t size, int mode)
{
	return (0);	/* see the top: pages stay write-back */
}

int
lkpi_set_pages_attr(struct page *page, int numpages, vm_memattr_t ma)
{
	if (ma != VM_MEMATTR_WRITE_BACK) {
		static int once;

		if (!once++)
			printf("xkpi: page attribute %d requested and ignored (pages stay write-back)\n", ma);
	}
	return (0);
}

void
pmap_page_set_memattr(vm_page_t m, vm_memattr_t ma)
{
	m->md.pat_mode = ma;
}

void
pmap_zero_page(vm_page_t m)
{
	bzero(PHYS_TO_DMAP(m->phys_addr), PAGE_SIZE);
}

void
pmap_copy_page(vm_page_t src, vm_page_t dst)
{
	memcpy(PHYS_TO_DMAP(dst->phys_addr), PHYS_TO_DMAP(src->phys_addr), PAGE_SIZE);
}

static void
wbinvd_here(void *arg)
{
	wbinvd();
}

void
pmap_invalidate_cache(void)
{
	xb_on_all_cpus(wbinvd_here, NULL);
}

void
smp_rendezvous(void (*setup)(void *), void (*action)(void *), void (*teardown)(void *), void *arg)
{
	if (setup != NULL || teardown != NULL)
		panic("xkpi: smp_rendezvous with setup/teardown");
	xb_on_all_cpus(action, arg);
}

void
vm_page_dirty_KBI(vm_page_t m)
{
}

void
vm_page_reference(vm_page_t m)
{
}

void
si_meminfo(struct sysinfo *si)
{
	si->totalram = xb_mem_bytes() / PAGE_SIZE;
	si->freeram = si->totalram / 2;	/* XNU does not say; TTM only sizes its pools from it */
	si->totalhigh = si->freehigh = 0;
	si->mem_unit = PAGE_SIZE;
}

/* ---- vmap ---- */

struct vmapping {
	struct vmapping *next;
	void *va;
	void *handle;
};

static struct vmapping *vmaps;

void *
vmap(struct page **pages, unsigned int count, unsigned long flags, int prot)
{
	uint64_t *phys = malloc(count * sizeof(*phys), M_XKPI_PAGE, M_WAITOK);
	struct vmapping *v;
	unsigned long s;
	unsigned i;
	int cache = 2;

	for (i = 0; i < count; i++)
		phys[i] = pages[i]->phys_addr;
	v = malloc(sizeof(*v), M_XKPI_PAGE, M_WAITOK);
	v->va = xb_vmap(phys, count, cache, &v->handle);
	free(phys, M_XKPI_PAGE);
	if (v->va == NULL) {
		free(v, M_XKPI_PAGE);
		return (NULL);
	}
	s = xb_spin_lock(spin);
	v->next = vmaps;
	vmaps = v;
	xb_spin_unlock(spin, s);
	return (v->va);
}

void
vunmap(void *addr)
{
	struct vmapping **p, *v = NULL;
	unsigned long s = xb_spin_lock(spin);

	for (p = &vmaps; *p != NULL; p = &(*p)->next)
		if ((*p)->va == addr) {
			v = *p;
			*p = v->next;
			break;
		}
	xb_spin_unlock(spin, s);
	if (v == NULL)
		panic("xkpi: vunmap(%p): not mapped", addr);
	xb_vunmap(v->handle);
	free(v, M_XKPI_PAGE);
}

/* ---- DMA ---- */

struct xkpi_dma {
	uint64_t mask, coherent_mask;
};

static struct xkpi_dma *
dma_of(struct device *dev)
{
	if (dev->dma_priv == NULL)
		dev->dma_priv = malloc(sizeof(struct xkpi_dma), M_XKPI_PAGE, M_WAITOK | M_ZERO);
	return (dev->dma_priv);
}

int
linux_dma_tag_init(struct device *dev, u64 mask)
{
	dma_of(dev)->mask = mask;
	return (0);
}

int
linux_dma_tag_init_coherent(struct device *dev, u64 mask)
{
	dma_of(dev)->coherent_mask = mask;
	return (0);
}

void *
linux_dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *dma_handle, gfp_t flag)
{
	struct xkpi_dma *d = dma_of(dev);
	uint64_t mask = d->coherent_mask ? d->coherent_mask : 0xffffffffULL;
	struct palloc *a = palloc_new(round_page(size), 1, mask, 1, 0);

	if (a == NULL)
		return (NULL);
	*dma_handle = xb_vtophys(a->va);
	return (a->va);
}

dma_addr_t
lkpi_dma_map_phys(struct device *dev, vm_paddr_t phys, size_t len, enum dma_data_direction dir,
    unsigned long attrs)
{
	struct xkpi_dma *d = dma_of(dev);

	if (d->mask != 0 && phys + len - 1 > d->mask) {
		printf("xkpi: dma_map %#jx+%#zx beyond the device's mask %#jx\n", (uintmax_t)phys, len,
		    (uintmax_t)d->mask);
		return (DMA_MAPPING_ERROR);
	}
	return (phys);
}

dma_addr_t
linux_dma_map_phys(struct device *dev, vm_paddr_t phys, size_t len)
{
	return (lkpi_dma_map_phys(dev, phys, len, DMA_BIDIRECTIONAL, 0));
}

void
lkpi_dma_unmap(struct device *dev, dma_addr_t dma_addr, size_t size, enum dma_data_direction dir,
    unsigned long attrs)
{
}

void
linux_dma_unmap(struct device *dev, dma_addr_t dma_addr, size_t size)
{
}

int
linux_dma_map_sg_attrs(struct device *dev, struct scatterlist *sgl, int nents, enum dma_data_direction dir,
    unsigned long attrs)
{
	struct scatterlist *sg;
	int i;

	for_each_sg(sgl, sg, nents, i) {
		sg_dma_address(sg) = lkpi_dma_map_phys(dev, sg_phys(sg), sg->length, dir, attrs);
		if (sg_dma_address(sg) == DMA_MAPPING_ERROR)
			return (0);
		sg_dma_len(sg) = sg->length;
	}
	return (nents);
}

void
linux_dma_unmap_sg_attrs(struct device *dev, struct scatterlist *sg, int nents, enum dma_data_direction dir,
    unsigned long attrs)
{
}

/* a whole buffer in one allocation (xkpi_buffer.h). The chips' own limit is above any PC's memory (44 bits and more) */
void *
xkpi_buffer_alloc(size_t n, struct vm_page **pages)
{
	struct palloc *a;
	size_t i;

	if (n == 0 || n > SIZE_MAX / PAGE_SIZE || (a = palloc_new(n * PAGE_SIZE, 0, ~0ULL, 1, 1)) == NULL)
		return (NULL);
	for (i = 0; i < n; i++)
		pages[i] = &a->pages[i];
	return (a->va);
}

void
xkpi_buffer_free(struct vm_page *first)
{
	struct palloc *a = NULL;

	if (pfn_find(atop(first->phys_addr), &a) != first || a == NULL || first != &a->pages[0])
		panic("xkpi_buffer_free: page %p is not the first of a buffer", first);
	palloc_free(a);
}

void *
xkpi_buffer_handle(struct vm_page *first, size_t *n)
{
	struct palloc *a = NULL;

	if (pfn_find(atop(first->phys_addr), &a) != first || a == NULL || a->pages == NULL || first != &a->pages[0])
		return (NULL);
	*n = a->size / PAGE_SIZE;
	return (a->handle);
}

u_long
xkpi_pages_live(void)
{
	return (pages_live);
}
