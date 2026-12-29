/* headsim.c: several monitors on one card: src/nvos/kms.c itself over plugsim.c's made-up modesetting core, with a limit on what all heads
 * take together and on what BAR1 shows at once. Proves which head shows which monitor and what is asked of the core, nothing about a card.
 * SPDX-License-Identifier: MIT */
#define HEADSIM 1
#define SIM_SOCKETS 6
#include "plugsim.c"
#undef main

/* ---- what the card does as a whole */
enum { CARD_HEADS = 4 };
static NvU64 budget, window, mapped;                    /* pixels a second of all heads, bytes of BAR1; 0: no limit */
static struct { NvU32 display; NvU64 clk; int sets; const void *su; } card[CARD_HEADS];
static struct { const void *m; NvU64 size; } maps[16];

static int hook_set(const struct NvKmsKapiRequestedModeSetConfig *q)
{
    const NvU32 h = (NvU32)__builtin_ctz(q->headsMask);
    const struct NvKmsKapiHeadModeSetConfig *c = &q->headRequestedConfig[h].modeSetConfig;
    NvU64 sum = 0;
    int i;
    if (q->headsMask & (q->headsMask - 1) || h >= CARD_HEADS) { printf("headsim: a set for heads 0x%x\n", q->headsMask); bad++; return 0; }
    card[h].sets++;
    if (!c->bActive) { card[h].display = 0; card[h].clk = 0; card[h].su = NULL; return 1; }
    if (!(heads_of[which(c->displays[0])] & 1u << h)) { printf("headsim: head %u can't have socket %d\n", h, which(c->displays[0])); bad++; return 0; }
    for (i = 0; i < CARD_HEADS; i++) if (i != (int)h) {
        if (card[i].display == c->displays[0]) { printf("headsim: monitor 0x%x on heads %d and %u\n", c->displays[0], i, h); bad++; }
        sum += card[i].clk;
    }
    if (fail_sets || (budget && sum + c->mode.timings.pixelClockHz > budget)) return 0;       /* as NVKMS: nothing has changed then */
    card[h].display = c->displays[0]; card[h].clk = c->mode.timings.pixelClockHz;
    card[h].su = q->headRequestedConfig[h].layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].config.surface;
    return 1;
}
static int hook_map(const void *m, NvU64 size, int on)
{
    int i;
    for (i = 0; i < 16 && maps[i].m != (on ? NULL : m); i++) { }
    if (i == 16) { printf("headsim: a mapping nobody made\n"); bad++; return 0; }
    if (!on) { mapped -= maps[i].size; maps[i].m = NULL; return 1; }
    if (window && mapped + size > window) return 0;
    mapped += size; maps[i].m = m; maps[i].size = size;
    return 1;
}

static void hook_rest(void) { int i; for (i = 0; i < CARD_HEADS; i++) { card[i].display = 0; card[i].clk = 0; card[i].su = NULL; } }

