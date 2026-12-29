// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace x870 {
// USB 2.0 high-speed profile from the physical dock. No serial or MAC data.
inline bool device(const uint8_t *d, unsigned n) {
    return d && n==18 && d[0]==18 && d[1]==1 && d[2]==0x10 && d[3]==2 &&
        !(d[4]|d[5]|d[6]) && d[7]==64 && d[8]==0xda && d[9]==0x0b &&
        d[10]==0x53 && d[11]==0x81 && d[12]==0 && d[13]==0x31 && d[17]==2;
}
// Match the entire descriptor tree in order. Never issue vendor requests or
// guess an alternate setting on hardware that differs from this revision.
// The USB host cache can clear bmAttributes Remote Wakeup, bit 5 at
// byte 7. An exact high-speed replay of 0xa0 was returned as 0x80.
// A cached wake policy difference does not change either interface.
template<unsigned N>
inline bool matches(const uint8_t *p, unsigned n, const uint8_t (&expected)[N]) {
    if (!p || n != N) return false;
    for (unsigned i=0; i<N; ++i) {
        if (i == 7 && p[i] == 0x80 && expected[i] == 0xa0) continue;
        if (p[i] != expected[i]) return false;
    }
    return true;
}
constexpr unsigned vendorBytes = 39;
inline bool vendor(const uint8_t *p, unsigned n) {
    static constexpr uint8_t layout[] = {
        9,2,39,0,1,1,0,0xa0,175,
        9,4,0,0,3,0xff,0xff,0,0,
        7,5,0x81,2,0,2,0,
        7,5,2,2,0,2,0,
        7,5,0x83,3,2,0,8
    };
    static_assert(sizeof(layout)==vendorBytes,"USB descriptor length");
    return matches(p, n, layout);
}
constexpr uint8_t configuration = 2;
constexpr unsigned configBytes = 80;
inline bool ecm(const uint8_t *p, unsigned n) {
    static constexpr uint8_t layout[] = {
        9,2,80,0,2,configuration,0,0xa0,175,
        9,4,0,0,1,2,6,0,5,             // CDC control
        5,0x24,0,0x10,1,               // CDC 1.10
        5,0x24,6,0,1,                  // union
        13,0x24,15,3,0,0,0,0,0xea,5,0,0,0, // Ethernet, 1514 byte segment
        7,5,0x83,3,16,0,8,             // notifications
        9,4,1,0,0,10,0,0,0,            // data idle
        9,4,1,1,2,10,0,0,4,            // data active
        7,5,0x81,2,0,2,0,              // receive
        7,5,2,2,0,2,0                  // transmit
    };
    static_assert(sizeof(layout)==configBytes,"USB descriptor length");
    return matches(p, n, layout);
}
enum class Link { match, unreadable, mismatch };
inline Link compare(uint32_t expected, uint32_t live) {
    if (!live || live==0xffffffffu) return Link::unreadable;
    return live==expected ? Link::match : Link::mismatch;
}
}

namespace x870 {
// Locate standard PCI power management and message interrupt capabilities.
// Treat invalid linked lists as unavailable, with no writes or retries.
struct Power {
    bool valid;
    unsigned state; // 4 means no PM capability
    bool msi, msix;
    uint32_t header;
};
template<class Read> Power power(Read read) {
    auto header=read(4);
    Power result{true,4,false,false,header};
    const Power invalid{false,4,false,false,header};
    if (header==0xffffffffu) return invalid;
    if (!(header & (1u<<20))) return result;
    unsigned pos=read(0x34)&255;
    uint64_t visited=0;
    while (pos) {
        if (pos<0x40 || pos>0xfc || (pos&3)) return invalid;
        auto bit=1ULL<<(pos/4);
        if (visited & bit) return invalid;
        visited|=bit;
        uint32_t cap=read(pos);
        if (cap==0xffffffffu) return invalid;
        switch(cap&255) {
            case 1: {
                if (pos>0xf8 || result.state!=4) return invalid;
                uint32_t pm=read(pos+4);
                if (pm==0xffffffffu) return invalid;
                result.state=pm&3;
                break;
            }
            case 5: result.msi=(cap&(1u<<16))!=0; break;
            case 17: result.msix=(cap&(1u<<31))!=0; break;
        }
        pos=(cap>>8)&255;
    }
    return result;
}
}
