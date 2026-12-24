// host test for cppc.h: clang++ -std=gnu++17 -o /tmp/t test.cpp && /tmp/t
#include "cppc.h"
#include <assert.h>
#include <stdio.h>

int main() {
    // capabilities of a Ryzen AI 7 350: its best Zen 5 core and a Zen 5c core
    assert(cppcRequest(0xd04d1818) == 0x800018d0);
    assert(cppcRequest(0x874d1818) == 0x80001887);
    // minimum is the lowest nonlinear level, not the lowest
    assert(cppcRequest(0xff64280a) == 0x800028ff);

    assert(!cppcRequest(0));            // no register behind the bit
    assert(!cppcRequest(0xffffffff - 0xff));    // no lowest level
    assert(!cppcRequest(0x404d1818));   // highest below nominal
    assert(!cppcRequest(0xd0104018));   // nominal below nonlinear
    assert(!cppcRequest(0xd04d1018));   // nonlinear below lowest

    // never above the firmware's highest level, never below its lowest
    for (uint32_t cap = 0; cap < 0xfff00000; cap += 0x000f1357) {
        uint32_t r = cppcRequest(cap);
        assert(!r || ((r & 0xff) == cap >> 24 && (r >> 8 & 0xff) >= (cap & 0xff) && (r >> 8 & 0xff) <= (r & 0xff) && !(r >> 16 & 0xff)));
    }
    puts("cppc: ok");
}
