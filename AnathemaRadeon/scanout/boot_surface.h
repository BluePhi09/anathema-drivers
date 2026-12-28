// SPDX-License-Identifier: MIT
#pragma once
#include "mapped_copy.h"

namespace AnaSDMA {
// PCI memory ranges are CPU physical addresses. The owner cookie must be
// resolved from the firmware display path by the caller, never guessed from
// an address after PCI reconfiguration.
struct Aperture {
    uint64_t adapter, base, bytes;
};
struct BootSurface {
    Aperture before;
    uint64_t address, bytes;
    uint32_t width, height, pitch, format; // pitch in bytes
};
struct PinnedSurface {
    Binding binding;
    uint64_t offset; // first byte of the reservation relative to VRAM zero
    Mapping gpu;     // independent GPU VM mapping of this reservation
};

inline bool window(const Aperture &bar)
{
    return bar.adapter && bar.base && bar.bytes && !(bar.bytes & (bar.bytes-1)) &&
           !(bar.base & (bar.bytes-1)) && bar.bytes <= UINT64_MAX-bar.base;
}

// Preserve the VRAM offset across a BAR0 move. A resize, different owner,
// mode change or reset invalidates this handoff and needs a new snapshot.
// The caller must confirm that the live pipe still scans this linear,
// uncompressed surface, and pin its exclusive reservation until completion.
inline bool bootHead(const BootSurface &boot, const Aperture &now,
                     const Space &active, const PinnedSurface &dst, Head &out)
{
    if (!window(boot.before) || !window(now) ||
        boot.before.adapter != now.adapter || active.adapter != now.adapter ||
        boot.before.bytes != now.bytes || !current(active,dst.binding) ||
        !dst.binding.writable || !boot.width || !boot.height ||
        uint64_t(boot.width)*4 > boot.pitch || ((boot.pitch | boot.address) & 3) ||
        (boot.format != 0x42475241 && boot.format != 0x42475258) ||
        boot.address < boot.before.base) return false;

    const uint64_t off = boot.address - boot.before.base;
    const uint64_t full = uint64_t(boot.pitch)*boot.height;
    if (off >= now.bytes || boot.bytes > now.bytes-off || full > boot.bytes ||
        dst.offset > off || (dst.offset & 3) || dst.gpu.bytes > now.bytes-dst.offset ||
        !dst.gpu.va || ((dst.gpu.va | dst.gpu.bytes) & 3) || dst.gpu.va >= active.end ||
        dst.gpu.bytes > active.end-dst.gpu.va) return false;
    const uint64_t delta = off - dst.offset;
    if (delta > dst.gpu.bytes || boot.bytes > dst.gpu.bytes-delta) return false;

    out = {{dst.gpu.va+delta,full},boot.width,boot.height,boot.pitch,boot.format};
    return true;
}

inline size_t planBootCopy(const Discovery &ip, const AnaScanoutFrame &frame,
                           const BootSurface &boot, const Aperture &now,
                           const Space &active, const Binding &src,
                           const Mapping *spans, size_t count,
                           const PinnedSurface &dst, uint32_t *out, size_t capacity)
{
    Head head{};
    if (ip.engine != Engine::V60 || !ip.graphics.matches(11,0) ||
        !ip.sdma.matches(6,0) || !bootHead(boot,now,active,dst,head)) return 0;
    // Reject aliasing anywhere in the reserved object, including padding
    // before the visible surface. planMapped checks the visible range.
    if (!spans) return 0;
    for (size_t i=0; i<count; ++i) {
        const Mapping &s = spans[i];
        if (s.va >= active.end || s.bytes > active.end-s.va ||
            (s.va < dst.gpu.va+dst.gpu.bytes && dst.gpu.va < s.va+s.bytes))
            return 0;
    }
    return planMapped(ip,frame,active,src,spans,count,dst.binding,head,out,capacity);
}
}
