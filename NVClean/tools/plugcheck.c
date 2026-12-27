/* plugcheck.c: host test of src/nvos/plug.h. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "../src/nvos/plug.h"
static int bad;
#define IS(e, want) do { long g_ = (long)(e), w_ = (long)(want); if (g_ != w_) { printf("plugcheck:%d: " #e " is %ld, not %ld\n", __LINE__, g_, w_); bad++; } } while (0)
int main(void)
{
    plug_state p;
    unsigned char none[4] = {0}, two[4] = {0, 0, 1, 0}, both[4] = {1, 0, 1, 0}, zero[4] = {1, 0, 0, 0};
    plug_ms now = 1000000;
    int i;

    /* started dark: nothing until one comes, in any socket; then it is left alone */
    plug_init(&p, -1);
    for (i = 0; i < 100; i++) IS(plug_look(&p, none, 4, now += 20000), -1);
    IS(plug_look(&p, two, 4, now += 20000), 2);
    plug_tried(&p, 2, 1, now);
    IS(p.lit, 2);
    IS(plug_look(&p, two, 4, now += 20000), -1);
    IS(plug_look(&p, both, 4, now += 20000), -1);             /* a second one: the lit one stays */
    /* away and back in the same socket: lit again, once */
    IS(plug_look(&p, none, 4, now += 20000), -1);
    IS(plug_look(&p, two, 4, now += 20000), 2);
    plug_tried(&p, 2, 1, now);
    IS(plug_look(&p, two, 4, now += 20000), -1);
    /* away, and back in another socket */
    IS(plug_look(&p, none, 4, now += 20000), -1);
    IS(plug_look(&p, zero, 4, now += 20000), 0);
    plug_tried(&p, 0, 1, now);
    IS(p.lit, 0);
    IS(plug_look(&p, zero, 4, now += 20000), -1);
    /* the lit one is pulled while another is there */
    IS(plug_look(&p, two, 4, now += 20000), 2);

    /* one that can't be lit: a few tries, then only after it was away; another one still gets its turn */
    plug_init(&p, -1);
    for (i = 0; i < PLUG_TRIES; i++) { IS(plug_look(&p, two, 4, now += 20000), 2); plug_tried(&p, 2, 0, now); }
    IS(plug_look(&p, two, 4, now += 20000), -1);
    IS(plug_look(&p, both, 4, now += 20000), 0);
    IS(plug_look(&p, none, 4, now += 20000), -1);
    IS(plug_look(&p, two, 4, now += 20000), 2);
    /* the lit one came back but can't be lit: not for ever either */
    plug_init(&p, 2);
    IS(plug_look(&p, none, 4, now += 20000), -1);
    for (i = 0; i < PLUG_TRIES; i++) { IS(plug_look(&p, two, 4, now += 20000), 2); plug_tried(&p, 2, 0, now); }
    IS(plug_look(&p, two, 4, now += 20000), -1);
    /* more displays than there is room for */
    plug_init(&p, -1);
    { unsigned char many[40] = {0}; many[30] = 1; IS(plug_look(&p, many, 40, now += 20000), -1); }

    /* pulled and plugged in between two looks: only the report tells, and it is lit again once */
    plug_init(&p, 2);
    IS(plug_look(&p, two, 4, now), -1);
    plug_told(&p, 2, now += 10);
    IS(plug_look(&p, two, 4, now), 2);
    plug_tried(&p, 2, 1, now);
    IS(plug_look(&p, two, 4, now += 5000), -1);
    plug_told(&p, 0, now);                      /* another socket is no reason */
    IS(plug_look(&p, both, 4, now), -1);
    /* reported, but it can't be lit: it stays the one, as it may well show its picture */
    plug_told(&p, 2, now += 100000);
    for (i = 0; i < PLUG_TRIES; i++) { IS(plug_look(&p, both, 4, now += 10000), 2); plug_tried(&p, 2, 0, now); }
    IS(plug_look(&p, both, 4, now += 10000), -1);
    IS(p.lit, 2);
    /* the EDID can't be read at first; the report that it was plugged in again gives it new tries */
    plug_init(&p, -1);
    for (i = 0; i < PLUG_TRIES; i++) { IS(plug_look(&p, two, 4, now += 10000), 2); plug_tried(&p, 2, 0, now); }
    IS(plug_look(&p, two, 4, now += 10000), -1);
    plug_told(&p, 2, now);
    IS(plug_look(&p, two, 4, now), 2);

    /* a loose cable, away and back every 200 ms for ten minutes: a mode set at most every 8 s after the first few */
    { int sets = 0; plug_ms end = now + 600000;
      plug_init(&p, 2);
      for (i = 0; now < end; now += 200, i++) if (plug_look(&p, i & 1 ? two : none, 4, now) == 2) { plug_tried(&p, 2, 1, now); sets++; }
      IS(sets >= 70 && sets <= 80, 1);
      /* and when it holds at last the picture is back within 8 s */
      plug_look(&p, none, 4, now);
      for (i = 0; plug_look(&p, two, 4, now) != 2 && i < 100; i++) { IS(p.late, 1); now += 100; }
      IS(i <= 80, 1); }
    /* a monitor that reports a change after every mode set: that ends */
    { int sets = 0; plug_ms end = now + 600000;
      plug_init(&p, 2);
      plug_told(&p, 2, now);
      for (; now < end; now += 500) if (plug_look(&p, two, 4, now) == 2) { plug_tried(&p, 2, 1, now); plug_told(&p, 2, now + 400); sets++; }
      IS(sets, PLUG_REPORTS);
      plug_told(&p, 2, now); IS(plug_look(&p, two, 4, now), 2); }         /* a real one after it was calm */

    /* reports in bunches */
    { plug_bunch b = {0}; int looks = 0; unsigned n = 0;
      IS(plug_settle(&b, 0, 5), 0);
      IS(plug_settle(&b, 1, 1000), 500);
      IS(plug_settle(&b, 2, 1400), 500);
      IS(plug_settle(&b, 2, 1899), 1);
      IS(plug_settle(&b, 2, 1900), -1);
      IS(plug_settle(&b, 2, 1901), 0);
      for (now = 10000; now < 70000; now++) if (plug_settle(&b, ++n, now) < 0) looks++;
      IS(looks >= 19 && looks <= 20, 1); }

    /* a picture on a monitor without a mode of its size */
    { plug_rect r = plug_fit(1920, 1080, 2560, 1440); IS(r.x, 0); IS(r.y, 0); IS(r.w, 2560); IS(r.h, 1440);
      r = plug_fit(2560, 1440, 1280, 1024); IS(r.w, 1280); IS(r.h, 720); IS(r.x, 0); IS(r.y, 152);
      r = plug_fit(1280, 1024, 1920, 1080); IS(r.w, 1350); IS(r.h, 1080); IS(r.x, 285);
      r = plug_fit(16384, 1, 640, 480); IS(r.w, 640); IS(r.y + r.h <= 480, 1);
      r = plug_fit(1920, 1080, 1920, 1080); IS(r.x + r.y, 0); IS(r.w, 1920); IS(r.h, 1080); }

    IS(plug_pitch(1920, 1080, 256, 1920ull * 4 * 1080), 7680);
    IS(plug_pitch(1366, 768, 256, 1 << 26), 5632);
    IS(plug_pitch(2560, 1440, 256, 1920ull * 4 * 1080), 0);
    IS(plug_pitch(0, 1080, 256, 1 << 26), 0);
    IS(plug_pitch(1920, 0, 256, 1 << 26), 0);
    IS(plug_pitch(0xffffffffu, 1, 256, ~0ull), 0);
    printf(bad ? "plugcheck: %d FAILED\n" : "plugcheck: ok\n", bad);
    return bad != 0;
}
