/* SPDX-License-Identifier: MIT */
/* A buffer object's system memory as one allocation of XNU's (lx_page.c), so that it can be mapped into a program through the descriptor
 * that owns it. pages: n entries. Included by both sides, so plain C types only. */
#ifndef XKPI_BUFFER_H
#define XKPI_BUFFER_H

struct vm_page;

/* zeroed. NULL: no memory */
void *xkpi_buffer_alloc(size_t n, struct vm_page **pages);
void xkpi_buffer_free(struct vm_page *first);
/* the bridge's handle of the allocation first is the first page of, and its pages; NULL when first is no such page */
void *xkpi_buffer_handle(struct vm_page *first, size_t *n);

#endif
