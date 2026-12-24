// bootpic.h: the picture on the screen from the firmware's to WindowServer's first (bootpic.cpp). Only sums and plain memory here, so
// that tools/bootpiccheck.cpp can check it on the build machine.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

struct PicScreen { volatile uint32_t *va; uint32_t pitch, w, h; };      // pitch in bytes, 32 bits a pixel

// A picture of w x h on a screen of sw x sh: the largest whole factor that fits, in the middle. false: it does not fit.
static inline bool picPlace(uint32_t w, uint32_t h, uint32_t sw, uint32_t sh, uint32_t *scale, uint32_t *x, uint32_t *y)
{
    if (!w || !h || w > sw || h > sh) return false;
    const uint32_t a = sw / w, b = sh / h;
    *scale = a < b ? a : b;
    *x = (sw - w * *scale) / 2;
    *y = (sh - h * *scale) / 2;
    return true;
}

// px: the picture, its rows pitch bytes apart. What it does not cover stays as it is.
static inline bool picDraw(const PicScreen &s, const uint32_t *px, uint32_t pitch, uint32_t w, uint32_t h)
{
    uint32_t k, x0, y0;
    if (!picPlace(w, h, s.w, s.h, &k, &x0, &y0)) return false;
    for (uint32_t y = 0; y < h * k; y++) {
        const uint32_t *in = (const uint32_t *)((const uint8_t *)px + (uint64_t)(y / k) * pitch);
        volatile uint32_t *out = (volatile uint32_t *)((volatile uint8_t *)s.va + (uint64_t)(y0 + y) * s.pitch) + x0;
        if (k == 1) for (uint32_t x = 0; x < w; x++) out[x] = in[x];
        else for (uint32_t x = 0; x < w * k; x++) out[x] = in[x / k];
    }
    return true;
}

// The thin bar the kernel draws while macOS starts without -v: where it is in a picture, and how far it has got (in pixels).
struct PicBar { uint32_t x, y, w, h, done; };

static inline uint32_t *picAt(uint32_t *px, uint32_t pitch, uint32_t x, uint32_t y) { return (uint32_t *)((uint8_t *)px + (uint64_t)y * pitch) + x; }

// Looked for, not worked out: a band of grey in the middle of the lowest quarter with black on both sides, a few rows high, light on its left
// side and dark on the rest. false: there is none (text, a picture, the bar's track full).
static inline bool picBar(uint32_t *px, uint32_t pitch, uint32_t w, uint32_t h, PicBar *bar)
{
    const auto lum = [&](uint32_t x, uint32_t y) { const uint32_t p = *picAt(px, pitch, x, y); return (p >> 16 & 255) == (p & 255) && (p >> 8 & 255) == (p & 255) ? p & 255 : 256u; };
    if (w < 320 || h < 200) return false;
    for (uint32_t y = h - h / 4; y + 1 < h; y++) {
        uint32_t a[2] = {}, rows = 0;
        for (; y + rows < h && rows <= 32; rows++) {
            uint32_t l = w / 2, r = w / 2;
            const auto grey = [&](uint32_t x) { const uint32_t v = lum(x, y + rows); return v > 8 && v < 256; };
            if (!grey(l)) break;
            while (l > w / 4 && grey(l - 1)) l--;
            while (r < w - w / 4 && grey(r + 1)) r++;
            if (l == w / 4 || r == w - w / 4 || lum(l - 1, y + rows) > 8 || lum(r + 1, y + rows) > 8 || l + r + 2 < w || l + r > w) break;
            if (!rows || l < a[0]) a[0] = l;
            if (!rows || r > a[1]) a[1] = r;
        }
        if (!rows) continue;
        const uint32_t mid = y + rows / 2, n = a[1] - a[0] + 1;
        if (rows >= 4 && rows <= 32 && n >= 16 * rows) {
            uint32_t done = 0;
            while (done < n && lum(a[0] + done, mid) > 128) done++;
            for (uint32_t i = done; i < n; i++) if (lum(a[0] + i, mid) > 96) return false;
            *bar = { a[0], y, n, rows, done };
            return done < n;
        }
        y += rows;
    }
    return false;
}

