// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Do not round an absolute descriptor offset up past UINT64_MAX.
static inline uint32_t
present_page_count(uint64_t length, uint64_t offset, uint64_t need, uint32_t page)
{
    if (!page || !need || need > (64ull << 20) || offset > length || need > length - offset)
        return 0;
    return (uint32_t)((offset % page + need - 1) / page + 1);
}

// A cache hit can use more of the last page than the frame that populated it.
// Check all descriptor bytes in that page, even on a one-page binding.
static inline bool
present_page_valid(uint64_t length, uint64_t index, uint32_t page, uint64_t physical, uint64_t run)
{
    if (!length || !page || !physical || physical % page || index > (length - 1) / page)
        return false;
    const uint64_t remaining = length - index * page;
    return run >= (remaining < page ? remaining : page);
}
