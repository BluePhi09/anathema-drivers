// bootpiccheck.cpp: host check of src/kext/bootpic.h (build.sh runs it): the kept picture and the line of text on screens of other sizes.
// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/kext/bootpic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "bootpiccheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

struct Mem {                    // a surface with a wide pitch and a guard on both sides
    std::vector<uint32_t> m; uint32_t w, h, p; PicScreen s;
    Mem(uint32_t w_, uint32_t h_) : m((size_t)(w_ + 64) * h_ + 2048, 0xabcdef), w(w_), h(h_), p(w_ + 64), s{ m.data() + 1024, p * 4, w_, h_ }
    { for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) at(x, y) = 0; }
    uint32_t &at(uint32_t x, uint32_t y) { return m[1024 + (size_t)y * p + x]; }
    bool guards() { for (uint32_t i = 0; i < 1024; i++) if (m[i] != 0xabcdef || m[m.size() - 1 - i] != 0xabcdef) return false;
                    for (uint32_t y = 0; y < h; y++) for (uint32_t x = w; x < p; x++) if (m[1024 + (size_t)y * p + x] != 0xabcdef) return false;
                    return true; }
};

int main()
{
    uint32_t k, x, y;
    CHECK(picPlace(1280, 800, 1440, 900, &k, &x, &y) && k == 1 && x == 80 && y == 50);
    CHECK(picPlace(1024, 768, 3840, 2160, &k, &x, &y) && k == 2 && x == 896 && y == 312);
    CHECK(picPlace(1920, 1080, 1920, 1080, &k, &x, &y) && k == 1 && !x && !y);
    CHECK(!picPlace(1920, 1200, 1920, 1080, &k, &x, &y));
    CHECK(!picPlace(0, 0, 1920, 1080, &k, &x, &y));

    unsigned char font[256 * 16];
    for (int c = 0; c < 256; c++) memset(font + c * 16, c == ' ' ? 0 : 0x0f, 16);        // left half of every cell
    const struct { uint32_t w, h, pw, ph; } size[] = { { 1440, 900, 1280, 800 }, { 3840, 2160, 1024, 768 }, { 640, 480, 640, 480 }, { 800, 600, 1280, 800 }, { 64, 48, 64, 48 }, { 7, 5, 3, 2 } };
    for (const auto &z : size) {
        Mem s(z.w, z.h), pic(z.pw, z.ph);
        CHECK(z.w < 64 || z.h < 64 || picDark(s.s));
        for (uint32_t b = 0; b < z.ph; b++) for (uint32_t a = 0; a < z.pw; a++) pic.at(a, b) = 0x400000 | b << 12 | a;
        const bool fits = z.pw <= z.w && z.ph <= z.h;
        CHECK(picDraw(s.s, (const uint32_t *)pic.s.va, pic.s.pitch, z.pw, z.ph) == fits);
        if (fits) {
            picPlace(z.pw, z.ph, z.w, z.h, &k, &x, &y);
            CHECK(s.at(x, y) == pic.at(0, 0));
            CHECK(s.at(x + z.pw * k - 1, y + z.ph * k - 1) == pic.at(z.pw - 1, z.ph - 1));
            CHECK(!x || !s.at(x - 1, y));
            CHECK(z.w < 64 || z.h < 64 || !picDark(s.s));
        }
        CHECK(s.guards());
        picLine(s.s, font, "Starting macOS...");
        picLine(s.s, font, "");
        picLine(s.s, font, "A line that is much longer than the narrowest of these screens can show, which has to be cut and not written past the end of anything");
        CHECK(s.guards());
    }
    Mem s(1440, 900);
    picLine(s.s, font, "ab c");
    uint32_t lit = 0, left = ~0u, right = 0;
    for (uint32_t b = 0; b < s.h; b++) for (uint32_t a = 0; a < s.w; a++) if (s.at(a, b)) { lit++; if (a < left) left = a; if (a > right) right = a; }
    CHECK(lit == 3 * 4 * 16 && left == (1440 - 32) / 2 && right == left + 24 + 3);
    // Apple's logo alone, in the middle, is something to see; the text cursor in the corner is not
    Mem t(1920, 1080);
    for (uint32_t b = 0; b < 16; b++) for (uint32_t a = 0; a < 8; a++) t.at(a, b) = 0xffffff;
    CHECK(picDark(t.s));
    for (uint32_t b = 500; b < 580; b++) for (uint32_t a = 920; a < 1000; a++) t.at(a, b) = 0xffffff;
    CHECK(!picDark(t.s));
    // the kernel's bar as it was read from a screen: 234 x 6, light 0xcc, track 0x26 with lighter edges, round ends
    const auto drawBar = [](Mem &p, uint32_t done) {
        const uint32_t x0 = (p.w - 234) / 2, y0 = p.h * 9 / 10;
        for (uint32_t b = 0; b < 6; b++) for (uint32_t a = 0; a < 234; a++) {
            const bool edge = !b || b == 5;
            if (edge && (!a || a == 233)) continue;
            p.at(x0 + a, y0 + b) = a < done ? (edge && a == 1 ? 0x747474 : !a ? 0xbebebe : 0xcccccc) : a >= 232 ? 0x272727 : edge ? 0x3d3d3d : 0x262626;
        }
    };
    const struct { uint32_t w, h, pw, ph; } on[] = { { 1440, 900, 1280, 800 }, { 1920, 1080, 1920, 1080 }, { 3840, 2160, 1024, 768 } };
    for (const auto &z : on) for (uint32_t done : { 0u, 1u, 74u, 150u, 233u }) {
        Mem pic(z.pw, z.ph), o(z.w, z.h);
        drawBar(pic, done);
        for (uint32_t b = 380; b < 420; b++) for (uint32_t a = z.pw / 2 - 60; a < z.pw / 2 + 60; a++) pic.at(a, b) = 0xffffff;     // the PC maker's logo
        uint32_t *px = (uint32_t *)pic.s.va;
        PicBar bar = {};
        CHECK(picBar(px, pic.s.pitch, z.pw, z.ph, &bar));
        CHECK(bar.x == (z.pw - 234) / 2 && bar.y == z.ph * 9 / 10 && bar.w == 234 && bar.h == 6 && bar.done == done);
        CHECK(picDraw(o.s, px, pic.s.pitch, z.pw, z.ph));
        std::vector<uint32_t> before = o.m;
        CHECK(picBarGrow(o.s, px, pic.s.pitch, z.pw, z.ph, &bar, done + 20));
        uint32_t light = 0, elsewhere = 0;
        picPlace(z.pw, z.ph, z.w, z.h, &k, &x, &y);
        for (uint32_t a = 0; a < 234; a++) light += o.at(x + (bar.x + a) * k + k - 1, y + (bar.y + 3) * k + k - 1) == 0xcccccc;
        CHECK(light == (done == 233 ? 232 : done + 19));
        for (uint32_t b = 0; b < o.h; b++) for (uint32_t a = 0; a < o.w; a++)
            if (o.at(a, b) != before[1024 + (size_t)b * o.p + a]) elsewhere += a < x + (bar.x + done) * k || a >= x + (bar.x + done + 20) * k || b < y + bar.y * k || b >= y + (bar.y + 6) * k;
        CHECK(!elsewhere && o.guards() && pic.guards());
        Mem again(z.w, z.h);                    // the picture has it too: put back later, it doesn't jump
        picDraw(again.s, px, pic.s.pitch, z.pw, z.ph);
        CHECK(again.m == o.m);
        o.m = before;                           // somebody put an older screen back: no gap, nothing shorter for long
        CHECK(picBarGrow(o.s, px, pic.s.pitch, z.pw, z.ph, &bar, done + 20) && o.m == again.m);
        CHECK(picBarGrow(o.s, px, pic.s.pitch, z.pw, z.ph, &bar, 5000) && bar.done <= 234 && o.guards() && pic.guards());
        for (uint32_t &v : again.m) if (v != 0xabcdef) v = 0;           // wiped: nothing is drawn on it
        std::vector<uint32_t> wiped = again.m;
        CHECK(!picBarGrow(again.s, px, pic.s.pitch, z.pw, z.ph, &bar, 200) && again.m == wiped);
    }
    // no bar: nothing at all, text over the whole width, a line of text, a white logo, a coloured band
    PicBar none = {};
    Mem u(1280, 800);
    uint32_t *upx = (uint32_t *)u.s.va;
    CHECK(!picBar(upx, u.s.pitch, 1280, 800, &none));
    picLine(u.s, font, "The graphics card didn't start.");
    CHECK(!picBar(upx, u.s.pitch, 1280, 800, &none));
    for (uint32_t b = 720; b < 726; b++) for (uint32_t a = 0; a < 1280; a++) u.at(a, b) = 0x262626;
    CHECK(!picBar(upx, u.s.pitch, 1280, 800, &none));
    for (uint32_t b = 700; b < 760; b++) for (uint32_t a = 0; a < 1280; a++) u.at(a, b) = a >= 600 && a < 680 ? 0xffffff : 0;
    CHECK(!picBar(upx, u.s.pitch, 1280, 800, &none));
    for (uint32_t b = 700; b < 760; b++) for (uint32_t a = 0; a < 1280; a++) u.at(a, b) = b < 706 && a >= 523 && a < 757 ? 0x2040cc : 0;
    CHECK(!picBar(upx, u.s.pitch, 1280, 800, &none));
    if (!fails) printf("bootpiccheck: ok\n");
    return fails != 0;
}
