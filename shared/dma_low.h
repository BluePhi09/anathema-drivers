// SPDX-License-Identifier: MIT
// DMA memory for a card that cannot reach all of memory: contiguous and below `limit`, or none at all.
//
// 27.3 keeps to the physical mask of IOBufferMemoryDescriptor::inTaskWithPhysicalMask only where it allocates a contiguous
// range (kmem_alloc_contig with a highest page), and it does that only for more than one page. A single page takes the
// other way in IOKernelAllocateWithPhysicalRestrict (xnu-12377 iokit/Kernel/IOLib.cpp:757-776): KMA_LOMEM and no highest
// page. KMA_LOMEM took pages from a pool of low ones; 27.3's kernel has no such pool any more, so the page comes from
// anywhere. So: two pages at least, always contiguous, and the driver checks the address it is going to give the card.
// tools/m27/test/dma-probe measures all this.
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>

#define ANA_DMA_4G (1ULL << 32)
#define ANA_DMA_2G (1ULL << 31)

static inline IOBufferMemoryDescriptor *anaDmaBelow(uint64_t limit, size_t bytes)
{
	if (bytes < 2 * PAGE_SIZE) bytes = 2 * PAGE_SIZE;
	return IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, bytes, (limit - 1) & ~(uint64_t)PAGE_MASK);
}

static inline bool anaDmaIsBelow(uint64_t limit, uint64_t pa, size_t bytes)
{
	return pa < limit && bytes <= limit - pa;
}
