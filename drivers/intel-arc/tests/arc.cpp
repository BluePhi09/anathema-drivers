// SPDX-License-Identifier: MIT
#include "../src/Arc.h"
#include <cassert>
#include <cstdio>
using namespace arc;
int main() {
    assert(!allowed(0) && allowed(1) && !allowed(2));
    for (unsigned id = 0; id < 65536; ++id) {
        Family want = id == 0x56a5 ? Family::dg2 :
                      id == 0x7d55 ? Family::meteor : Family::unknown;
        assert(identify(0x8086, id, 3) == want);
        assert(identify(0x8086, id, 4) == Family::unknown);
        assert(identify(0x1002, id, 3) == Family::unknown);
    }
    constexpr uint64_t base = 0x1000000000ULL;
    constexpr uint64_t size = 4096ULL * 768;
    const Range bar{base, size + 4096};
    const Console v{base + 4097, 1000, 768, 4096, 32};
    const auto match = inspect(bar, v);
    assert(match.status == Status::fits && match.offset == 4096 && match.bytes == size);
    assert(inspect({base, size + 4095}, v).status == Status::outside);
    assert(inspect({base + 8192, size}, v).status == Status::outside);
    assert(inspect({base, 0}, v).status == Status::noBar);
    assert(inspect({0, size}, v).status == Status::noBar);
    assert(inspect({~uint64_t(0) - 7, 10}, v).status == Status::noBar);
    assert(inspect(bar, {}).status == Status::absent);
    assert(inspect(bar, {base, 1024, 768, 4096, 16}).status == Status::unsupported);
    assert(inspect(bar, {base, 1025, 768, 4096, 32}).status == Status::invalid);
    assert(inspect(bar, {base, 1024, 0, 4096, 32}).status == Status::invalid);
    assert(inspect(bar, {base, 1024, ~uint64_t(0), 4096, 32}).status == Status::invalid);
    assert(inspect(bar, {base, ~uint64_t(0), 1, 4, 32}).status == Status::invalid);
    assert(inspect(bar, {base + 2, 1024, 768, 4096, 32}).status == Status::invalid);
    assert(inspect(bar, {base, 1024, 768, 4097, 32}).status == Status::invalid);
    assert(inspect(bar, {base, 1024, 768, 4096, 32}).status == Status::fits);
    // Synthetic addresses. Use a padded pitch for a 2880 x 1800 laptop panel.
    const Range integrated{1ULL << 38, 256ULL << 20};
    constexpr uint64_t pitch = 12288;
    const Console panel{integrated.base, 2880, 1800, pitch, 32};
    auto fit = inspect(integrated, panel);
    assert(fit.status == Status::fits && fit.bytes == pitch * 1800);
    assert(inspect(bar, panel).status == Status::outside);
    assert(inspect(integrated, v).status == Status::outside);
    auto padded = panel;
    padded.base += integrated.bytes - (2880ULL * 4 * 1800);
    assert(inspect(integrated, padded).status == Status::outside);
    puts("PCI ID sweep and console bounds passed");
}
