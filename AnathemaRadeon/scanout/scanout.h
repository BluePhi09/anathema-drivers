// SPDX-License-Identifier: MIT
#pragma once
#include "discovery.h"
#include "../../AnathemaFB/AnaScanout.h"

namespace AnaSDMA {
// GPU virtual mappings supplied by the caller, for one address space.
// The original memory descriptor must stay pinned until the copy completes.
// Do not interpret frame.pa (a host address) as a GPU virtual address.
struct Mapping { uint64_t va, bytes; };
struct Head { Mapping storage; uint32_t width, height, pitch, format; };

inline bool compatible(const Discovery &ip, const AnaScanoutFrame &frame, const Head &dst)
{
    if (!ip.graphics.major ||
        !((ip.engine == Engine::V52 && ip.sdma.matches(5,2)) ||
          (ip.engine == Engine::V60 && ip.sdma.matches(6,0)))) return false;
    // Raw copies cannot scale, decompress, detile or convert pixel formats.
    if (frame.addressFormat || frame.compression || !frame.w || !frame.h ||
        frame.w != dst.width || frame.h != dst.height || frame.format != dst.format ||
        (frame.format != 0x42475241 && frame.format != 0x42475258)) return false;
    const uint64_t row = uint64_t(frame.w)*4;
    if (row > frame.stride || frame.need != uint64_t(frame.h-1)*frame.stride + row) return false;
    return true;
}

inline size_t planScanout(const Discovery &ip, const AnaScanoutFrame &frame,
                          Mapping source, const Head &dst, uint32_t *out, size_t capacity)
{
    if (!compatible(ip,frame,dst)) return 0;
    if (!source.va || source.bytes > UINT64_MAX-source.va ||
        frame.mdOffset > source.bytes || frame.need > source.bytes-frame.mdOffset) return 0;
    Surface src{source.va+frame.mdOffset,frame.need,frame.stride};
    Surface target{dst.storage.va,dst.storage.bytes,dst.pitch};
    return copy32(ip.engine,src,target,frame.w,frame.h,out,capacity);
}
}
