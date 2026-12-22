/* Memory hooks for NVIDIA's copy of XZ Embedded (src/common/unix/xzminidec), used to unpack the firmware.
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_XZ_MEM_HOOKS_H
#define NVCLEAN_XZ_MEM_HOOKS_H
#include <stddef.h>
void *nvc_xz_alloc(size_t size);
void nvc_xz_free(void *p);
void *nvc_xz_memcpy(void *d, const void *s, size_t n);
void *nvc_xz_memmove(void *d, const void *s, size_t n);
void *nvc_xz_memset(void *d, int c, size_t n);
int nvc_xz_memcmp(const void *a, const void *b, size_t n);
#define kmalloc(size, flags) nvc_xz_alloc(size)
#define kfree(ptr)           nvc_xz_free(ptr)
#define vmalloc(size)        nvc_xz_alloc(size)
#define vfree(ptr)           nvc_xz_free(ptr)
#define memeq(a, b, size)    (nvc_xz_memcmp(a, b, size) == 0)
#define memzero(buf, size)   nvc_xz_memset(buf, 0, size)
#define memcpy(a, b, size)   nvc_xz_memcpy(a, b, size)
#define memmove(a, b, size)  nvc_xz_memmove(a, b, size)
#endif
