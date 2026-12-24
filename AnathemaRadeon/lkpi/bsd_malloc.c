/* SPDX-License-Identifier: MIT */
/* malloc(9) on XNU's kalloc (xb_alloc). free(9) has no size, XNU's free needs it: a hash table keeps the size
 * (and, for contigmalloc, the page handle) of every live block. Keeping it out of the block itself keeps XNU's
 * natural alignment for power-of-two sizes, which Linux code relies on for kmalloc. */
#include "xkpi.h"

MALLOC_DEFINE(M_DEVBUF, "devbuf", "device driver memory");
MALLOC_DEFINE(M_TEMP, "temp", "misc temporary data buffers");

#define HASH 65536	/* two blocks for each page allocation: a GPU with gigabytes in small pieces has millions */

struct blk {
	struct blk *next;
	const void *p;
	size_t size;
	void *pages;	/* contigmalloc: xb_pages_alloc handle */
};

static struct blk *blocks[HASH];
static void *blocks_spin;
static volatile u_long live_blocks, live_bytes;

void
xkpi_malloc_init(void)
{
	blocks_spin = xb_spin_new();
}

static unsigned
bhash(const void *p)
{
	uintptr_t v = (uintptr_t)p >> 4;

	return ((unsigned)(v ^ (v >> 12)) % HASH);
}

static void
blk_add(const void *p, size_t size, void *pages)
{
	struct blk *b = xb_alloc(sizeof(*b), 0);
	unsigned long s;

	if (b == NULL)
		panic("xkpi: no memory for malloc bookkeeping");
	b->p = p;
	b->size = size;
	b->pages = pages;
	s = xb_spin_lock(blocks_spin);
	b->next = blocks[bhash(p)];
	blocks[bhash(p)] = b;
	live_blocks++;
	live_bytes += size;
	xb_spin_unlock(blocks_spin, s);
}

/* removes p's record; with remove == 0 only looks */
static int
blk_find(const void *p, int remove, size_t *size, void **pages)
{
	struct blk **pp, *b = NULL;
	unsigned long s = xb_spin_lock(blocks_spin);

	for (pp = &blocks[bhash(p)]; *pp != NULL; pp = &(*pp)->next)
		if ((*pp)->p == p) {
			b = *pp;
			if (remove) {
				*pp = b->next;
				live_blocks--;
				live_bytes -= b->size;
			}
			break;
		}
	xb_spin_unlock(blocks_spin, s);
	if (b == NULL)
		return (0);
	*size = b->size;
	*pages = b->pages;
	if (remove)
		xb_free(b, sizeof(*b));
	return (1);
}

/* The largest block. amdgpu takes the length of many a list from the program that calls, and leaves it to the allocator to say no; XNU's
 * would try, with wired memory. The biggest amdgpu has a use for are the page lists of a buffer: 16 bytes for each 4 KiB. */
enum { MOST = 64 << 20 };

void *
(malloc)(size_t size, struct malloc_type *type, int flags)
{
	void *p;

	if (size == 0)
		size = 1;	/* FreeBSD returns a valid minimal block */
	if (size > MOST)
		return (NULL);
	p = xb_alloc(size, flags & M_ZERO);
	if (p == NULL) {
		if (flags & M_WAITOK)
			panic("xkpi: malloc(%zu, M_WAITOK) failed", size);
		return (NULL);
	}
	blk_add(p, size, NULL);
	return (p);
}

void *
(mallocarray)(size_t nmemb, size_t size, struct malloc_type *type, int flags)
{
	if (WOULD_OVERFLOW(nmemb, size))
		panic("xkpi: mallocarray overflow");
	return (malloc(size * nmemb, type, flags));
}

void *
(malloc_domainset)(size_t size, struct malloc_type *type, struct domainset *ds, int flags)
{
	return (malloc(size, type, flags));
}

void
(free)(void *addr, struct malloc_type *type)
{
	size_t size;
	void *pages;

	if (addr == NULL)
		return;
	if (!blk_find(addr, 1, &size, &pages))
		panic("xkpi: free(%p): not from malloc", addr);
	if (pages != NULL)
		xb_pages_free(pages);
	else
		xb_free(addr, size);
}

void
(zfree)(void *addr, struct malloc_type *type)
{
	size_t size;
	void *pages;

	if (addr != NULL && blk_find(addr, 0, &size, &pages))
		explicit_bzero(addr, size);
	free(addr, type);
}

size_t
malloc_usable_size(const void *addr)
{
	size_t size;
	void *pages;

	if (addr == NULL)
		return (0);
	if (!blk_find(addr, 0, &size, &pages))
		panic("xkpi: malloc_usable_size(%p): not from malloc", addr);
	return (size);
}

size_t
malloc_size(size_t size)
{
	return (size);
}

void *
(realloc)(void *addr, size_t size, struct malloc_type *type, int flags)
{
	size_t old;
	void *pages, *n;

	if (addr == NULL)
		return (malloc(size, type, flags));
	if (!blk_find(addr, 0, &old, &pages))
		panic("xkpi: realloc(%p): not from malloc", addr);
	if (size <= old && pages == NULL)
		return (addr);
	n = malloc(size, type, flags & ~M_ZERO);
	if (n == NULL)
		return (NULL);
	memcpy(n, addr, MIN(old, size));
	if ((flags & M_ZERO) && size > old)
		bzero((char *)n + old, size - old);
	free(addr, type);
	return (n);
}

void *
(reallocf)(void *addr, size_t size, struct malloc_type *type, int flags)
{
	void *n = realloc(addr, size, type, flags);

	if (n == NULL)
		free(addr, type);
	return (n);
}

/* physically contiguous, below high; low, alignment above a page and boundary are not supported (refused) */
void *
(contigmalloc)(unsigned long size, struct malloc_type *type, int flags, vm_paddr_t low, vm_paddr_t high,
    unsigned long alignment, vm_paddr_t boundary)
{
	void *h, *p;

	if (low != 0 || alignment > PAGE_SIZE || (boundary != 0 && boundary < round_page(size))) {
		printf("xkpi: contigmalloc(%lu, low %#jx, align %#lx, boundary %#jx) not supported\n", size,
		    (uintmax_t)low, alignment, (uintmax_t)boundary);
		return (NULL);
	}
	p = xb_pages_alloc(round_page(size), 1, high, &h);
	if (p == NULL)
		return (NULL);
	if (flags & M_ZERO)
		bzero(p, round_page(size));
	blk_add(p, round_page(size), h);
	return (p);
}

void *
(contigmalloc_domainset)(unsigned long size, struct malloc_type *type, struct domainset *ds, int flags,
    vm_paddr_t low, vm_paddr_t high, unsigned long alignment, vm_paddr_t boundary)
{
	return (contigmalloc(size, type, flags, low, high, alignment, boundary));
}

void
contigfree(void *addr, unsigned long size, struct malloc_type *type)
{
	free(addr, type);
}

void
malloc_init(void *data)
{
}

void
malloc_uninit(void *data)
{
}

u_long
xkpi_malloc_live(u_long *bytes)
{
	*bytes = live_bytes;
	return (live_blocks);
}