/* ---- fb.cpp's part: one thread for all screens */
static nvc_display screen[NVC_HEADS];
static int told[NVC_HEADS];                 /* macOS knows of its monitor; for one that is new to it the picture may have any size */
static int round_(void)
{
    int h, did = 0;
    for (h = 0; h < heads_n; h++) {
        nvc_display d;
        const int r = nvc_head_look(h, &d, !told[h], 0);
        if ((r == 1 && !nvc_head_light(h, &d)) || (r == 2 && !nvc_head_start(h, &d) && !d.dark)) { screen[h] = d; did++; }
    }
    for (h = 0; h < heads_n; h++) told[h] = nvc_head_seen(h);
    return did;
}
static void rounds(int ms) { for (; ms > 0; ms -= 250) { round_(); nap(250); } }
static int up(void) { int h, r; memset(screen, 0, sizeof(screen)); r = nvc_display_start(&screen[0]); for (h = 1; !r && h < nvc_heads(); h++) nvc_head_start(h, &screen[h]); for (h = 0; h < NVC_HEADS; h++) told[h] = !r && h < heads_n && nvc_head_seen(h); return r; }
static void down(void) { nvc_display_stop(); memset(card, 0, sizeof(card)); IS(live, 0); IS(mapped, 0); }
/* the socket whose monitor screen h shows, -1: none; and the card must see it the same way */
static int shows(int h)
{
    const struct head_state *g = heads + h, *o;
    if (h >= heads_n || g->dark || g->plug.gone) return -1;
    for (o = heads; o < heads + heads_n; o++) if (o != g && !o->dark && o->khead == g->khead) { printf("headsim: screens %d and %d on head %u\n", h, (int)(o - heads), g->khead); bad++; }
    if (card[g->khead].display != 0x100u << g->plug.lit) { printf("headsim: screen %d: head %u shows 0x%x, not socket %d\n", h, g->khead, card[g->khead].display, g->plug.lit); bad++; }
    return g->plug.lit;
}
static int lit(void) { int h, n = 0; for (h = 0; h < heads_n; h++) n += shows(h) >= 0; return n; }
static int on_card(void) { int i, n = 0; for (i = 0; i < CARD_HEADS; i++) n += card[i].display != 0; return n; }
static int has_memory(void) { int h, n = 0; for (h = 0; h < NVC_HEADS; h++) n += heads[h].kmem != NULL; return n; }
static void clean(void)
{
    static const NvU32 any[SOCKETS] = { 0xf, 0xf, 0xf, 0xf, 0xf, 0xf };
    int i;
    for (i = 0; i < SOCKETS; i++) { sock[i].there = 0; sock[i].w = 1920; sock[i].h = 1080; sock[i].more[0] = 0; heads_of[i] = any[i]; }
    for (i = 0; i < NVC_HEADS; i++) heads[i].home = 0, heads[i].cap_first = 0;
    budget = window = 0; arg_heads = 4;
}
#define SHOWS(a, b, c, d) do { IS(shows(0), a); IS(shows(1), b); IS(shows(2), c); IS(shows(3), d); IS(on_card(), lit()); } while (0)

