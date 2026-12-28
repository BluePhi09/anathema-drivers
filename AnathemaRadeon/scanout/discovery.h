// SPDX-License-Identifier: MIT
#pragma once
#include "sdma.h"
extern "C" {
#include "../probe/radeon_probe.h"
}

namespace AnaSDMA {
struct Version {
    uint8_t major, minor, revision;
    bool matches(unsigned a, unsigned b) const { return major == a && minor == b; }
};
struct Discovery {
    Version graphics, sdma;
    Engine engine;
};

// Accept a complete, successful P0 discovery result for this PCI function.
// A match identifies a packet format only. It never enables a device.
inline Discovery identify(uint16_t vendor, uint16_t device, const rp_result &table)
{
    if (vendor != 0x1002 || (device != 0x744c && device != 0x13c0) ||
        table.ip_version < 3 || table.ip_version > 4 || !table.num_dies ||
        table.num_dies > 16 || table.count < 2 || table.count >= RP_MAX_BLOCKS)
        return {}; // a full P0 array may have truncated later entries
    Discovery ip{};
    for (int i=0; i<table.count; ++i) {
        const rp_block &b=table.block[i];
        if (b.die || b.instance || (b.hw_id!=11 && b.hw_id!=42)) continue;
        Version &v=b.hw_id==11 ? ip.graphics : ip.sdma;
        if (v.major || !b.major || !b.num_base || b.harvest) return {};
        v={b.major,b.minor,b.revision};
    }
    if (device==0x744c && ip.graphics.matches(11,0) && ip.sdma.matches(6,0))
        ip.engine=Engine::V60;
    else if (device==0x13c0 && ip.graphics.matches(10,3) && ip.sdma.matches(5,2))
        ip.engine=Engine::V52;
    else return {};
    return ip;
}

// P0 may have decoded earlier records before rejecting a later die.
// Check its return value before consuming any version or exposing a plan.
// Scratch belongs to the caller so the table stays off the kernel stack.
inline Discovery discover(uint16_t vendor, uint16_t device, const uint8_t *binary,
                          size_t length, rp_result &scratch)
{
    scratch.count=0;
    if (!binary || rp_parse_discovery(binary,length,&scratch,nullptr,0)!=0) {
        scratch.count=0;
        return {};
    }
    return identify(vendor,device,scratch);
}
}
