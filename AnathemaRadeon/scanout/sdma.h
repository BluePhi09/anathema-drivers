// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Offline encoder for the common SDMA 5.2 / 6.0 linear-copy packet.
// Addresses are GPU virtual addresses of distinct validated allocations,
// never host pointers or BAR addresses. The caller owns address-space checks,
// residency and synchronization. No ring submission or device access here.
namespace AnaSDMA {
enum class Engine { Unknown, V52, V60 };
struct Surface { uint64_t va, bytes; uint32_t pitch; };
constexpr uint32_t limit = 1u << 22;
constexpr size_t words = 7;
static inline bool valid(Surface s, uint32_t row, uint32_t rows)
{
    if (!s.va || (s.va & 3) || (s.pitch & 3) || !row || !rows || s.pitch < row) return false;
    if (s.bytes > UINT64_MAX - s.va || s.bytes < row) return false;
    return rows - 1 <= (s.bytes - row) / s.pitch;
}
// Return dword count or zero with the output untouched. Cropped or padded
// surfaces copy exactly the visible pixels, leaving row padding unchanged.
static inline size_t copy32(Engine engine, Surface src, Surface dst, uint32_t width,
                            uint32_t height, uint32_t *out, size_t capacity)
{
    if ((engine != Engine::V52 && engine != Engine::V60) || !out || width > UINT32_MAX / 4) return 0;
    const uint32_t row = width * 4;
    if (!valid(src,row,height) || !valid(dst,row,height)) return 0;
    if (src.va < dst.va + dst.bytes && dst.va < src.va + src.bytes) return 0;
    const bool flat = src.pitch == row && dst.pitch == row;
    const uint64_t n = flat ? uint64_t(row) * height : row;
    const uint64_t lines = flat ? 1 : height;
    const uint64_t chunks = 1 + (n - 1) / limit;
    if (chunks > capacity / words / lines) return 0;
    size_t used = 0;
    for (uint64_t y=0; y<lines; ++y) {
        for (uint64_t off=0; off<n; off+=limit) {
            const uint64_t a = src.va + y * src.pitch + off;
            const uint64_t b = dst.va + y * dst.pitch + off;
            const uint32_t count = n-off > limit ? limit : uint32_t(n-off);
            const uint32_t packet[words] = {1, count-1, 0, uint32_t(a), uint32_t(a>>32),
                                             uint32_t(b), uint32_t(b>>32)};
            for (auto v : packet) out[used++] = v;
        }
    }
    return used;
}
}