int main(int argc, char **argv)
{
    int i, h, n;
    NvU32 w;
    (void)argv; talk = argc > 1; setvbuf(stdout, NULL, _IOLBF, 0);
    (void)plugsim_main; (void)within; (void)unhang; (void)storm; (void)watch;
    set_hook = hook_set; rest_hook = hook_rest; map_hook = hook_map; the_dev.desc.bar[1].size = 256ull << 20;

    /* without the switch: one screen, whatever is plugged in, and nothing for the others */
    clean(); arg_heads = 0; sock[1].there = sock[2].there = 1;
    IS(up(), 0); IS(heads_n, 1); IS(shows(0), 1); rounds(3000); IS(on_card(), 1); IS(has_memory(), 1); n = sets;
    IS(nvc_head_start(1, &screen[1]), -1); plugit(2, 0); plugit(2, 1); rounds(3000); IS(sets, n); down();

    /* room for four, one monitor: the others have their memory, and no call that lights */
    clean(); sock[0].there = 1; n = sets;
    IS(up(), 0); IS(heads_n, 4); SHOWS(0, -1, -1, -1); rounds(3000); IS(has_memory(), 4); IS(sets, n + 1);
    /* the second one is plugged in, then the third and the fourth, and a fifth for which there is no head */
    for (i = 1; i < 4; i++) { plugit(i, 1); rounds(2500); IS(has_memory(), 4); IS(lit(), i + 1); }
    SHOWS(0, 1, 2, 3); for (h = 0; h < 4; h++) IS(card[h].sets, 1);
    n = sets; plugit(4, 1); rounds(4000); SHOWS(0, 1, 2, 3); IS(sets, n); IS(refusals, 0);
    /* each one's flips, all at once, with the reports late: nobody takes another's */
    for (h = 0; h < 4; h++) { IS(nvc_head_second(h) != 0, 1); IS(nvc_head_second_near(h), !h); IS(screen[h].size, heads[h].surf_cap); }
    slow_flips = 1;
    for (h = 0; h < 4; h += 2) IS(nvc_head_flip(h, 1), 0);
    IS(nvc_head_flip_pending(0), 1); IS(nvc_head_flip_pending(1), 0); IS(nvc_head_flip_pending(2), 1); IS(nvc_head_flip_pending(3), 0);
    nap(400); for (h = 0; h < 4; h++) IS(nvc_head_flip_pending(h), 0);
    slow_flips = 0;
    lose_flips = 1; IS(nvc_head_flip(1, 1), 0); lose_flips = 0; IS(nvc_head_flip(3, 1), 0);
    IS(nvc_head_flip_pending(1), 1); IS(nvc_head_flip_pending(3), 0); nvc_head_flip_forget(1);
    /* one of four is pulled and comes back: to the same screen, nobody else is touched; meanwhile the fifth has its head */
    plugit(4, 0); rounds(1500); for (h = 0; h < 4; h++) card[h].sets = 0;
    plugit(2, 0); rounds(3000); SHOWS(0, 1, -1, 3); IS(on_card(), 3);
    IS(nvc_head_flip(2, 0), 0); IS(nvc_head_flip(0, 0), 0); IS(nvc_head_flip_pending(0), 0);
    plugit(2, 1); rounds(3000); SHOWS(0, 1, 2, 3);
    IS(card[0].sets, 0); IS(card[1].sets, 0); IS(card[3].sets, 0); IS(live, 8);
    plugit(4, 1); rounds(2000); SHOWS(0, 1, 2, 3); plugit(1, 0); rounds(4000); SHOWS(0, 4, 2, 3);
    plugit(1, 1); rounds(4000); SHOWS(0, 4, 2, 3); plugit(4, 0); rounds(12000); SHOWS(0, 1, 2, 3);
    /* sleep: all is given back, and the four come back as they were, also when one was pulled asleep */
    down(); IS(up(), 0); SHOWS(0, 1, 2, 3); IS(live, 8);
    down(); sock[1].there = 0; IS(up(), 0); IS(lit(), 3); IS(shows(0), 0); IS(shows(2), 2); IS(shows(3), 3); IS(shows(1), -1); IS(has_memory(), 4);
    plugit(1, 1); rounds(3000); SHOWS(0, 1, 2, 3);
    /* the sleep that keeps RM: memory, sizes and surfaces stay, each head shows the surface it had, on its own monitor, with its colours */
    IS(nvc_head_flip(1, 1), 0); IS(nvc_head_flip(3, 1), 0); nap(100); n = live;
    for (i = 0; i < 3; i++) {
        const void *su[4]; NvU32 on[4];
        for (h = 0; h < 4; h++) { on[h] = heads[h].khead; su[h] = h & 1 ? (const void *)heads[h].ksurf2 : (const void *)heads[h].ksurf; }
        IS(nvc_display_rest(), 0); IS(on_card(), 0); IS(core_rests, 1); IS(live, n);
        for (h = 0; h < 4; h++) IS(nvc_head_flip_pending(h), 0);
        rounds(2500); IS(nvc_head_flip(0, 0), 0); report(1);        /* threads that go on: nobody waits, nothing reaches the core */
        IS(nvc_display_wake(), 0); SHOWS(0, 1, 2, 3); IS(live, n);
        for (h = 0; h < 4; h++) { IS(heads[h].khead, on[h]); IS(card[heads[h].khead].su == su[h], 1); }
        for (h = 0; h < 4; h++) { IS(nvc_head_flip(h, h & 1), 0); }
        nap(100); for (h = 0; h < 4; h++) IS(nvc_head_flip_pending(h), 0);
        rounds(2500); SHOWS(0, 1, 2, 3);
    }
    /* flips asked while it sleeps: the last one asked for is what is shown */
    IS(nvc_display_rest(), 0); IS(nvc_head_flip(0, 1), 0); IS(nvc_head_flip(1, 0), 0); IS(nvc_display_wake(), 0); SHOWS(0, 1, 2, 3);
    IS(card[heads[0].khead].su == (const void *)heads[0].ksurf2, 1); IS(card[heads[1].khead].su == (const void *)heads[1].ksurf, 1);
    /* one pulled and one changed to a smaller monitor meanwhile; then it is back */
    IS(nvc_display_rest(), 0); sock[2].there = 0; sock[3].w = 1280; sock[3].h = 720; IS(nvc_display_wake(), 0); rounds(4000); IS(shows(2), -1); IS(shows(0), 0); IS(shows(1), 1); IS(shows(3), 3);
    plugit(2, 1); sock[3].w = 1920; sock[3].h = 1080; report(3); rounds(5000); SHOWS(0, 1, 2, 3);
    /* the core lights nothing any more: every screen dark, and they come once it does */
    IS(nvc_display_rest(), 0); fail_sets = 1; IS(nvc_display_wake(), 0); IS(lit(), 0); fail_sets = 0; rounds(5000); SHOWS(0, 1, 2, 3);
    /* asleep and awake with a report under way */
    slow_flips = 1; IS(nvc_head_flip(0, 0), 0); IS(nvc_display_rest(), 0); nap(100); IS(nvc_display_wake(), 0); slow_flips = 0; IS(nvc_head_flip_pending(0), 0); IS(nvc_head_flip(0, 1), 0); IS(nvc_head_flip_pending(0), 0); SHOWS(0, 1, 2, 3);
    down(); IS(up(), 0); SHOWS(0, 1, 2, 3); IS(core_naps, 7);
    /* another socket's plug has a loose contact; one that is pulled and back before anybody looks is lit again all the same, and only that one */
    down(); IS(up(), 0); SHOWS(0, 1, 2, 3); rounds(2000);
    for (i = 0; i < 10; i++) { plugit(5, 1); plugit(5, 0); rounds(500); }
    for (h = 0; h < 4; h++) card[h].sets = 0;
    plugit(2, 0); plugit(2, 1); rounds(3000); SHOWS(0, 1, 2, 3); IS(card[heads[2].khead].sets, 1); for (n = h = 0; h < 4; h++) n += card[h].sets; IS(n, 1);
    /* the first one pulled asleep: the others don't move up */
    down(); sock[0].there = 0; IS(up(), 0); IS(shows(1), 1); IS(shows(2), 2); IS(shows(3), 3); IS(shows(0), -1);
    plugit(0, 1); rounds(3000); SHOWS(0, 1, 2, 3);
    /* all pulled asleep, all back at once */
    down(); for (i = 0; i < 4; i++) sock[i].there = 0;
    IS(up(), 0); IS(lit(), 0); IS(has_memory(), 4); for (i = 0; i < 4; i++) plugit(i, 1);
    rounds(4000); SHOWS(0, 1, 2, 3); down();

    /* each screen has its own colours (macOS gives every framebuffer a table): told to its head alone, kept while it is pulled, for the next
     * monitor and over a sleep; and nobody's place is written while any head shows it (f_set looks) */
    {   static NvU16 g[4][3][NVC_COLOURS];
#define HAS(h) (lut_of[heads[h].khead] ? ((const NvU16 *)(const void *)lut_of[heads[h].khead])[(9 + 4) * 4 + 1] : -1)
        /* the place written down as shown is the one the head reads, or the next table could go over it; lit screens only */
#define PLACES() do { for (int s_ = 0; s_ < 4; s_++) { uint32_t t_[2]; const char *l_ = (const char *)(const void *)lut_of[heads[s_].khead]; if (shows(s_) < 0) continue; \
        nvc_head_table(s_, t_); IS(t_[0], l_ ? (l_ - (const char *)oluts[s_].va) / OLUT_STEP + 1 : 0); } } while (0)
