// host test for edp_backlight.h: clang++ -std=gnu++17 -o /tmp/te test_edp_backlight.cpp && /tmp/te
#include "edp_backlight.h"
#include <assert.h>
#include <stdio.h>

int main() {
    EdpBacklightCaps c;
    assert(!edp_caps(0x01, 0, &c) && !c.aux_set);                   // PWM pin only: not for the AUX path
    assert(edp_caps(0x06, 0, &c) && c.two_bytes && c.max == 0xffff);
    assert(edp_caps(0x02, 0, &c) && !c.two_bytes && c.max == 0xff);
    assert(edp_caps(0x02, 0x3000, &c) && c.max == 0xff);            // an 8 bit sink cannot take more
    assert(edp_caps(0x06, 0x3000, &c) && c.max == 0x3000);

    assert(edp_curve(0, 1024) == 0 && edp_curve(1024, 1024) == 65535 && edp_curve(2000, 1024) == 65535 && edp_curve(5, 0) == 0);
    // monotonic, every one of the 1025 positions, and below the straight line in the middle (gamma 2.2)
    uint32_t last = 0;
    for (uint32_t p = 0; p <= 1024; p++) { uint32_t v = edp_curve(p, 1024); assert(v >= last); last = v; }
    assert(edp_curve(512, 1024) < 65535 / 2 && edp_curve(512, 1024) > 65535 / 6);           // 0.5^2.2 = 0.2176
    assert(edp_curve(512, 1024) > 14000 && edp_curve(512, 1024) < 14500);
    assert(edp_curve(32, 1024) == edp_gamma_lut[1]);

    assert(edp_caps(0x06, 0, &c));
    assert(edp_level(&c, 0, 1024, 0) == 0 && edp_level(&c, 0, 1024, 100) == 0);                // off stays off
    assert(edp_level(&c, 1024, 1024, 0) == 0xffff);
    assert(edp_level(&c, 1, 1024, 0) <= 1);                                                    // an OLED dims to almost nothing
    assert(edp_level(&c, 1, 1024, 120) == 120);                                                // a panel that must stay lit
    assert(edp_level(&c, 1024, 1024, 120) == 0xffff);
    EdpBacklightCaps e8; assert(edp_caps(0x02, 0, &e8));
    assert(edp_level(&e8, 1024, 1024, 0) == 0xff && edp_level(&e8, 512, 1024, 0) >= 55 && edp_level(&e8, 512, 1024, 0) <= 56);

    EdpWrite w[4];
    size_t n = edp_enable_plan(&c, 0x1234, w);
    assert(n == 4 && w[0].address == 0x721 && w[0].byte == 0x06 && w[1].address == 0x722 && w[1].byte == 0x12 &&
           w[2].address == 0x723 && w[2].byte == 0x34 && w[3].address == 0x720 && w[3].byte == 1);
    n = edp_enable_plan(&e8, 0x56, w);
    assert(n == 3 && w[1].address == 0x722 && w[1].byte == 0x56 && w[2].address == 0x720);
    EdpWrite l[2];
    assert(edp_level_plan(&c, 0xabcd, l) == 2 && l[0].address == 0x722 && l[0].byte == 0xab && l[1].address == 0x723 && l[1].byte == 0xcd);
    assert(edp_level_plan(&e8, 0x77, l) == 1 && l[0].address == 0x722 && l[0].byte == 0x77);
    assert(edp_off_plan().address == 0x720 && edp_off_plan().byte == 0);
    puts("edp_backlight: ok");
}
