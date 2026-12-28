// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Read-only DisplayPort 1.2-1.4 branch diagnostics. The owner serializes
// AUX access and discards the snapshot on hotplug or link reconfiguration.
// No training, payload allocation, register writes or dock identification.
namespace AnaMST {
using Read = size_t (*)(void *, uint32_t, uint8_t *, size_t);
enum class State { Incomplete, Unsupported, NoMST, Unconfigured, Invalid,
                   Training, Disabled, Enabled };
struct Link {
    uint8_t revision, maxRate, maxLanes, rate, lanes;
    bool capable, enabled;
    uint8_t failedLanes;
    bool aligned;
};
inline bool laneCount(unsigned n) { return n==1 || n==2 || n==4; }
inline bool legacyRate(unsigned n) { return n==6 || n==10 || n==20 || n==30; }

inline State inspect(Read read, void *ctx, Link &result)
{
    result = {};
    uint8_t caps[16], mst, config[2], control, status[3];
    if (!read || read(ctx,0,caps,sizeof caps)!=sizeof caps) return State::Incomplete;
    if ((caps[14]&0x80) && read(ctx,0x2200,caps,sizeof caps)!=sizeof caps)
        return State::Incomplete;
    if (caps[0]<0x12 || caps[0]>0x14) return State::Unsupported;
    if (read(ctx,0x21,&mst,1)!=1) return State::Incomplete;
    Link l{};
    l.revision=caps[0]; l.maxRate=caps[1]; l.maxLanes=caps[2]&31;
    l.capable=(mst&1)!=0;
    if (!l.capable) { result=l; return State::NoMST; }
    if (!legacyRate(l.maxRate) || !laneCount(l.maxLanes)) return State::Unsupported;
    if (read(ctx,0x100,config,2)!=2 || read(ctx,0x111,&control,1)!=1)
        return State::Incomplete;
    l.rate=config[0]; l.lanes=config[1]&31; l.enabled=(control&1)!=0;
    if (!l.rate && !l.lanes) { result=l; return State::Unconfigured; }
    if (!legacyRate(l.rate) || !laneCount(l.lanes) ||
        l.rate>l.maxRate || l.lanes>l.maxLanes) return State::Invalid;
    if (read(ctx,0x202,status,3)!=3) return State::Incomplete;
    for (unsigned i=0;i<l.lanes;++i) {
        const unsigned bits=status[i/2] >> ((i%2)*4);
        if ((bits&7)!=7) l.failedLanes |= uint8_t(1u<<i);
    }
    l.aligned=(status[2]&1)!=0;
    result=l;
    if (l.failedLanes || !l.aligned) return State::Training;
    return l.enabled ? State::Enabled : State::Disabled;
}
}
