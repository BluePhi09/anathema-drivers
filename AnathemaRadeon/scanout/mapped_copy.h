// SPDX-License-Identifier: MIT
#pragma once
#include "scanout.h"

namespace AnaSDMA {
// A VM owner supplies immutable snapshots and canonical backing object IDs.
// The owner must keep mappings pinned and unchanged through fence completion.
struct Space {
    uint64_t adapter, vm, generation, end; // exclusive GPU VA ceiling
};
struct Binding {
    Space space;
    uint64_t backing;
    bool resident, readable, writable;
};
inline bool current(const Space &s, const Binding &b)
{
    return s.adapter && s.vm && s.generation && b.backing && b.resident &&
           s.adapter == b.space.adapter && s.vm == b.space.vm &&
           s.generation == b.space.generation && s.end == b.space.end;
}

// Source spans describe consecutive descriptor bytes in logical order.
// GPU VAs can be disjoint. The head has one contiguous writable mapping.
// Never derive a GPU address from an IOSurface physical address or PCI BAR.
// Inputs must be stable and disjoint from out. No allocation or submission.
inline size_t planMapped(const Discovery &ip, const AnaScanoutFrame &f,
                         const Space &active, const Binding &src,
                         const Mapping *spans, size_t count,
                         const Binding &dst, const Head &head,
                         uint32_t *out, size_t capacity)
{
    if (!out || !spans || !count || !compatible(ip,f,head) ||
        !current(active,src) || !current(active,dst) || !src.readable ||
        !dst.writable || src.backing == dst.backing ||
        (f.mdOffset & 3) || (f.stride & 3)) return 0;
    const uint32_t row = f.w * 4; // compatible checked against 32-bit stride
    const Mapping d = head.storage;
    if (!valid({d.va,d.bytes,head.pitch},row,f.h) || d.va+d.bytes > active.end) return 0;
    uint64_t bytes = 0;
    for (size_t i=0; i<count; ++i) {
        const Mapping m = spans[i];
        if (!m.va || !m.bytes || ((m.va | m.bytes) & 3) ||
            m.va >= active.end || m.bytes > active.end-m.va ||
            (m.va < d.va+d.bytes && d.va < m.va+m.bytes) ||
            m.bytes > UINT64_MAX-bytes) return 0;
        bytes += m.bytes;
    }
    if (f.mdOffset > bytes || f.need > bytes-f.mdOffset) return 0;
    if (count == 1) return planScanout(ip,f,spans[0],head,out,capacity);

    // Count first so even a short final packet buffer leaves out untouched.
    const bool flat = f.stride == row && head.pitch == row;
    const uint32_t lines = flat ? 1 : f.h;
    if (lines > capacity / words) return 0;
    size_t used = 0;
    for (unsigned pass=0; pass<2; ++pass) {
        used = 0;
        size_t i = 0;
        uint64_t offset = f.mdOffset;
        for (uint32_t y=0; y<lines; ++y) {
            uint64_t left = flat ? f.need : row;
            uint64_t target = d.va + uint64_t(y)*head.pitch;
            while (left) {
                while (offset >= spans[i].bytes) {
                    offset -= spans[i].bytes;
                    ++i; // descriptor coverage proved above
                }
                const Mapping m = spans[i];
                const uint64_t room = m.bytes-offset;
                const uint64_t n = left < room ? left : room;
                const uint32_t chunk = uint32_t(n < limit ? n : limit);
                if (capacity-used < words) return 0;
                if (pass) {
                    Surface a{m.va+offset,chunk,chunk}, b{target,chunk,chunk};
                    if (!copy32(ip.engine,a,b,chunk/4,1,out+used,words)) return 0;
                }
                used += words;
                offset += chunk;
                target += chunk;
                left -= chunk;
            }
            if (y+1 < lines) offset += f.stride-row;
        }
    }
    return used;
}
}
