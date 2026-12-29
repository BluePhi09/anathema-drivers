/* swapsim.c: another monitor in the socket while macOS runs, or the first one only then: src/nvos/kms.c itself over plugsim.c's made-up modesetting
 * core. Each monitor must get its own size, or the one last chosen for it, in memory that doesn't move; one that can't gets the picture there is, scaled.
 * Proves what the driver asks for, nothing about a card. SPDX-License-Identifier: MIT */
#define HEADSIM 1
#include "plugsim.c"
#undef main

static nvc_display on;                                  /* what macOS was told last */
static nvc_modelist list;
static NvU32 no_width;                                  /* the card turns a picture this wide down */
static int no_set(const struct NvKmsKapiRequestedModeSetConfig *q)
{
    const struct NvKmsKapiHeadRequestedConfig *c = &q->headRequestedConfig[__builtin_ctz(q->headsMask)];
    return !c->modeSetConfig.bActive || !no_width || c->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].config.srcWidth != no_width;
}

/* fb.cpp's part, its thread and its gate */
static int look_once(void)
{
    static nvc_display d;
    if (!nvc_display_look(&d, 0, on.shown.mhz)) return 0;
    { const NvU32 w = d.mode.width, h = d.mode.height; if (nvc_display_light(&d)) return 0; IS(d.mode.width, w); IS(d.mode.height, h); }  /* the pipe rests for the size the look says */
    IS(d.va == on.va, 1); IS((NvU64)d.pitch * d.mode.height <= d.size, 1); IS(d.size, on.size);
    on = d; nvc_display_modes(&list, &on);
    return 1;
}
static int wait_lit(int ms) { const NvU64 t0 = mk_now_ns(); while (mk_now_ns() - t0 < ms * 1000000ull) { if (!nvc_display_wait(3000000) && nvc_display_seen()) continue; if (look_once()) return 1; } return 0; }
/* plugsim.c's EDID differs by the height's last two digits only */
static void monitor(int i, NvU32 w, NvU32 h) { sock[i].w = w; sock[i].h = h; }
static void swap(NvU32 w, NvU32 h) { plugit(1, 0); nap(700); look_once(); monitor(1, w, h); plugit(1, 1); }
#define SHOWS(W, H, MW) do { IS(on.mode.width, W); IS(on.mode.height, H); IS(last_sw, W); IS(last_dw, MW); IS(on.shown.h, MW); IS(nvc_display_seen(), 1); \
        IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0); IS(nvc_display_flip(0), 0); IS(live, 2); } while (0)
static void calm(void) { nap(9000); hs->plug.reports = 0; hs->plug.hold = 0; }     /* as after a minute without a plug */
static const nvc_listed *listed(NvU32 w, NvU32 h) { for (NvU32 i = 0; i < list.n; i++) if (list.m[i].w == w && list.m[i].h == h) return &list.m[i]; return NULL; }

