// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace arc {
constexpr const char *bootSwitch = "anarcprobe";
inline bool allowed(uint32_t bootArg) { return bootArg == 1; }
enum class Family { unknown, dg2, meteor };
inline Family identify(uint16_t vendor, uint16_t device, uint8_t baseClass) {
    if (vendor != 0x8086 || baseClass != 0x03) return Family::unknown;
    switch (device) {
        case 0x56a5: return Family::dg2;
        case 0x7d55: return Family::meteor;
        default: return Family::unknown;
    }
}
struct Range { uint64_t base, bytes; };
struct Console { uint64_t base, width, height, pitch, depth; };
enum class Status { absent, unsupported, invalid, noBar, outside, fits };
struct Layout { Status status; uint64_t offset, bytes; };

// Compare the complete pitched surface, including any padding on the last row.
// Subtraction after checking the lower bound avoids wrapping a physical address.
inline Layout inspect(Range bar, Console v) {
    const uint64_t limit = ~uint64_t(0);
    const uint64_t address = v.base & ~uint64_t(1);
    if (!address) return {Status::absent, 0, 0};
    if (v.depth != 32) return {Status::unsupported, 0, 0};
    if (!v.width || !v.height || v.width > v.pitch / 4 || v.pitch % 4 ||
        v.pitch > limit / v.height || address % 4)
        return {Status::invalid, 0, 0};
    const uint64_t bytes = v.pitch * v.height;
    if (!bar.base || !bar.bytes || bar.bytes - 1 > limit - bar.base)
        return {Status::noBar, 0, 0};
    if (address < bar.base || bytes > bar.bytes || address - bar.base > bar.bytes - bytes)
        return {Status::outside, 0, 0};
    return {Status::fits, address - bar.base, bytes};
}
inline const char *describe(Status s) {
    switch (s) {
        case Status::absent: return "no-console";
        case Status::unsupported: return "unsupported-depth";
        case Status::invalid: return "invalid-layout";
        case Status::noBar: return "no-usable-bar2";
        case Status::outside: return "outside-bar2";
        case Status::fits: return "fits-bar2";
    }
    return "unknown";
}
}
