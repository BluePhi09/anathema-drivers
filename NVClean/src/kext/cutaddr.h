// cutaddr.h: is the boot screen's address the low half of an address in this card's BAR1? Header-only: tools/cutaddrcheck.cpp checks it on the host.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

struct AddrRange { uint64_t base, size; };

// The full address if the platform cut it to 32 bits, else 0. `others`: the BARs of the other graphics devices. On a laptop the picture is the
// processor graphics' and may lie below 4 GiB where the low half of the NVIDIA chip's BAR1 lies too: an address that another card really has is whole.
static inline uint64_t cutAddress(uint64_t pic, uint64_t bar1, uint64_t size, const AddrRange *others, unsigned n)
{
    const uint64_t lo = bar1 & 0xffffffffULL;
    if (!(bar1 >> 32) || pic >> 32 || pic < lo || pic - lo >= size) return 0;
    for (unsigned i = 0; i < n; i++)
        if (pic >= others[i].base && pic - others[i].base < others[i].size) return 0;
    return bar1 + (pic - lo);
}
