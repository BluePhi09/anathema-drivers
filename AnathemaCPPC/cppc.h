// AMD's Collaborative Processor Performance Control registers (CPUID 8000_0008 EBX bit 27), one set per logical
// processor except for the enable bit, which is the package's. Performance is an abstract 8-bit scale: the firmware's
// limits are in the capability register, and the processor picks the frequency between the requested minimum and
// maximum by itself.
#pragma once
#include <stdint.h>

enum {
    kMsrCppcCap = 0xC00102B0,      // highest 31:24, nominal 23:16, lowest nonlinear 15:8, lowest 7:0
    kMsrCppcEnable = 0xC00102B1,   // bit 0, stays set until the next reset
    kMsrCppcRequest = 0xC00102B3,  // energy preference 31:24, desired 23:16, minimum 15:8, maximum 7:0
};

// 0 is performance, 0xff is power saving. Measured on a Ryzen AI 7 350 under a light load, against CPPC off: 0 costs
// 4 W more, 0x80 0.7 W more for most of the speed, and 0xff is no faster than CPPC off.
enum { kCppcEpp = 0x80 };

// The request for a processor with this capability: its whole useful range, no desired value (the processor
// decides). 0 when the capability makes no sense, as from a hypervisor that answers unknown MSRs with zeros.
static inline uint32_t cppcRequest(uint32_t cap) {
    uint32_t highest = cap >> 24, nominal = cap >> 16 & 0xff, nonlinear = cap >> 8 & 0xff, lowest = cap & 0xff;
    if (!lowest || nonlinear < lowest || nominal < nonlinear || highest < nominal) return 0;
    return (uint32_t)kCppcEpp << 24 | nonlinear << 8 | highest;
}
