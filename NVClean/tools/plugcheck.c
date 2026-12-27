/* plugcheck.c: host test of src/nvos/plug.h. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "../src/nvos/plug.h"
static int bad;
#define IS(e, want) do { long g_ = (long)(e), w_ = (long)(want); if (g_ != w_) { printf("plugcheck:%d: " #e " is %ld, not %ld\n", __LINE__, g_, w_); bad++; } } while (0)
int main(void)
{
    plug_state p;
    unsigned char none[4] = {0}, two[4] = {0, 0, 1, 0}, both[4] = {1, 0, 1, 0}, zero[4] = {1, 0, 0, 0};
    int i;

    /* started dark: nothing until one comes, in any socket; then it is left alone */
    plug_init(&p, -1);
    for (i = 0; i < 100; i++) IS(plug_look(&p, none, 4), -1);
    IS(plug_look(&p, two, 4), 2);
    plug_tried(&p, 2, 1);
    IS(p.lit, 2);
    IS(plug_look(&p, two, 4), -1);
    IS(plug_look(&p, both, 4), -1);             /* a second one: the lit one stays */
    /* away and back in the same socket: lit again, once */
    IS(plug_look(&p, none, 4), -1);
    IS(plug_look(&p, two, 4), 2);
    plug_tried(&p, 2, 1);
    IS(plug_look(&p, two, 4), -1);
    /* away, and back in another socket */
    IS(plug_look(&p, none, 4), -1);
    IS(plug_look(&p, zero, 4), 0);
    plug_tried(&p, 0, 1);
    IS(p.lit, 0);
    IS(plug_look(&p, zero, 4), -1);
    /* the lit one is pulled while another is there */
    IS(plug_look(&p, two, 4), 2);

    /* one that can't be lit: a few tries, then only after it was away; another one still gets its turn */
    plug_init(&p, -1);
    for (i = 0; i < PLUG_TRIES; i++) { IS(plug_look(&p, two, 4), 2); plug_tried(&p, 2, 0); }
    IS(plug_look(&p, two, 4), -1);
    IS(plug_look(&p, both, 4), 0);
    IS(plug_look(&p, none, 4), -1);
    IS(plug_look(&p, two, 4), 2);
    /* the lit one came back but can't be lit: not for ever either */
    plug_init(&p, 2);
    IS(plug_look(&p, none, 4), -1);
    for (i = 0; i < PLUG_TRIES; i++) { IS(plug_look(&p, two, 4), 2); plug_tried(&p, 2, 0); }
    IS(plug_look(&p, two, 4), -1);
    /* more displays than there is room for */
    plug_init(&p, -1);
    { unsigned char many[40] = {0}; many[30] = 1; IS(plug_look(&p, many, 40), -1); }

    IS(plug_pitch(1920, 1080, 256, 1920ull * 4 * 1080), 7680);
    IS(plug_pitch(1366, 768, 256, 1 << 26), 5632);
    IS(plug_pitch(2560, 1440, 256, 1920ull * 4 * 1080), 0);
    IS(plug_pitch(0, 1080, 256, 1 << 26), 0);
    IS(plug_pitch(1920, 0, 256, 1 << 26), 0);
    IS(plug_pitch(0xffffffffu, 1, 256, ~0ull), 0);
    printf(bad ? "plugcheck: %d FAILED\n" : "plugcheck: ok\n", bad);
    return bad != 0;
}
