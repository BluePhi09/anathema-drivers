// SPDX-License-Identifier: MIT
#include "../present_pages.h"
#include <assert.h>
#include <stdio.h>

int main()
{
    constexpr uint64_t max = UINT64_MAX;
    for (uint32_t p = 4096; p <= 16384; p *= 4) {
        assert(present_page_count(max, max - 1, 1, p) == 1);
        assert(present_page_count(max, max - p, p, p) == 2);
        assert(!present_page_count(max, max - 3, 4, p));
        assert(!present_page_count(p, p+1, 1, p));
        assert(!present_page_count(p, 0, 0, p));
        assert(!present_page_count(max, 0, (64ull << 20) + 1, p));
        assert(present_page_count(2*p, p-1, 2, p) == 2);
        assert(!present_page_valid(p, 0, p, p, p-1));
        assert(!present_page_valid(p, 0, p, p+1, p));
        assert(!present_page_valid(p, 0, p, 0, p));
        assert(!present_page_valid(p, max, p, p, p));
        for (uint32_t tail=1; tail<=p; tail++) {
            assert(present_page_count(p+tail, 1, p+tail-1, p)==2);
            assert(present_page_valid(p+tail, 1, p, 2*p, tail));
            assert(!present_page_valid(p+tail, 1, p, 2*p, tail-1));
            assert(!present_page_valid(p+tail, 2, p, 2*p, p));
        }
    }
    puts("Radeon presentation descriptor bounds and cached tail coverage passed");
}
