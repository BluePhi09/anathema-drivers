// c++ -std=c++17 -Wall -o /tmp/t tests/vectors_test.cpp && /tmp/t
// With -DBEFORE: what registerInterruptController did until 1.0.0, which must fail here.
#include "../vectors.h"
#include <cstdio>
#include <vector>

enum { kVectors = 0x200 };      // kAnVectors
struct Controller { const char *name; };

struct Platform {
    Controller *owner[kVectors] = {};
    uint32_t beyond = kVectors, next = 0x70;
    AnVectorVerdict add(Controller &c, uint32_t &first, uint32_t n) {
#ifdef BEFORE
        if (n && !first) { first = next; next += n; }
        for (uint32_t v = first; first && v < first + n && v < kVectors; v++) owner[v] = &c;
        return kAnVectorsGiven;
#else
        return anClaimVectors(owner, (uint32_t)kVectors, &beyond, &c, &first, n);
#endif
    }
    bool has(Controller &c, uint32_t first, uint32_t last) {
        for (uint32_t v = first; v <= last; v++) if (owner[v] != &c) return false;
        return true;
    }
};

static int bad, checks;
#define CHECK(x) (checks++, (x) ? (void)0 : (void)(bad++, printf("line %d: %s\n", __LINE__, #x)))

int main() {
    Controller cpu{"cpu"}, ioapic{"io-apic"}, pci{"IOPCIFamily"}, gpio{"gpio"}, a{"a"}, b{"b"}, c{"c"};

    // a PC without a second controller: the I/O APIC, the processors' controller and IOPCIFamily's, as they register
    Platform pc;
    uint32_t none = 0, apic = 0x40, msi = 0x70, zero = 0;
    CHECK(pc.add(ioapic, apic, 0x18) == kAnVectorsGiven && apic == 0x40);
    CHECK(pc.add(cpu, none, 0) == kAnVectorsGiven && none == 0);
    CHECK(pc.add(pci, msi, 0x190) == kAnVectorsGiven && msi == 0x70);
    CHECK(pc.add(gpio, zero, 0) == kAnVectorsGiven && zero == 0);       // AnathemaAMDGPIO has no numbers
    CHECK(pc.has(ioapic, 0x40, 0x57) && pc.has(pci, 0x70, 0x1ff));
    CHECK(!pc.owner[0x3f] && !pc.owner[0x58] && !pc.owner[0x6f]);

    // AnathemaVMD 1.0.0: 128 numbers, any. The drives' messages went to it.
    uint32_t vmd = 0;
    CHECK(pc.add(a, vmd, 128) == kAnVectorsMoved);
    CHECK(vmd == 0x200);
    CHECK(pc.has(pci, 0x70, 0x1ff));
    uint32_t second = 0;
    CHECK(pc.add(b, second, 128) == kAnVectorsMoved && second == 0x280);

    // AnathemaVMD 1.0.1 names 0x200, on a server once for each VMD: it must get it
    uint32_t named = 0x200;
    CHECK(pc.add(c, named, 128) == kAnVectorsShared && named == 0x200 && pc.has(pci, 0x70, 0x1ff));
    Platform fresh;
    named = 0x200; CHECK(fresh.add(c, named, 128) == kAnVectorsGiven && named == 0x200);
    second = 0x200; CHECK(fresh.add(b, second, 128) == kAnVectorsShared && second == 0x200);

    // one that insists on numbers in use gets none, not even the free ones among them
    uint32_t wants = 0x50;
    CHECK(pc.add(a, wants, 0x20) == kAnVectorsRefused && wants == 0x50);
    CHECK(pc.has(ioapic, 0x40, 0x57) && !pc.owner[0x58] && pc.has(pci, 0x70, 0x1ff));
    wants = 0x1ff; CHECK(pc.add(a, wants, 2) == kAnVectorsRefused && pc.has(pci, 0x1ff, 0x1ff));
    wants = 0xfffffff0; CHECK(pc.add(a, wants, 0x20) == kAnVectorsRefused);
    wants = 0x58; CHECK(pc.add(a, wants, 0x18) == kAnVectorsGiven && pc.has(a, 0x58, 0x6f));
    CHECK(pc.add(pci, msi, 0x190) == kAnVectorsGiven && msi == 0x70);   // the same one once more

    // without IOPCIFamily's: the first choice is the one it always was, and the next one fits in after it
    Platform bare;
    uint32_t x = 0, y = 0, z = 0, w = 0;
    CHECK(bare.add(a, x, 128) == kAnVectorsGiven && x == 0x70);
    CHECK(bare.add(b, y, 128) == kAnVectorsGiven && y == 0xf0);
    CHECK(bare.add(c, z, 0x91) == kAnVectorsMoved && z == 0x200);       // 0x90 are left
    CHECK(bare.add(c, w, 0x90) == kAnVectorsGiven && w == 0x170);
    CHECK(bare.has(a, 0x70, 0xef) && bare.has(b, 0xf0, 0x16f) && bare.has(c, 0x170, 0x1ff));

    // any order, any sizes: nobody loses a number, and those we choose are nobody else's
    uint32_t seed = 1;
    auto rnd = [&](uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; };
    long lost = 0, twice = 0;
    for (int round = 0; round < 20000; round++) {
        Platform p;
        Controller ic[8];
        struct Range { uint64_t first, end; };
        std::vector<Range> given;
        for (int i = 0; i < 8; i++) {
            uint32_t count = rnd(0x120), first = rnd(2) ? 0 : 1 + rnd(0x2ff), asked = first;
            Controller *was[kVectors];
            for (int v = 0; v < kVectors; v++) was[v] = p.owner[v];
            AnVectorVerdict r = p.add(ic[i], first, count);
            for (int v = 0; v < kVectors; v++) lost += was[v] && was[v] != p.owner[v];
            if (r == kAnVectorsRefused || !count) continue;
            if (!asked) for (Range &g : given) twice += first < g.end && g.first < (uint64_t)first + count;
            given.push_back({first, (uint64_t)first + count});
        }
    }
    CHECK(lost == 0);
    CHECK(twice == 0);
    printf("vectors: %d checks, %d wrong; 20000 random rounds: %ld numbers lost, %ld given twice\n", checks, bad, lost, twice);
    return bad != 0;
}
