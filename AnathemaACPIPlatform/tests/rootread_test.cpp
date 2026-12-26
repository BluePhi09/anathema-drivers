// c++ -std=c++17 -Wall -o /tmp/t tests/rootread_test.cpp && /tmp/t
// The reads of a whole made-up PC: a real one must get its devices' own answers, with no access to the hardware more.
#include "../rootread.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <vector>

struct Function {
    uint8_t space[256] = {};
    Function(uint32_t id = 0xffffffff) { put(0, id); }
    void put(unsigned reg, uint32_t v) { memcpy(space + reg, &v, 4); }
    // four capabilities of one kind, linked from the highest to the lowest, as QEMU does it
    void descending() {
        space[6] = 0x10; space[0x34] = 0x84;
        for (unsigned at : {0x84, 0x70, 0x60, 0x50}) { space[at] = 9; space[at + 1] = at == 0x84 ? 0x70 : at == 0x50 ? 0 : at - 0x10; }
    }
    // a port with its express capability at 0x54, its link down and its slot empty
    void port(uint8_t behind) {
        space[6] = 0x10; space[0x19] = behind; space[0x34] = 0x54; space[0x54] = 0x10;
        put(0x64, 0x00110000); put(0x6c, 0x000003c0);
    }
};

struct Access { unsigned id, reg, width; bool operator==(const Access &o) const { return id == o.id && reg == o.reg && width == o.width; } };

static AnRootKnown known;
static std::map<unsigned, Function> pc;
static std::vector<Access> asked;
static unsigned found;

static unsigned at(unsigned bus, unsigned dev, unsigned fn) { return bus << 8 | dev << 3 | fn; }
static uint32_t raw(unsigned bus, unsigned dev, unsigned fn, unsigned reg, unsigned width) {
    asked.push_back({ at(bus, dev, fn), reg, width });
    uint32_t v = 0xffffffff >> (32 - width);
    auto f = pc.find(at(bus, dev, fn));
    if (f != pc.end()) { v = 0; memcpy(&v, f->second.space + reg, width / 8); }
    return v;
}
static uint32_t own(unsigned id, unsigned reg, unsigned width) { return raw(id >> 8, id >> 3 & 31, id & 7, reg, width); }
static uint32_t shown(unsigned id, unsigned reg, unsigned width) {
    return anRootRead(known, id >> 8, id >> 3 & 31, id & 7, reg, width, raw, [](unsigned behind) { found = behind; });
}
// every read gives the function's own answer; with `alone`, the hardware also sees that one read and nothing else
static void untouched(unsigned id, bool alone) {
    for (unsigned w : {32, 16, 8}) for (unsigned r = 0; r < 256; r += w / 8) {
        asked.clear();
        uint32_t v = shown(id, r, w);
        if (alone) assert(asked.size() == 1 && asked[0] == (Access{ id, r, w }));
        assert(v == own(id, r, w));
    }
}
static void nothingKnown() {
    for (unsigned i = 0; i < 0x10000 / 32; i++) assert(!known.virtio[i] && !known.qemuPorts[i]);
}