int main(void)
{
    nvc_display d;
    setvbuf(stdout, NULL, _IOLBF, 0);
    set_hook = no_set;
    /* small to large and back */
    monitor(1, 1920, 1080); sock[1].there = 1;
    IS(nvc_display_start(&on), 0); nvc_display_modes(&list, &on); IS(on.size >= 3840 * 2160 * 4, 1);
    swap(2560, 1440); IS(wait_lit(9000), 1); SHOWS(2560, 1440, 2560); IS(on.pitch, 10240); IS(list.m[0].w, 2560); IS(list.m[0].preferred, 1); IS(listed(1920, 1080) == NULL, 1);
    calm(); swap(1920, 1080); IS(wait_lit(9000), 1); SHOWS(1920, 1080, 1920); IS(on.pitch, 7680); IS(list.n, 1);
    /* the size chosen for a monitor comes back with it, also after another one was there; and so it does when only the cable was out */
    calm(); sock[1].more[0] = 2; nvc_display_ask(); look_once(); nvc_display_modes(&list, &on); IS(listed(800, 600) != NULL, 1);
    if (listed(800, 600)) IS(nvc_display_set(&on, &list, listed(800, 600)), 0);
    swap(2560, 1440); IS(wait_lit(9000), 1); SHOWS(2560, 1440, 2560);
    calm(); swap(1920, 1080); IS(wait_lit(9000), 1); SHOWS(800, 600, 800); IS(on.shown.mhz, 72000);
    calm(); plugit(1, 0); nap(700); look_once(); plugit(1, 1); IS(wait_lit(9000), 1); SHOWS(800, 600, 800);
    if (listed(1920, 1080)) IS(nvc_display_set(&on, &list, listed(1920, 1080)), 0);
    calm(); swap(2560, 1440); IS(wait_lit(9000), 1); calm(); swap(1920, 1080); IS(wait_lit(9000), 1); SHOWS(1920, 1080, 1920);
    /* larger than the memory macOS knows of: its largest mode that fits, or the picture there is */
    calm(); sock[1].more[0] = 3; swap(5120, 2890); IS(wait_lit(9000), 1); SHOWS(2560, 1440, 2560);
    calm(); sock[1].more[0] = 0; swap(5120, 2891); IS(wait_lit(9000), 1); SHOWS(2560, 1440, 5120);
    /* one small mode that fits: not that tiny one by itself, but whoever chooses it has it; the scaled size chosen after it counts as a choice too */
    calm(); sock[1].more[0] = 2; swap(5120, 2892); IS(wait_lit(9000), 1); SHOWS(2560, 1440, 5120); IS(listed(800, 600) && listed(2560, 1440), 1);
    if (listed(800, 600)) IS(nvc_display_set(&on, &list, listed(800, 600)), 0);
    if (listed(2560, 1440)) IS(nvc_display_set(&on, &list, listed(2560, 1440)), 0);
    calm(); swap(2560, 1440); IS(wait_lit(9000), 1); calm(); swap(5120, 2892); IS(wait_lit(9000), 1); SHOWS(2560, 1440, 5120); sock[1].more[0] = 0;
    calm(); swap(1920, 1080); IS(wait_lit(9000), 1); SHOWS(1920, 1080, 1920);
    /* the card says no to the new size: soon the picture there was, scaled */
    calm(); no_width = 2560; swap(2560, 1440); IS(wait_lit(20000), 1); SHOWS(1920, 1080, 2560); no_width = 0;
    /* no EDID: the size stays; when it can be read after all, nobody has to report it */
    calm(); sock[1].noedid = 1; swap(3840, 2160); IS(wait_lit(9000), 1); IS(on.mode.width, 1920); IS(on.edid_len, 0); IS(nvc_display_seen(), 1);
    calm(); sock[1].noedid = 0; IS(wait_lit(9000), 1); SHOWS(3840, 2160, 3840); IS(on.edid_len, 256);
    /* one that never says anything is not asked for ever */
    calm(); sock[1].noedid = 1; swap(1280, 1024); IS(wait_lit(9000), 1); IS(on.mode.width, 3840); IS(on.edid_len, 0);
    { int n; calm(); IS(wait_lit(60000), 0); n = asks; IS(wait_lit(6000), 0); IS(asks - n, 0); } sock[1].noedid = 0;
    /* another monitor while the PC slept: its own size in the same memory */
    nvc_display_stop(); monitor(1, 2560, 1440); { const NvU64 size = on.size; IS(nvc_display_start(&on), 0); IS(on.size, size); } nvc_display_modes(&list, &on); SHOWS(2560, 1440, 2560);
    nvc_display_stop(); monitor(1, 5120, 2880); IS(nvc_display_start(&on), 0); IS(on.size >= 3840 * 2160 * 4, 1); IS(wait_lit(9000), 1); IS(nvc_display_seen(), 1); IS(last_dw, 5120);
    /* none at the start, then one */
    nvc_display_stop(); hs->cap_first = 0; sock[1].there = 0; IS(nvc_display_start(&on), 0); IS(on.dark, 1); nvc_display_modes(&list, &on);
    monitor(1, 3840, 2160); plugit(1, 1); IS(wait_lit(9000), 1); SHOWS(3840, 2160, 3840); IS(list.m[0].w, 3840);
    /* no room for 4K: the start goes on with less, and a larger one that comes gets a mode or the picture there is */
    nvc_display_stop(); hs->cap_first = 0; monitor(1, 1920, 1080); mem_max = 2 * 1920 * 1080 * 4 + 0x20000; IS(nvc_display_start(&on), 0); IS(on.mode.width, 1920); nvc_display_modes(&list, &on);
    calm(); swap(2560, 1440); IS(wait_lit(9000), 1); SHOWS(1920, 1080, 2560); mem_max = 0;
    /* nvc_sleep=2: the same monitor after the sleep is lit at once, another one gets its own mode, never the old one's */
    nvc_display_stop(); hs->cap_first = 0; monitor(1, 3840, 2160); IS(nvc_display_start(&on), 0); nvc_display_modes(&list, &on); calm();
    { int n = sets; IS(nvc_display_rest(), 0); IS(nvc_display_wake(), 0); IS(sets - n, 1); IS(last_sw, 3840); }
    calm(); { int n = sets; IS(nvc_display_rest(), 0); monitor(1, 1920, 1080); IS(nvc_display_wake(), 0); IS(sets - n, 0); }
    IS(wait_lit(9000), 1); SHOWS(1920, 1080, 1920); IS(list.m[0].w, 1920);
    nvc_display_stop(); IS(live, 0); (void)d;
    printf(bad ? "swapsim: %d FAILED\n" : "swapsim: ok (%d)\n", bad ? bad : sets);
    return bad != 0;
}
