/* SPDX-License-Identifier: MIT */
/* A minimal uma(9): a zone is a size, an alignment and the four hooks; items come from malloc(9) (which keeps
 * power-of-two alignment) and go back to it. No caching, no per-CPU buckets. Enough for linux_slab.c's
 * kmem_cache. init/fini run per allocation (UMA would run them once per cached item; with nothing cached that is
 * the same sequence). */
#include "xkpi.h"
#include <vm/uma.h>

MALLOC_DEFINE(M_XKPI_UMA, "xkpi_uma", "uma zones");

struct uma_zone {
	const char *name;
	size_t size;
	int align;	/* mask */
	uma_ctor ctor;
	uma_dtor dtor;
	uma_init init;
	uma_fini fini;
	volatile u_int live;
};

unsigned int
uma_get_cache_align_mask(void)
{
	return (64 - 1);
}

uma_zone_t
uma_zcreate(const char *name, size_t size, uma_ctor ctor, uma_dtor dtor, uma_init uminit, uma_fini fini,
    int align, uint32_t flags)
{
	struct uma_zone *z = malloc(sizeof(*z), M_XKPI_UMA, M_WAITOK | M_ZERO);

	z->name = name;
	z->size = size;
	z->align = align;
	z->ctor = ctor;
	z->dtor = dtor;
	z->init = uminit;
	z->fini = fini;
	return (z);
}

void
uma_zdestroy(uma_zone_t z)
{
	if (z->live != 0)
		printf("xkpi: uma zone %s destroyed with %u items\n", z->name, z->live);
	free(z, M_XKPI_UMA);
}

void *
uma_zalloc_arg(uma_zone_t z, void *arg, int flags)
{
	size_t sz = z->size;
	void *p;

	/* malloc aligns power-of-two sizes naturally: round up to reach the alignment the zone asks for */
	if (z->align != 0 && (sz & z->align) != 0)
		sz = roundup2(sz, (size_t)z->align + 1);
	p = malloc(sz, M_XKPI_UMA, (flags & (M_WAITOK | M_NOWAIT)) | M_ZERO);
	if (p == NULL)
		return (NULL);
	if (((uintptr_t)p & z->align) != 0)
		panic("xkpi: uma zone %s: item %p not aligned to %#x", z->name, p, z->align + 1);
	if (z->init != NULL && z->init(p, z->size, flags) != 0) {
		free(p, M_XKPI_UMA);
		return (NULL);
	}
	if (z->ctor != NULL && z->ctor(p, z->size, arg, flags) != 0) {
		if (z->fini != NULL)
			z->fini(p, z->size);
		free(p, M_XKPI_UMA);
		return (NULL);
	}
	atomic_add_int(&z->live, 1);
	return (p);
}

void
uma_zfree_arg(uma_zone_t z, void *item, void *arg)
{
	if (item == NULL)
		return;
	if (z->dtor != NULL)
		z->dtor(item, z->size, arg);
	if (z->fini != NULL)
		z->fini(item, z->size);
	atomic_subtract_int(&z->live, 1);
	free(item, M_XKPI_UMA);
}
