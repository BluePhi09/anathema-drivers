// c++ -std=c++17 -Wall -o /tmp/t tests/ports_test.cpp && /tmp/t
#include "../ports.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

struct Port {                                           // QEMU's, as the trace of a q35 machine shows it
    uint8_t space[256] = {};
    bool card = true;
    mutable int asked = 0;
    Port() {
        const uint8_t id[] = { 0x36, 0x1b, 0x0c, 0x00, 0x07, 0x04, 0x10, 0x00 };
        memcpy(space, id, sizeof(id));
        space[0x19] = space[0x1a] = 1; space[0x34] = 0x54;
        space[0x54] = 0x10; space[0x55] = 0x48; space[0x48] = 0x05;
        put(0x60, 0x00300606); put(0x64, 0x00110000); put(0x6c, 0x000003c0);
    }
    void put(unsigned reg, uint32_t v) { memcpy(space + reg, &v, 4); }
    uint32_t raw(unsigned reg, unsigned width) const { uint32_t v = 0; memcpy(&v, space + reg, width / 8); return v; }
    uint32_t read(unsigned reg, unsigned width) const {
        return anPortStatus(reg, width, raw(reg, width), [&](unsigned r) { return space[r & 0xff]; }, [&] { asked++; return card; });
    }
    void same() const { for (unsigned w : {8, 16, 32}) for (unsigned r = 0; r < 256; r += w / 8) assert(read(r, w) == raw(r, w)); }
};

int main() {
    Port p;
    assert(p.read(0x66, 16) == 0x2011 && p.read(0x64, 32) == 0x20110000 && p.read(0x67, 8) == 0x20 && p.read(0x66, 8) == 0x11);
    assert(p.read(0x6e, 16) == 0x0040 && p.read(0x6c, 32) == 0x004003c0 && p.read(0x6e, 8) == 0x40 && p.read(0x6f, 8) == 0);
    // all other registers are the port's, and the card is not asked for them
    p.asked = 0;
    for (unsigned w : {8, 16, 32}) for (unsigned r = 0; r < 256; r += w / 8)
        if (!(r <= 0x67 && r + w / 8 > 0x67) && !(r <= 0x6e && r + w / 8 > 0x6e)) assert(p.read(r, w) == p.raw(r, w));
    assert(!p.asked);
    // the card goes, and comes back
    p.card = false; p.same();
    p.card = true; assert(p.read(0x66, 16) == 0x2011 && p.read(0x6e, 16) == 0x0040);
    // a port that says it itself (QEMU's own hot plug) is not asked twice
    Port native; native.put(0x64, 0x20110000); native.put(0x6c, 0x004003c0); native.same(); assert(!native.asked);
    // no list, no express capability, a loop, a port that is gone
    Port none; none.space[6] = 0; none.same();
    Port other; other.space[0x54] = 0x01; other.same();
    Port loop; loop.space[0x54] = 0x01; loop.space[0x55] = 0x54; loop.same();
    Port gone; memset(gone.space, 0xff, 256); gone.same();
    // the extended space is not touched
    assert(anPortStatus(0x166, 16, 0x11, [&](unsigned r) { return p.space[r & 0xff]; }, [] { return true; }) == 0x11);

    auto behind = [](unsigned bus, unsigned secondary) { return anBusBehind(bus, [=](unsigned r) { return r == 0x19 ? secondary : 0; }); };
    assert(behind(0, 1) == 1 && behind(0, 0) == 0 && behind(0x20, 0x21) == 0x21 && behind(0x20, 0x20) == 0 && behind(0, 0xff) == 0);
    puts("ok");
}