#define COLOURS(a, b, c, d) do { IS(HAS(0), a); IS(HAS(1), b); IS(HAS(2), c); IS(HAS(3), d); PLACES(); } while (0)
        int k;
        clean(); for (i = 0; i < 4; i++) sock[i].there = 1;
        IS(up(), 0); SHOWS(0, 1, 2, 3); COLOURS(-1, -1, -1, -1); n = sets;
        for (h = 0; h < 4; h++) for (k = 0; k < NVC_COLOURS; k++) g[h][0][k] = g[h][1][k] = g[h][2][k] = (NvU16)(1000 * (h + 1));
        IS(nvc_head_colours(2, g[2][0]), 0); COLOURS(-1, -1, 3000, -1);
        for (h = 0; h < 4; h++) IS(nvc_head_colours(h, g[h][0]), 0);
        COLOURS(1000, 2000, 3000, 4000); IS(sets, n);
        for (k = 0; k < 40; k++) IS(nvc_head_colours(k % 4, g[k % 4][0]), 0);
        for (h = 0; h < 4; h++) { uint32_t v[3] = { 0 }, is[3]; IS(nvc_head_crc(h, v, is), 4); IS(v[2], 7 + heads[h].khead); }
        {   /* five tables in turn on every screen, through each screen's own four places: its head reads the new one, the others read what they had */
            uint32_t is[2], sum[4][5] = { { 0 } }; unsigned places[4] = { 0 }; int now[4] = { 1000, 2000, 3000, 4000 };
            for (k = 0; k < 160; k++) {
                h = k % 4; now[h] = 1000 * (h + 1) + 1 + k / 4 % 5; g[h][1][9] = (NvU16)now[h];
                IS(nvc_head_colours(h, g[h][0]), 0); COLOURS(now[0], now[1], now[2], now[3]);
                nvc_head_table(h, is); IS(is[0] >= 1 && is[0] <= 4, 1); places[h] |= 1u << (is[0] & 31);
                if (k < 20) sum[h][k / 4] = is[1];
                IS(is[1], sum[h][k / 4 % 5]);
            }
            for (h = 0; h < 4; h++) { IS(places[h], 30); IS(sum[h][0] != sum[(h + 1) % 4][0] && sum[h][0] != sum[h][1], 1); }
            for (h = 0; h < 4; h++) { g[h][1][9] = (NvU16)(1000 * (h + 1)); IS(nvc_head_colours(h, g[h][0]), 0); }
        }
        for (h = 0; h < 4; h++) IS(nvc_head_flip(h, 1), 0);
        COLOURS(1000, 2000, 3000, 4000);
        IS(nvc_head_colours(1, NULL), 0); COLOURS(1000, -1, 3000, 4000);
        lut_no = 1; IS(nvc_head_colours(1, g[1][0]), -1); lut_no = 0; IS(nvc_head_colours(1, g[1][0]), 0);
        /* pulled: its table comes to it meanwhile, and its head goes to a fifth monitor of the same screen */
        plugit(2, 0); rounds(3000); IS(shows(2), -1); g[2][1][9] = 3333; IS(nvc_head_colours(2, g[2][0]) >= 0, 1);
        plugit(4, 1); rounds(4000); IS(shows(2), 4); COLOURS(1000, 2000, 3333, 4000);
        down(); IS(luts, 0); IS(up(), 0); IS(lit(), 4); IS(shows(2), 4); COLOURS(1000, 2000, 3333, 4000);
        for (h = 0; h < 4; h++) IS(nvc_head_colours(h, NULL), 0);
        COLOURS(-1, -1, -1, -1); down(); }

    /* "Detect Displays" (nvc_display_ask): another monitor in a lit socket and no report of it, on a screen that is not the first */
    clean(); for (i = 0; i < 4; i++) sock[i].there = 1;
    IS(up(), 0); SHOWS(0, 1, 2, 3); rounds(3000); for (h = 0; h < 4; h++) card[h].sets = 0;
    nvc_display_ask(); rounds(3000); for (h = 0; h < 4; h++) IS(card[h].sets, 0);             /* nothing has changed: nothing goes dark */
    sock[2].w = 2560; sock[2].h = 1440; rounds(4000); IS(card[heads[2].khead].sets, 0);
    nvc_display_ask(); rounds(4000); SHOWS(0, 1, 2, 3); IS(card[heads[2].khead].sets, 1); IS(screen[2].shown.h, 2560);
    for (n = h = 0; h < 4; h++) n += card[h].sets;
    IS(n, 1); nvc_display_ask(); rounds(3000); IS(card[heads[2].khead].sets, 1);
    /* one that went without a word, and one that came */
    sock[1].there = 0; nvc_display_ask(); rounds(3000); IS(shows(1), -1); sock[1].there = 1; nvc_display_ask(); rounds(4000); SHOWS(0, 1, 2, 3); down();

    /* macOS has each screen's memory mapped for good: as much of it after every sleep, also for a larger monitor plugged in meanwhile, which is then
     * scaled; one that comes while macOS runs has its own size */
    clean(); sock[0].there = 1; IS(up(), 0);
    { NvU64 cap[NVC_HEADS]; for (h = 0; h < 4; h++) IS((cap[h] = heads[h].surf_cap) > 0, 1);
      sock[1].w = 2560; sock[1].h = 1440; plugit(1, 1); rounds(3000); SHOWS(0, 1, -1, -1); IS(screen[1].mode.width, 2560); IS(screen[1].pitch >= 2560 * 4, 1); IS(heads[1].surf_cap == cap[1], 1);
      down(); sock[2].w = 7680; sock[2].h = 4320; sock[2].more[0] = 0; sock[2].there = 1; sock[0].there = 0; IS(up(), 0);
      for (h = 0; h < 4; h++) IS(heads[h].surf_cap == cap[h], 1);
      IS(shows(1), 1); rounds(3000); IS(shows(0), 2); IS(screen[0].mode.width, 1920); IS(screen[0].shown.h, 7680);
      IS(heads[0].surf_h * (NvU64)heads[0].surf_pitch <= cap[0], 1); down(); }

    /* another monitor was plugged in while the PC slept, in a socket that is asked first: macOS's main screen stays where it was */
    clean(); sock[3].there = 1; IS(up(), 0); IS(shows(0), 3); down(); sock[0].there = 1; IS(up(), 0); SHOWS(3, 0, -1, -1);
    /* a flip nobody reported on a screen that then lost its monitor: the report from its old head belongs to the screen that has it now */
    lose_flips = 1; IS(nvc_head_flip(0, 1), 0); lose_flips = 0; plugit(3, 0); rounds(3000); IS(shows(0), -1);
    heads[0].flip_head = heads[1].flip_head; heads[0].flips_asked = heads[0].flips_done + 1;
    IS(nvc_head_flip(1, 1), 0); IS(nvc_head_flip_pending(1), 0); down();

    /* whose head: the first one must not take the only one another can have */
    clean(); heads_of[0] = 0x3; heads_of[1] = 0x1; heads_of[2] = 0x6; heads_of[3] = 0xc;
    for (i = 0; i < 4; i++) sock[i].there = 1;
    IS(up(), 0); SHOWS(0, 1, 2, 3); IS(heads[0].khead, 1); IS(heads[1].khead, 0); IS(heads[2].khead, 2); IS(heads[3].khead, 3); down();
    /* two sockets on one head: the second stays dark, and has it once the first is gone */
    clean(); heads_of[0] = heads_of[1] = 0x2; sock[0].there = sock[1].there = sock[2].there = 1;
    refusals = 0; IS(up(), 0); n = sets; rounds(4000); IS(lit(), 2); IS(shows(0), 0); IS(sets, n); IS(has_memory(), 4); IS(refusals, 1);
    plugit(0, 0); rounds(4000); IS(lit(), 2); IS(shows(0), 1); IS(heads[0].khead, 1); down();

    /* more than the card can feed: the running ones aren't touched, the last one is dark, and lit once there is room */
    clean(); budget = 2ull * (2080ull * 1120 * 60) + 1000;
    for (i = 0; i < 3; i++) sock[i].there = 1;
    refusals = 0; IS(up(), 0); SHOWS(0, 1, -1, -1); IS(has_memory(), 4); IS(live, 8); n = sets; rounds(12000); IS(sets, n); IS(refusals, 1); SHOWS(0, 1, -1, -1);
    IS(nvc_head_flip(0, 1), 0); IS(nvc_head_flip(1, 1), 0);
    plugit(1, 0); rounds(6000); IS(shows(0), 0); IS(lit(), 2); IS(shows(1), 2); down();

    /* four 4K monitors in a BAR1 of 256 MB, 16 of them for others: all fit, each with a second surface, the first one's in the processor's reach */
    clean(); window = 240ull << 20;
    for (i = 0; i < 4; i++) { sock[i].w = 3840; sock[i].h = 2160; sock[i].there = 1; }
    refusals = 0; IS(up(), 0); SHOWS(0, 1, 2, 3); IS(refusals, 0); IS(live, 8); IS(mapped, 5 * DARK_CAP);
    for (h = 0; h < 4; h++) { IS(nvc_head_second(h), DARK_CAP); IS(nvc_head_second_near(h), !h); IS(nvc_head_flip(h, 1), 0); }
    IS(nvc_panic_surface(&w, &w, &w) == (char *)heads[0].kmem_va + DARK_CAP, 1); IS(heads[1].panic_surf.va == NULL, 1); IS(nvc_head_flip(1, 0), 0); IS(heads[1].panic_surf.va == heads[1].kmem_va, 1);
    rounds(3000); down(); IS(up(), 0); SHOWS(0, 1, 2, 3); IS(mapped, 5 * DARK_CAP); down();
    /* four of 5120x2880: the first one leaves its second to the card too, or the fourth had no room */
    clean(); window = 240ull << 20;
    for (i = 0; i < 4; i++) { sock[i].w = 5120; sock[i].h = 2880; sock[i].there = 1; }
    refusals = 0; IS(up(), 0); SHOWS(0, 1, 2, 3); IS(refusals, 0); IS(live, 8); IS(mapped <= window, 1); for (h = 0; h < 4; h++) { IS(nvc_head_second_near(h), 0); IS(nvc_head_second(h) != 0, 1); } down();
    /* a small BAR1, 120 MB for the screens: three of 4K fit, the fourth is refused, and has the room of one that is gone after the next start */
    clean(); window = 120ull << 20; the_dev.desc.bar[1].size = 128ull << 20;
    for (i = 0; i < 4; i++) { sock[i].w = 3840; sock[i].h = 2160; sock[i].there = 1; }
    refusals = 0; IS(up(), 0); SHOWS(0, 1, 2, -1); IS(refusals, 1); IS(has_memory(), 3); IS(live, 6); IS(mapped <= window, 1); n = sets; rounds(6000); IS(sets, n);
    down(); sock[0].there = 0; IS(up(), 0); IS(lit(), 3); IS(on_card(), 3); down(); the_dev.desc.bar[1].size = 256ull << 20;

    /* one screen (the default) whose monitor can do 2560x1440 too, and no room for two such surfaces, only for one: both of the size that is shown, both in the processor's
     * reach, as before there were several screens; never one large one and the second out of reach */
    clean(); arg_heads = 0; window = 20ull << 20; sock[0].there = 1; sock[0].more[0] = 3;
    IS(up(), 0); SHOWS(0, -1, -1, -1); IS(live, 2); IS(nvc_head_second(0) != 0, 1); IS(nvc_head_second_near(0), 1); IS(mapped, 2 * nvc_head_second(0)); IS(nvc_head_second(0) < 2560 * 1440 * 4, 1);
    rounds(3000); down();

    /* a card with fewer heads than asked for, or more asked for than there can be */
    clean(); arg_heads = 99; IS(nvc_heads(), 4); arg_heads = 2;
    for (i = 0; i < 4; i++) sock[i].there = 1;
    IS(up(), 0); IS(heads_n, 2); IS(lit(), 2); rounds(3000); IS(on_card(), 2); IS(nvc_head_start(2, &screen[2]), -1); IS(nvc_head_start(4, &screen[0]), -1); down();
    arg_heads = 4; card_heads = 2; IS(up(), 0); IS(heads_n, 2); IS(lit(), 2); IS(nvc_head_start(2, &screen[2]), -1); down(); card_heads = 4;

    /* the simulated card's made-up screens, that macOS is tried with (nvc_mock): plugged, pulled, refused, asleep; no call to NVKMS */
    clean(); sim_mock = 1; arg_heads = 4; the_dev.desc.bar[1].phys = 0x90000000; the_dev.desc.bar[1].size = 256 << 20; n = sets;
    IS(up(), 0); IS(heads_n, 4); IS(!!sim_switch, 1); IS(screen[0].mode.width, 1280); IS(nvc_head_seen(0), 1); IS(screen[1].dark, 1); IS(screen[1].va != NULL, 1); IS(screen[1].mode.width, 1920); IS(round_(), 0);
