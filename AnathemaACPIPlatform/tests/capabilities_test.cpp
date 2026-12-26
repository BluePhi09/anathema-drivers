// c++ -std=c++17 -Wall -o /tmp/t tests/capabilities_test.cpp && /tmp/t
#include "../capabilities.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

struct Device {
    uint8_t space[256] = {};
    Device(std::vector<std::pair<uint8_t, uint8_t>> list) {       // {offset, ID} in the order the device links them
        space[0] = 0xf4; space[1] = 0x1a; space[6] = 0x10;
        uint8_t *link = &space[0x34];
        for (auto c : list) { *link = c.first; space[c.first] = c.second; space[c.first + 2] = 0xa5; space[c.first + 3] = 0x5a; link = &space[c.first + 1]; }
        *link = 0;
    }
    uint32_t raw(unsigned reg, unsigned width) const { uint32_t v = 0; memcpy(&v, space + reg, width / 8); return v; }
    uint32_t read(unsigned reg, unsigned width) const {
        return anOrderedCapabilities(reg, width, raw(reg, width), [&](unsigned r) { return space[r]; });
    }
    std::vector<unsigned> walk(unsigned width) const {
        std::vector<unsigned> seen;
        auto byte = [&](unsigned r) { unsigned a = r & ~(width / 8 - 1); return read(a, width) >> (8 * (r - a)) & 0xff; };
        for (unsigned at = byte(0x34); at && seen.size() < 64; at = byte(at + 1)) seen.push_back(at);
        return seen;
    }
    void same() const { for (unsigned w : {8, 16, 32}) for (unsigned r = 0; r < 256; r += w / 8) assert(read(r, w) == raw(r, w)); }
};

int main() {
    // virtio-net-pci on QEMU's q35: MSI-X first, the vendor capabilities from the top down
    Device net({{0x98, 0x11}, {0x84, 9}, {0x70, 9}, {0x60, 9}, {0x50, 9}, {0x40, 9}});
    const std::vector<unsigned> up = {0x40, 0x50, 0x60, 0x70, 0x84, 0x98};
    for (unsigned w : {8, 16, 32}) assert(net.walk(w) == up);
    // only the links differ: IDs, contents and all other registers are the device's
    for (unsigned r = 0; r < 256; r++) {
        bool link = r == 0x34;
        for (unsigned c : up) link |= r == c + 1;
        assert(link || net.read(r, 8) == net.space[r]);
    }
    // in order already, no list, one capability at the very end
    Device({{0x40, 1}, {0x50, 9}, {0xfc, 9}}).same();
    Device({{0xfc, 9}}).same();
    Device none({{0x50, 9}, {0x40, 9}}); none.space[6] = 0; none.same();
    // a list with a loop, one that leaves its area, and a device that is gone (all ones): as they are
    Device loop({{0x50, 9}, {0x40, 9}}); loop.space[0x41] = 0x50; loop.same();
    Device low({{0x50, 9}, {0x40, 9}}); low.space[0x41] = 0x10; low.same();
    Device gone({}); memset(gone.space, 0xff, 256); gone.same();
    // the extended space is not touched
    assert(anOrderedCapabilities(0x100, 32, 0x12345678, [&](unsigned r) { return net.space[r & 0xff]; }) == 0x12345678);
    puts("capabilities: ok");
}
