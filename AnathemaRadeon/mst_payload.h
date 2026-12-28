// SPDX-License-Identifier: MIT
#pragma once
#include "mst_link.h"

namespace AnaMST {
// DP 1.2-1.4, 8b/10b only. Read the update status followed by slots 1..63.
// A VC payload ID is a link-local identifier, not a downstream port number.
struct Payload {
    uint8_t status, slots[63], occupied, distinct;
};
enum class Snapshot { Unavailable, Unstable, Invalid, Empty, Allocated };

inline bool readSlots(Read read, void *ctx, uint8_t *buf)
{
    for (unsigned i=0;i<64;i+=16)
        if (read(ctx,0x2c0+i,buf+i,16)!=16) return false;
    return true;
}

// Serialize against topology changes in the caller. Two identical samples
// reduce the chance of interpreting a table midway through an update.
using Generation = uint64_t (*)(void *);
inline Snapshot inspectPayload(Read read, Generation generation, void *ctx, Payload &out)
{
    out={};
    if (!generation) return Snapshot::Unavailable;
    const uint64_t start=generation(ctx);
    Link link{};
    if (inspect(read,ctx,link)!=State::Enabled) return Snapshot::Unavailable;
    uint8_t a[64], b[64];
    if (!readSlots(read,ctx,a) || !readSlots(read,ctx,b)) return Snapshot::Unavailable;
    for (unsigned i=0;i<64;++i)
        if (a[i]!=b[i]) return Snapshot::Unstable;
    Link after{};
    if (inspect(read,ctx,after)!=State::Enabled || after.lanes!=link.lanes ||
        after.rate!=link.rate || after.revision!=link.revision) return Snapshot::Unstable;
    Payload p{};
    p.status=a[0];
    uint64_t seen=0;
    for (unsigned i=1;i<64;++i) {
        const unsigned id=a[i];
        if (id>63) return Snapshot::Invalid;
        p.slots[i-1]=uint8_t(id);
        if (!id) continue;
        const uint64_t mask=uint64_t(1)<<id;
        if (!(seen&mask)) ++p.distinct;
        seen|=mask;
        ++p.occupied;
    }
    if (generation(ctx)!=start) return Snapshot::Unstable;
    out=p;
    return p.occupied ? Snapshot::Allocated : Snapshot::Empty;
}
}