#define MOCK(v) (*sim_switch = (v), sim_changed(), nvc_display_wait(3000000))
    IS(MOCK(3), 1); IS(round_(), 1); IS(nvc_head_seen(1), 1); IS(screen[1].mode.width, 1920); IS(screen[1].edid_len, 128); IS(screen[1].edid[12], 2); IS(nvc_head_seen(2), 0);
    for (i = h = 0; i < 128; i++) h += screen[1].edid[i];
    IS(h & 255, 0); IS(memcmp(screen[1].edid + 77, "Mock screen 2", 13), 0);
    IS(MOCK(0x40f), 1); IS(round_(), 1); IS(nvc_head_seen(2), 0); IS(nvc_head_seen(3), 1); IS(screen[3].mode.height, 1440); IS(round_(), 0);
    { void *va = screen[1].va; uint32_t s = nvc_head_serial(1); IS(MOCK(0x40d), 1); IS(round_(), 1 - 1); IS(nvc_head_seen(1), 0); IS(nvc_head_seen(0), 1);
      IS(MOCK(0xf), 1); IS(round_(), 2); IS(screen[1].va == va, 1); IS(nvc_head_serial(1) != s, 1); IS(nvc_head_seen(2), 1); IS(screen[2].mode.width, 1280); }
    IS(MOCK(0xe), 1); round_(); IS(nvc_head_seen(0), 0); IS(MOCK(0xf), 1); IS(round_(), 1); IS(nvc_head_seen(0), 1);
    down(); IS(!heads[1].mock_va && !heads[3].mock_va && !sim_switch, 1); IS(up(), 0); IS(nvc_head_seen(0) + nvc_head_seen(1) + nvc_head_seen(2) + nvc_head_seen(3), 4);
    /* each made-up screen's tables and checksums: one screen's colours leave the others' alone, through all four places, over pulling and a sleep */
    {   static NvU16 g[4][3][NVC_COLOURS];
        uint32_t v[4][3], w3[3], is[3], plain[4], of[4][5];
        unsigned places[4] = { 0 };
        int k, j, c;
        for (h = 0; h < 4; h++) { NvU32 *p = screen[h].va; for (i = 0; i < (int)(screen[h].pitch / 4 * screen[h].mode.height); i++) p[i] = (NvU32)(i + h) * 2654435761u; }
        for (h = 0; h < 4; h++) { IS(nvc_head_crc(h, v[h], is), 7); IS(is[0], 0); IS(v[h][0] == v[h][1], 1); plain[h] = v[h][1]; for (i = 0; i < h; i++) IS(plain[i] != plain[h], 1); }
        for (k = 0; k < 80; k++) {
            h = k % 4; j = k / 4 % 5;
            for (i = 0; i < NVC_COLOURS; i++) for (c = 0; c < 3; c++) g[h][c][i] = (NvU16)(i * 64 * (c == (h + j) % 3 ? 5 + j : 12) / 12);
            IS(nvc_head_colours(h, g[h][0]), 0); nap(70);
            for (i = 0; i < 4; i++) {
                IS(nvc_head_crc(i, w3, is), 7); IS(w3[0], v[i][0]); IS(is[2], 1);
                if (i != h) { IS(w3[1], v[i][1]); IS(w3[2], v[i][2]); continue; }
                IS(w3[1] != plain[i], 1); places[i] |= 1u << (is[0] & 31);
                if (k < 20) of[i][j] = w3[1];
                IS(w3[1], of[i][j]); v[i][1] = w3[1]; v[i][2] = w3[2];
            }
        }
        for (h = 0; h < 4; h++) { IS(places[h], 30); for (i = 0; i < 5; i++) for (j = 0; j < i; j++) IS(of[h][i] != of[h][j], 1); }
        IS(nvc_head_flip(1, 0), 0); for (h = 0; h < 4; h++) { IS(nvc_head_crc(h, w3, is), 7); IS(memcmp(w3, v[h], 12), 0); }
        /* pulled: no checksum, a table is kept, and the monitor that comes back has it */
        IS(MOCK(0xd), 1); round_(); IS(nvc_head_crc(1, w3, is), 0); IS(nvc_head_colours(1, g[1][0]), 1); IS(nvc_head_crc(2, w3, is), 7); IS(w3[1], v[2][1]);
        IS(MOCK(0xf), 1); IS(round_(), 1); nap(70); IS(nvc_head_crc(1, w3, is), 7); IS(w3[1], v[1][1]);
        IS(nvc_head_colours(3, NULL), 0); nap(70); IS(nvc_head_crc(3, w3, is), 7); IS(w3[1], plain[3]); IS(nvc_head_crc(0, w3, is), 7); IS(w3[1], v[0][1]);
        down(); for (h = 0; h < 4; h++) { IS(oluts[h].va == NULL, 1); IS(nvc_head_crc(h, w3, is), 0); }
        IS(up(), 0); nap(70); for (h = 0; h < 4; h++) { uint32_t t[2]; nvc_head_table(h, t); IS(t[0] != 0, h != 3); IS(nvc_head_crc(h, w3, is), 7); }
    }
    IS(sets, n); down();
    /* monitors that change places while it sleeps with nvc_sleep=2: the same ones are lit at once, others are looked at first and never lit at the old size */
    clean(); sim_mock = 1; arg_swap = 1; arg_heads = 2; IS(up(), 0); MOCK(0x240003); round_(); IS(screen[0].mode.width, 3840); IS(screen[1].mode.width, 1920);
    IS(nvc_display_rest(), 0); IS(nvc_display_wake(), 0); IS(heads[0].dark + heads[1].dark, 0);
    IS(nvc_display_rest(), 0); *sim_switch = 0x40420003; sim_changed(); IS(nvc_display_wake(), 0); IS(heads[0].dark + heads[1].dark, 2);
    round_(); IS(screen[0].mode.width, 1920); IS(screen[1].mode.width, 3840); IS(heads[0].dark + heads[1].dark, 0);
    down(); arg_swap = 0; sim_mock = 0;

    printf(bad ? "headsim: %d FAILED\n" : "headsim: ok (%d)\n", bad ? bad : sets);
    return bad != 0;
}