int main() {
    // A real PC: each vendor there can be, in turn, on a device whose lists would be reordered and whose port would be
    // corrected if it were taken for one of QEMU's. The device numbers include QEMU's own.
    const unsigned here = at(0, 3, 0);
    for (unsigned vendor = 0; vendor < 0xffff; vendor++) {
        if (vendor == 0x1af4 || vendor == 0x1b36) continue;
        Function f(0x000c0000 | vendor);
        if (vendor & 1) f.descending(); else f.port(1);
        pc[here] = f; pc[at(1, 0, 0)] = Function(0x10000000 | vendor);
        for (unsigned w : {32, 16}) {
            asked.clear();
            assert(shown(here, 0, w) == own(here, 0, w) && asked.size() == 2);  // the second one is own()'s
        }
        for (Access a : { Access{ here, 0x34, 8 }, { here, 0x34, 32 }, { here, 0x70, 16 }, { here, 0x84, 32 }, { here, 0x64, 32 },
                          { here, 0x66, 16 }, { here, 0x6e, 16 } }) {
            asked.clear();
            uint32_t v = shown(a.id, a.reg, a.width);
            assert(asked.size() == 1 && asked[0] == a && v == own(a.id, a.reg, a.width));
        }
    }
    nothingKnown();
    // all registers and widths, on every function number of a PC, from real makers
    pc.clear();
    const uint32_t ids[] = { 0x9a098086, 0x14421022, 0x812510ec, 0x1c8c10de, 0xa80a144d, 0x361b000c, 0xf41a1000, 0x1af48086, 0x1b368086 };
    unsigned n = 0;
    for (unsigned id = 0; id < 0x10000; id += 0x101, n++) {
        Function f(ids[n % 9]);
        if (n & 1) f.descending(); else f.port((id >> 8) + 1);
        pc[id] = f; untouched(id, true);
    }
    nothingKnown();
    assert(!found);

    // QEMU: a virtio device's list in ascending order, its neighbours' and the same place on the next bus not
    pc.clear();
    const unsigned virtio = at(0, 4, 1);
    for (unsigned id : { virtio, virtio - 1, virtio + 1, virtio ^ 0x100, virtio ^ 0x20, virtio ^ 0x10, virtio ^ 0x8 }) {
        pc[id] = Function(id == virtio ? 0x10411af4 : 0x15338086); pc[id].descending();
    }
    for (auto &f : pc) shown(f.first, 0, 32);
    assert(shown(virtio, 0x34, 8) == 0x50 && shown(virtio, 0x51, 8) == 0x60 && shown(virtio, 0x84, 16) == 9);
    for (auto &f : pc) if (f.first != virtio) untouched(f.first, true);
    // it doesn't answer for a while and is still known; then a real card is in its place
    Function was = pc[virtio];
    pc.erase(virtio); assert(shown(virtio, 0, 32) == 0xffffffff);
    pc[virtio] = was; assert(shown(virtio, 0x34, 8) == 0x50);
    pc[virtio] = Function(0x15338086); pc[virtio].descending();
    shown(virtio, 0, 16); untouched(virtio, true); nothingKnown();
    // a read of 16 bits is enough to know it, one of 8 bits says nothing about the vendor
    pc[virtio] = was; shown(virtio, 0, 8); nothingKnown();
    shown(virtio, 0, 16); assert(shown(virtio, 0x34, 8) == 0x50);
    shown(virtio, 0, 8); assert(shown(virtio, 0x34, 8) == 0x50);

    // QEMU's port with a card, without one, and with the card in another slot than the port's own number
    pc.clear(); memset((void *)&known, 0, sizeof(known));
    pc[0] = Function(0x29c08086);
    const unsigned port = at(0, 28, 2);
    pc[port] = Function(0x000c1b36); pc[port].port(5); pc[at(5, 0, 0)] = Function(0x10d38086);
    shown(port, 0, 32);
    assert(shown(port, 0x66, 16) == 0x2011 && shown(port, 0x6e, 16) == 0x0040 && found == 5);
    pc[at(5, 28, 2)] = pc[at(5, 0, 0)]; pc.erase(at(5, 0, 0)); found = 0;
    untouched(port, false); assert(!found);
    pc[at(5, 0, 0)] = Function(0x10d38086); shown(port, 0, 16);
    assert(shown(port, 0x66, 16) == 0x2011);                                    // learnt from the vendor alone, too
    pc[port].space[0x19] = 0; untouched(port, false);                           // no bus number yet, as after sleep
    // another of QEMU's devices is no port, and a real port in its place is not one either
    for (uint32_t id : { 0x000d1b36u, 0x000e1b36u, 0x00101b36u, 0x1b36000cu, 0x9a098086u }) {
        pc[port] = Function(0x000c1b36); shown(port, 0, 32);
        pc[port] = Function(id); pc[port].port(5);
        shown(port, 0, 16); found = 0; untouched(port, false); assert(!found); nothingKnown();
    }
    puts("ok");
}
