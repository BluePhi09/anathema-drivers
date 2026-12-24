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