// The bar gets to `to` pixels, in the picture and on the screen the picture was put on. Its round ends stay. Not on a screen that has been wiped
// since: false.
static inline bool picBarGrow(const PicScreen &s, uint32_t *px, uint32_t pitch, uint32_t w, uint32_t h, PicBar *bar, uint32_t to)
{
    uint32_t k, x0, y0;
    if (!picPlace(w, h, s.w, s.h, &k, &x0, &y0)) return false;
    const auto screen = [&](uint32_t x, uint32_t y) { return (volatile uint32_t *)((volatile uint8_t *)s.va + (uint64_t)(y0 + y) * s.pitch) + x0 + x; };
    const uint32_t my = bar->y + bar->h / 2;
    const auto same = [&](uint32_t x) { return !((*screen(x * k, my * k) ^ *picAt(px, pitch, x, my)) & 0xffffff); };
    if (!same(bar->x + bar->w - 3)) return false;       // a part that never gets light: is it still our bar?
    if (to > bar->w - 4) to = bar->w - 4;
    // Whoever put an older copy of the screen back (IOFramebuffer at WindowServer's open) put a shorter bar back: all of it again.
    const bool whole = bar->done > 1 && same(bar->x + bar->done - 1);
    for (uint32_t x = whole ? bar->done : 1; x < to; x++)
        for (uint32_t y = bar->y; y < bar->y + bar->h; y++) {
            if (x == 1 && (y == bar->y || y + 1 == bar->y + bar->h)) continue;
            *picAt(px, pitch, bar->x + x, y) = 0xcccccc;
            for (uint32_t i = 0; i < k * k; i++) *screen((bar->x + x) * k + i % k, y * k + i / k) = 0xcccccc;
        }
    if (to > bar->done) bar->done = to;
    return true;
}

// One line of text in the middle of the screen's lower part, on a black band as wide as the screen. font: 16 bytes a character,
// bit 0 leftmost (xnu's). A line that is too long is cut. An empty one leaves only the band.
static inline void picLine(const PicScreen &s, const unsigned char *font, const char *t)
{
    const uint32_t k = s.h / 540 ? s.h / 540 : 1, th = 16 * k, pad = 8 * k, cols = s.w / (8 * k);
    if (s.h < th + 2 * pad || !cols) return;
    uint32_t n = 0;
    while (t[n] && n < cols) n++;
    const uint32_t x0 = (s.w - n * 8 * k) / 2, y0 = s.h - s.h / 8 - th;
    if (y0 < pad || y0 + th + pad > s.h) return;
    for (uint32_t y = 0; y < th + 2 * pad; y++) {
        volatile uint32_t *out = (volatile uint32_t *)((volatile uint8_t *)s.va + (uint64_t)(y0 - pad + y) * s.pitch);
        const bool in = y >= pad && y < pad + th;
        for (uint32_t x = 0; x < s.w; x++) {
            const uint32_t c = x >= x0 && x < x0 + n * 8 * k ? (x - x0) / (8 * k) : n;
            const bool on = in && c < n && font[(unsigned char)t[c] * 16 + (y - pad) / k] >> ((x - x0) / k & 7) & 1;
            out[x] = on ? 0xd0d0d0 : 0;
        }
    }
}

// Is there nothing to see? 64 x 36 points, and the middle closely: Apple's own logo is drawn there, small.
static inline bool picDark(const PicScreen &s)
{
    uint32_t lit = 0;
    const auto at = [&s](uint32_t x, uint32_t y) {
        const uint32_t p = *(volatile const uint32_t *)((volatile const uint8_t *)s.va + (uint64_t)y * s.pitch + x * 4) & 0xffffff;
        return (p >> 16) > 24 || (p >> 8 & 255) > 24 || (p & 255) > 24;
    };
    if (s.w < 64 || s.h < 64) return false;
    for (uint32_t i = 0; i < 64 * 36; i++) lit += at((2 * (i % 64) + 1) * s.w / 128, (2 * (i / 64) + 1) * s.h / 72);
    for (uint32_t i = 0; i < 32 * 32; i++) lit += at(s.w / 2 - 32 + i % 32 * 2, s.h / 2 - 32 + i / 32 * 2);
    return lit < 8;
}
