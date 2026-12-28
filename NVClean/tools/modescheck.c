/* modescheck.c: src/modes.h, the list macOS is offered. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include "../src/mk.h"

static int bad;
#define IS(e, want) do { long g_ = (long)(e), w_ = (long)(want); if (g_ != w_) { printf("modescheck:%d: " #e " is %ld, not %ld\n", __LINE__, g_, w_); bad++; } } while (0)

static nvc_timing tm(uint32_t w, uint32_t h, uint32_t mhz, uint32_t flags)
{
    nvc_timing t = { mhz, 0, w, w + 48, w + 80, w + 160, 0, h, h + 3, h + 8, h + 45, flags, 600, 340 };
    t.pclk_hz = (uint32_t)((uint64_t)t.h_total * t.v_total * mhz / 1000);
    return t;
}
static void add(nvc_modelist *l, uint32_t w, uint32_t h, uint32_t mhz, uint32_t flags, int pref, uint32_t lit) { const nvc_timing t = tm(w, h, mhz, flags); modes_add(l, w, h, &t, pref, lit); }

int main(void)
{
    static nvc_modelist l;
    nvc_mode o;
    nvc_timing t;
    uint32_t i, k;
    int32_t top;

    /* 59.94 beside 60; interlaced, double scan and nonsense out; the monitor's own and the lit one never lost */
    modes_clear(&l, 1);
    add(&l, 1920, 1080, 60000, MODE_HPOS, 0, 60000); add(&l, 1920, 1080, 59940, 0, 0, 60000); add(&l, 1920, 1080, 60010, 0, 1, 60000);
    add(&l, 1920, 1080, 30000, MODE_INTERLACED, 0, 60000); add(&l, 1920, 1080, 50000, MODE_DOUBLESCAN, 0, 60000); add(&l, 1920, 1080, 0, 0, 0, 60000);
    add(&l, 1920, 1080, 143900, 0, 0, 60000);
    modes_number(&l);
    IS(l.n, 3); IS(l.m[0].t.mhz, 60000); IS(l.m[0].preferred, 1); IS(l.m[1].t.mhz, 143900); IS(l.m[2].t.mhz, 59940);
    IS(l.m[0].id, 2); IS(l.m[1].id, 3); IS(l.m[2].id, 4); IS(modes_find(&l, 3) == &l.m[1], 1); IS(modes_find(&l, 9) == NULL, 1); IS(modes_find(&l, 1) == NULL, 1);
    IS(modes_lit(&l, 1920, 1080, 59940) == &l.m[2], 1); IS(modes_lit(&l, 1920, 1200, 59940) == NULL, 1);
    /* another monitor: new numbers; the first one back: its old ones, in whatever order it is asked */
    modes_clear(&l, 2); add(&l, 1920, 1080, 75000, 0, 0, 75000); add(&l, 1920, 1080, 50000, 0, 0, 75000); modes_number(&l);
    IS(l.m[0].id, 5); IS(l.m[1].id, 6); IS(l.m[1].preferred, 1); IS(l.m[0].preferred, 0);           /* none is its own choice: the one near 60 */
    modes_clear(&l, 3); add(&l, 1920, 1080, 143900, 0, 0, 143900); add(&l, 1920, 1080, 60000, 0, 1, 143900); modes_number(&l);
    IS(l.m[0].id, 3); IS(l.m[1].id, 2);
    /* what is lit is nearly its own choice: that one, not the one near 60 */
    modes_clear(&l, 3); add(&l, 1920, 1080, 75000, 0, 0, 75000); add(&l, 1920, 1080, 75010, 0, 1, 75000); add(&l, 1920, 1080, 60000, 0, 0, 75000); modes_number(&l);
    IS(l.n, 2); IS(l.m[0].preferred, 1); IS(l.m[1].preferred, 0);
    /* the same rate on another picture size is another mode */
    modes_clear(&l, 4); add(&l, 1280, 1080, 60000, 0, 0, 60000); modes_number(&l); IS(l.m[0].id, 7);
    /* a monitor of very many: 64, with the lit one and its own among them, no number twice */
    modes_clear(&l, 5);
    for (i = 0; i < 100; i++) add(&l, 2560, 1440, 100000 + i * 1000, 0, 0, 24000);
    add(&l, 2560, 1440, 60000, 0, 1, 24000); add(&l, 2560, 1440, 24000, 0, 0, 24000);
    modes_number(&l);
    IS(l.n, MODES_MAX); IS(l.m[0].t.mhz, 24000); IS(l.m[1].preferred, 1); IS(l.m[2].t.mhz, 199000);
    for (i = 0; i < l.n; i++) for (k = 0; k < i; k++) if (l.m[i].id == l.m[k].id) { printf("modescheck: a number twice\n"); bad++; }
    /* sizes: the lit one (size and rate), the monitor's own, then the larger ones, each with its rates */
    modes_clear(&l, 5); add(&l, 1280, 720, 60000, 0, 0, 60000); add(&l, 800, 600, 75000, 0, 0, 60000); add(&l, 1920, 1080, 60000, 0, 1, 60000);
    add(&l, 1280, 720, 120000, 0, 0, 60000); add(&l, 1920, 1080, 144000, 0, 0, 60000); add(&l, 720, 1280, 60000, 0, 0, 60000); add(&l, 1280, 720, 60010, 0, 0, 60000);
    modes_number(&l);
    IS(l.n, 6); IS(l.m[0].w, 1280); IS(l.m[0].t.mhz, 60000); IS(l.m[1].preferred, 1); IS(l.m[1].w, 1920); IS(l.m[2].t.mhz, 144000); IS(l.m[3].t.mhz, 120000);
    IS(l.m[4].w, 720); IS(l.m[5].w, 800); IS(modes_lit(&l, 1920, 1080, 60000) == &l.m[1], 1);
    /* none is its own choice: one of the lit size, not a small one that is nearer to 60 Hz */
    modes_clear(&l, 5); add(&l, 1920, 1080, 75000, 0, 0, 75000); add(&l, 800, 600, 60000, 0, 0, 75000); add(&l, 1920, 1080, 50000, 0, 0, 75000); modes_number(&l);
    IS(l.n, 3); IS(l.m[1].t.mhz, 50000); IS(l.m[1].preferred, 1); IS(l.m[2].preferred, 0);
    /* more than there is room to remember: never an old number */
    for (top = 0, i = 0; i < 400; i++) {
        modes_clear(&l, 6 + i); add(&l, 800 + i, 600, 60000, 0, 1, 60000); modes_number(&l);
        IS(l.m[0].id > top, 1); top = l.m[0].id;
    }
    IS(l.known, MODES_KNOWN);
    modes_clear(&l, 999); add(&l, 1920, 1080, 60000, 0, 1, 60000); modes_number(&l); IS(l.m[0].id, 2);
    /* another monitor: the numbers only the one before had are still known, with what they were; a number both have is the new list's */
    { static nvc_modelist m; int32_t big, both; const nvc_listed *p;
      modes_clear(&m, 1); add(&m, 3840, 2160, 60000, 0, 1, 60000); add(&m, 1920, 1080, 60000, 0, 0, 60000); modes_number(&m);
      for (i = 0; i < m.n; i++) m.m[i].pitch = m.m[i].w * 4;
      big = m.m[0].id; both = m.m[1].id; IS(modes_past(&m, big) == 0, 1); IS(modes_past(&m, 99) == 0, 1);
      modes_clear(&m, 2); add(&m, 1920, 1080, 60000, 0, 1, 60000); modes_number(&m); m.m[0].pitch = 7680;
      IS(m.n, 1); IS(m.m[0].id, both); IS(modes_find(&m, big) == 0, 1); IS(modes_past(&m, both) == 0, 1);
      p = modes_past(&m, big); IS(p != 0, 1); if (p) { IS(p->w, 3840); IS(p->h, 2160); IS(p->pitch, 15360); IS(p->t.mhz, 60000); IS(p->preferred, 0); }
      modes_clear(&m, 3); add(&m, 1280, 1024, 60000, 0, 1, 60000); modes_number(&m); IS(modes_past(&m, big) != 0, 1); IS(modes_past(&m, both) != 0, 1);      /* two monitors back */
      modes_clear(&m, 1); add(&m, 3840, 2160, 60000, 0, 1, 60000); modes_number(&m); IS(m.m[0].id, big); IS(modes_past(&m, big) == 0, 1); }
    /* what macOS is told: exact when nothing is scaled, else the rate stays right */
    t = tm(3840, 2160, 59940, MODE_HPOS); t.pclk_hz = 533250001;
    modes_tell(&o, 3840, 2160, &t);
    IS(o.pclk_khz, 533250); IS(o.h_sync_pos, 1); IS(o.v_sync_pos, 0); IS(o.h_total, 4000); IS(o.refresh_mhz, 59940);
    modes_tell(&o, 1920, 1080, &t);
    IS(o.h_active, 1920); IS(o.h_total - o.h_active, 160); IS(o.v_total - o.v_active, 45); IS(o.h_sync_start, 1968);
    k = (uint32_t)((uint64_t)o.pclk_khz * 1000000 / ((uint64_t)o.h_total * o.v_total)); IS(k >= 59930 && k <= 59940, 1);
    /* the reason, out of all the core says */
    { char w[24];
      IS(modes_why(w, sizeof(w), "2560 x 1440 @ 100 Hz\n  HRes : 1\nMode is rejected: Too fast.\nMore\n"), 1); IS(strcmp(w, "Too fast"), 0);
      IS(modes_why(w, sizeof(w), "Mode is rejected: 0123456789012345678901234567890"), 1); IS(strlen(w), 23);
      IS(modes_why(w, sizeof(w), "Mode is rejecte"), 0); IS(modes_why(w, sizeof(w), "Mode is rejected: "), 0); IS(modes_why(w, sizeof(w), ""), 0); IS(w[0], 0); }
    printf(bad ? "modescheck: %d FAILED\n" : "modescheck: ok\n", bad);
    return bad != 0;
}
