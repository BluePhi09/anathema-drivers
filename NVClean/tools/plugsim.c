/* plugsim.c: src/nvos/kms.c itself on this machine, over a made-up modesetting core whose monitors are pulled and plugged at bad moments.
 * Proves what the driver asks for and when, nothing about a card. SPDX-License-Identifier: MIT */
#include "../src/nvos/kms.c"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int bad;
/* the driver's clock runs four times as fast as the wall's, nap() and within() count in its milliseconds */
enum { SPEED = 4 };
static void nap(int ms) { usleep((useconds_t)(ms * 1000 / SPEED)); }
#define IS(e, want) do { long g_ = (long)(e), w_ = (long)(want); if (g_ != w_) { printf("plugsim:%d: " #e " is %ld, not %ld\n", __LINE__, g_, w_); bad++; } } while (0)

/* ---- the sockets */
enum { SOCKETS = 4 };
static volatile struct { int there, noedid; NvU32 w, h, more[7]; } sock[SOCKETS];       /* more: rates beside 60 Hz; 1 is an interlaced one, 2 another size */
static volatile int asks, sets, fail_sets, lose_flips, pull_in_set = -1, freed;
static volatile NvU32 no_mhz, fail_mhz, last_mhz;      /* a rate the core refuses when asked, one it takes and then fails on */
static volatile int flying_in_set, hangs;               /* hangs: the call for hang_mhz doesn't come back as long as this is set */
static volatile NvU32 hang_mhz;
static volatile NvU32 mask, last_sw, last_dw, last_dh, on_heads;
static void (*volatile cb)(const struct NvKmsKapiEvent *);
static NvU32 heads_of[SOCKETS] = { 0xf, 0xf, 0xf, 0x2 };

static void report(int i)
{
    struct NvKmsKapiEvent e;
    memset(&e, 0, sizeof(e));
    e.type = NVKMS_EVENT_TYPE_DPY_CHANGED;
    e.u.displayChanged.display = 0x100u << i;
    if (cb && mask & 1u << e.type) cb(&e);
}
static void plugit(int i, int there) { sock[i].there = there; report(i); }
static int which(NvKmsKapiDisplay d) { return __builtin_ctz(d) - 8; }

static NvU32 f_enum(void (*c)(const struct NvKmsKapiGpuInfo *)) { struct NvKmsKapiGpuInfo g; memset(&g, 0, sizeof(g)); c(&g); return 1; }
static struct NvKmsKapiDevice *f_dev(const struct NvKmsKapiAllocateDeviceParams *p) { cb = p->eventCallback; return (void *)1; }
static void f_free(struct NvKmsKapiDevice *d) { (void)d; cb = NULL; mask = 0; freed++; }
static NvBool f_grab(struct NvKmsKapiDevice *d) { (void)d; return 1; }
static void f_rel(struct NvKmsKapiDevice *d) { (void)d; on_heads = 0; }
static NvBool f_res(struct NvKmsKapiDevice *d, struct NvKmsKapiDeviceResourcesInfo *r) { (void)d; memset(r, 0, sizeof(*r)); r->numHeads = 4; r->caps.pitchAlignment = 256; r->caps.hasVideoMemory = 1; return 1; }
static NvBool f_disps(struct NvKmsKapiDevice *d, NvU32 *n, NvKmsKapiDisplay *o) { int i; (void)d; for (i = 0; i < SOCKETS; i++) o[i] = 0x100u << i; *n = SOCKETS; return 1; }
static NvBool f_static(struct NvKmsKapiDevice *d, NvKmsKapiDisplay x, struct NvKmsKapiStaticDisplayInfo *s) { (void)d; s->headMask = heads_of[which(x)]; return 1; }
static NvBool f_conn(struct NvKmsKapiDevice *d, NvKmsKapiConnector x, struct NvKmsKapiConnectorInfo *s) { (void)d; (void)x; (void)s; return 1; }
static NvBool f_dyn(struct NvKmsKapiDevice *d, struct NvKmsKapiDynamicDisplayParams *p)
{
    const int i = which(p->handle);
    (void)d; asks++;
    p->connected = sock[i].there != 0;
    if (p->connected && !sock[i].noedid) { p->edid.bufferSize = 256; memset(p->edid.buffer, 0x40 + i + (int)sock[i].h % 100, 256); }
    return 1;
}
static int f_mode(struct NvKmsKapiDevice *d, NvKmsKapiDisplay x, NvU32 n, struct NvKmsKapiDisplayMode *m, NvBool *v, NvBool *p)
{
    const int i = which(x);
    (void)d;
    if (n > 7 || (n && !sock[i].more[n - 1]) || sock[i].noedid || !sock[i].there) return 0;
    memset(m, 0, sizeof(*m));
    m->timings.hVisible = sock[i].w; m->timings.vVisible = sock[i].h; m->timings.refreshRate = 60000;
    m->timings.hTotal = sock[i].w + 160; m->timings.vTotal = sock[i].h + 40;
    m->timings.pixelClockHz = m->timings.hTotal * m->timings.vTotal * 60;
    *v = *p = 1;
    if (n) {
        const NvU32 mhz = sock[i].more[n - 1];
        *p = 0;
        if (mhz == 1) m->timings.flags.interlaced = 1;
        else if (mhz == 2) { m->timings.hVisible = 800; m->timings.vVisible = 600; m->timings.refreshRate = 72000; }
        else { m->timings.refreshRate = mhz; m->timings.pixelClockHz = (NvU32)((NvU64)m->timings.hTotal * m->timings.vTotal * mhz / 1000); }
        if (mhz == 200000) *v = 0;
    }
    return 1;
}
/* a monitor that says nothing of itself takes the standard mode; one that does only its own */
static NvBool f_valid(struct NvKmsKapiDevice *d, NvKmsKapiDisplay x, const struct NvKmsKapiDisplayMode *m) { (void)d; (void)m; return sock[which(x)].noedid == 1; }
static NvBool f_set(struct NvKmsKapiDevice *d, const struct NvKmsKapiRequestedModeSetConfig *q, struct NvKmsKapiModeSetReplyConfig *r, const NvBool commit)
{
    NvU32 h = (NvU32)__builtin_ctz(q->headsMask);
    const struct NvKmsKapiHeadRequestedConfig *c = &q->headRequestedConfig[h];
    const struct NvKmsKapiLayerConfig *l = &c->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].config;
    (void)d;
    r->flipResult = NV_KMS_FLIP_RESULT_SUCCESS;
    if (!commit) return c->modeSetConfig.mode.timings.refreshRate != no_mhz;
    if (c->flags.activeChanged) {
        if (!c->modeSetConfig.bActive) { on_heads &= ~(1u << h); return 1; }
        sets++;
        while (hangs && c->modeSetConfig.mode.timings.refreshRate == hang_mhz) nap(10);
        report(which(c->modeSetConfig.displays[0]));                    /* the link's training stirs up a report of its own */
        if (pull_in_set >= 0) { plugit(pull_in_set, 0); pull_in_set = -1; }
        if (flips_done != flips_asked) flying_in_set++;
        if (fail_sets || c->modeSetConfig.mode.timings.refreshRate == fail_mhz) return 0;
        last_mhz = c->modeSetConfig.mode.timings.refreshRate;
        on_heads |= 1u << h;
        last_sw = l->srcWidth; last_dw = l->dstWidth; last_dh = l->dstHeight;
        if ((NvU32)l->dstX + l->dstWidth > c->modeSetConfig.mode.timings.hVisible || (NvU32)l->dstY + l->dstHeight > c->modeSetConfig.mode.timings.vVisible) { printf("plugsim: a picture outside the monitor\n"); bad++; }
        return 1;
    }
    { struct NvKmsKapiEvent e; memset(&e, 0, sizeof(e)); e.type = NVKMS_EVENT_TYPE_FLIP_OCCURRED; e.u.flipOccurred.head = h; e.u.flipOccurred.layer = NVKMS_KAPI_LAYER_PRIMARY_IDX;
      if (on_heads & 1u << h && mask & 1u << e.type && !lose_flips) cb(&e); }
    return 1;
}
static NvBool f_interest(const struct NvKmsKapiDevice *d, const NvU32 m) { (void)d; mask = m; return 1; }
static struct NvKmsKapiMemory *f_mem(struct NvKmsKapiDevice *d, struct NvKmsKapiAllocateMemoryParams *p) { (void)d; return (void *)calloc(1, p->size); }
static void f_memfree(struct NvKmsKapiDevice *d, struct NvKmsKapiMemory *m) { (void)d; free(m); }
static NvBool f_map(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *m, NvKmsKapiMappingType t, void **o) { (void)d; (void)t; *o = (void *)m; return 1; }
static void f_unmap(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *m, NvKmsKapiMappingType t, const void *o) { (void)d; (void)m; (void)t; (void)o; }
static struct NvKmsKapiSurface *f_surf(struct NvKmsKapiDevice *d, struct NvKmsKapiCreateSurfaceParams *p) { (void)d; (void)p; return malloc(1); }
static void f_surffree(struct NvKmsKapiDevice *d, struct NvKmsKapiSurface *s) { (void)d; free(s); }

NvBool nvKmsKapiGetFunctionsTableInternal(struct NvKmsKapiFunctionsTable *t)
{
    t->enumerateGpus = f_enum; t->allocateDevice = f_dev; t->freeDevice = f_free; t->grabOwnership = f_grab; t->releaseOwnership = f_rel;
    t->getDeviceResourcesInfo = f_res; t->getDisplays = f_disps; t->getStaticDisplayInfo = f_static; t->getConnectorInfo = f_conn;
    t->getDynamicDisplayInfo = f_dyn; t->getDisplayMode = f_mode; t->validateDisplayMode = f_valid; t->applyModeSetConfig = f_set;
    t->declareEventInterest = f_interest; t->allocateMemory = f_mem; t->freeMemory = f_memfree; t->mapMemory = f_map; t->unmapMemory = f_unmap;
    t->createSurface = f_surf; t->destroySurface = f_surffree;
    return 1;
}

#include "plugsim-mk.h"

/* ---- plugWatch without macOS */
static volatile int leave, lit_count;
static volatile NvU32 lit_w, lit_h, lit_edid, keep;
static nvc_display shown;                      /* what macOS was told last, under no lock: the test asks when nothing moves */
static void *watch(void *x)
{
    nvc_display *d = calloc(1, sizeof(*d));
    (void)x;
    while (!leave) {
        nvc_display_wait(nvc_display_seen() ? 10000000 : 2000000);
        if (leave) break;
        if (!nvc_display_look(d, 0, keep) || nvc_display_light(d) || d->serial != nvc_display_serial()) continue;
        lit_w = d->mode.width; lit_h = d->mode.height; lit_edid = d->edid_len;
        shown = *d;
        lit_count++;
    }
    free(d);
    return NULL;
}
static int within(volatile int *v, int want, int ms) { for (; ms > 0 && *v != want; ms -= 10) nap(10); return *v == want; }
static void *unhang(void *x) { nap((int)(long)x); hangs = 0; return NULL; }
static volatile int storming;
static void *storm(void *x) { (void)x; while (storming) { report(1); usleep(50); } return NULL; }

int main(int argc, char **argv)
{
    nvc_display d;
    pthread_t t, t2;
    int i, n;
    struct timespec a, b;

    (void)argv; talk = argc > 1; setvbuf(stdout, NULL, _IOLBF, 0);

    /* no monitor, then one: within 2 s, by the report and not by the slow look */
    IS(nvc_display_start(&d), 0);
    IS(d.dark, 1);
    IS(mask, 1u << NVKMS_EVENT_TYPE_DPY_CHANGED | 1u << NVKMS_EVENT_TYPE_DYNAMIC_DPY_CONNECTED | 1u << NVKMS_EVENT_TYPE_FLIP_OCCURRED);
    pthread_create(&t, NULL, watch, NULL);
    sock[1].w = 1920; sock[1].h = 1080;
    plugit(1, 1);
    IS(within(&lit_count, 1, 1500), 1);
    IS(lit_w, 1920);
    for (i = 0; i < 20; i++) { IS(nvc_display_flip(i & 1), 0); IS(nvc_display_flip_pending(), 0); }
    nap(4000);
    IS(sets, 1);                                    /* the report of its own mode set: no second one */
    /* pulled and back so fast that no look saw it gone */
    plugit(1, 0); nap(100); plugit(1, 1);
    IS(within(&lit_count, 2, 2500), 1);
    /* pulled: flips go on; swapped for one of another size without the running mode: scaled, macOS's size stays */
    plugit(1, 0); nap(900);
    IS(nvc_display_seen(), 0);
    IS(nvc_display_flip(1), 0);
    sock[1].w = 1280; sock[1].h = 1024;
    plugit(1, 1);
    IS(within(&lit_count, 3, 5000), 1);
    IS(lit_w, 1920); IS(lit_h, 1080); IS(last_sw, 1920); IS(last_dw, 1280); IS(last_dh, 720);
    /* pulled with a flip on its way that is never reported: the next monitor's flips don't wait for it */
    n = lit_count; lose_flips = 1; IS(nvc_display_flip(0), 0); IS(nvc_display_flip_pending(), 1); plugit(1, 0); nap(900); lose_flips = 0; plugit(1, 1);
    IS(within(&lit_count, n + 1, 9500), 1);
    IS(nvc_display_flip_pending(), 0); IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0);
    /* a storm of reports: few questions, flips still work, no mode set for another socket's sake */
    n = asks; i = sets; storming = 1; pthread_create(&t2, NULL, storm, NULL);
    sock[1].there = 1; nap(4000); IS(nvc_display_flip(0), 0); storming = 0; pthread_join(t2, NULL);
    IS(asks - n <= 5 * 4, 1); IS(sets - i <= 2, 1);
    nap(1000);
    /* pulled in the middle of the mode set that lights it, then back */
    plugit(1, 0); nap(900); pull_in_set = 1; plugit(1, 1);
    for (i = 0; i < 1000 && pull_in_set >= 0; i++) nap(10);
    nap(1000);
    IS(nvc_display_seen(), 0);
    n = lit_count; plugit(1, 1);
    IS(within(&lit_count, n + 1, 9500), 1);
    /* another socket whose monitor has another head and no EDID that could be read: the standard mode, and the old head is off */
    plugit(1, 0); sock[3].noedid = 1; n = lit_count; plugit(3, 1);
    IS(within(&lit_count, n + 1, 9500), 1);
    IS(lit_edid, 0); IS(on_heads, 2); IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0);
    /* one that nothing suits and no mode can be set on: tried a few times, then left alone, and flips go on */
    plugit(3, 0); nap(800); fail_sets = 1; n = sets; plugit(3, 1); for (i = 0; i < 500 && sets - n < PLUG_TRIES; i++) nap(100);
    IS(sets - n, PLUG_TRIES); nap(18000); IS(sets - n, PLUG_TRIES);
    IS(nvc_display_flip(0), 0);
    fail_sets = 0;
    /* asleep: nobody asks the card, whatever is pulled; awake again it starts with what is there */
    nvc_display_stop(); n = asks;
    sock[3].there = 0; sock[1].there = 1; sock[1].w = 1920; sock[1].h = 1080; __sync_fetch_and_add(&plug_events, 5); mk_wakeup((void *)&plug_events, 1);
    nap(3000); IS(asks, n);
    IS(nvc_display_start(&d), 0); IS(d.dark, 0); IS(d.serial, nvc_display_serial());
    /* rates: what the monitor and the card can do, in the order of a real one; numbers from 2 */
    static nvc_modelist l;
    const nvc_listed *m;
    static const NvU32 rates[] = { 59940, 144000, 1, 200000, 59945, 120000, 2 };
    for (i = 0; i < 7; i++) sock[1].more[i] = rates[i];
    IS(nvc_display_modes(&l, &d), 4);                                   /* no interlaced one, none the core calls bad, 59.945 is 59.94 */
    IS(l.m[0].t.mhz, 60000); IS(l.m[0].id, 2); IS(l.m[0].preferred, 1); IS(l.m[1].t.mhz, 144000); IS(l.m[2].t.mhz, 120000); IS(l.m[3].preferred, 0);
    /* a change with a flip under way: the head changes only when it is reported or given up, and the next ones are not taken for it */
    m = modes_find(&l, l.m[1].id); n = sets; i = (int)d.serial;
    lose_flips = 1; IS(nvc_display_flip(1), 0); lose_flips = 0;
    { const NvU64 t0 = mk_now_ns(); IS(nvc_display_set(&d, &l, m), 0); IS(mk_now_ns() - t0 >= 100000000ull, 1); IS(mk_now_ns() - t0 < 2000000000ull, 1); }
    IS(last_mhz, 144000); IS(sets, n + 1); IS(d.mode.refresh_mhz, 144000); IS(d.shown.mhz, 144000); IS(d.serial, i); IS(lit_w, 1920);
    IS(nvc_display_flip_pending(), 0); IS(nvc_display_flip(0), 0); IS(nvc_display_flip_pending(), 0);
    nap(2000); IS(sets, n + 1);                                         /* its own report lights nothing again */
    /* one the core refuses when asked: nothing is touched */
    no_mhz = 120000; IS(nvc_display_set(&d, &l, &l.m[2]), -1); IS(sets, n + 1); IS(d.shown.mhz, 144000); no_mhz = 0;
    /* one that fails when it is set: the last good one is back, and flips go on */
    fail_mhz = 120000; IS(nvc_display_set(&d, &l, &l.m[2]), -2); IS(last_mhz, 144000); IS(d.shown.mhz, 144000); IS(sets, n + 3); IS(nvc_display_seen(), 1);
    IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0); fail_mhz = 0;
    /* pulled and back: the rate that was chosen, and the numbers are the same */
    keep = 144000; n = lit_count; plugit(1, 0); nap(900);
    IS(nvc_display_set(&d, &l, &l.m[0]), -1);                           /* nobody there */
    plugit(1, 1); IS(within(&lit_count, n + 1, 9500), 1); IS(last_mhz, 144000);
    IS(nvc_display_set(&d, &l, &l.m[0]), -1);                           /* the list of before */
    { const int id = m->id; d = shown; IS(nvc_display_modes(&l, &d), 4); IS(l.m[0].id, id); IS(l.m[0].t.mhz, 144000); IS(l.m[1].id, 2); IS(l.m[1].preferred, 1); }
    /* it comes back but no longer takes that rate: the one near 60 Hz after the first try */
    n = lit_count; fail_mhz = 144000; plugit(1, 0); nap(900); plugit(1, 1); IS(within(&lit_count, n + 1, 19000), 1); IS(last_mhz, 60000); fail_mhz = 0;
    /* neither the new one nor the one before: dark, flips go on, and the watch lights it by itself */
    nap(9000); d = shown; IS(nvc_display_modes(&l, &d), 4); keep = 0; n = lit_count;
    fail_sets = 1; IS(nvc_display_set(&d, &l, &l.m[1]), -2); IS(nvc_display_seen(), 0); IS(nvc_display_flip(0), 0); fail_sets = 0;
    IS(within(&lit_count, n + 1, 9500), 1); IS(last_mhz, 60000); IS(nvc_display_seen(), 1);
    /* another monitor, scaled: its rates with macOS's size */
    n = lit_count; plugit(1, 0); nap(900); sock[1].w = 1280; sock[1].h = 1024; plugit(1, 1); IS(within(&lit_count, n + 1, 9500), 1);
    d = shown; IS(nvc_display_modes(&l, &d), 4); IS(l.m[0].w, 1920); IS(l.m[0].t.h, 1280); IS(d.mode.h_active, 1920);
    IS(nvc_display_set(&d, &l, &l.m[1]), 0); IS(last_sw, 1920); IS(last_dw, 1280); IS(last_mhz, l.m[1].t.mhz); IS(d.mode.width, 1920);
    /* a call that is slow is waited for, and so is the flip behind it */
    nap(9000); d = shown; IS(nvc_display_modes(&l, &d), 4);
    m = &l.m[1]; hang_mhz = m->t.mhz; hangs = 1; pthread_create(&t2, NULL, unhang, (void *)3000L);
    { const NvU64 t0 = mk_now_ns(); IS(nvc_display_set(&d, &l, m), 0); IS(mk_now_ns() - t0 >= 3000000000ull, 1); } pthread_join(t2, NULL); IS(d.shown.mhz, hang_mhz);
    /* one that hangs: the gate is free after 10 s, nobody else waits longer; when it comes back after all, the mode macOS counts on is set again */
    m = &l.m[2]; hang_mhz = m->t.mhz; hangs = 1; n = sets; i = (int)d.shown.mhz;
    { const NvU64 t0 = mk_now_ns(); IS(nvc_display_set(&d, &l, m), -3); IS(mk_now_ns() - t0 >= 10000000000ull, 1); IS(mk_now_ns() - t0 < 11000000000ull, 1); }
    IS(d.shown.mhz, i); IS(sets, n + 1); nap(300);
    { static nvc_display d2; const NvU64 t0 = mk_now_ns(); IS(nvc_display_flip(1), -1); IS(nvc_display_look(&d2, 0, 0), 0); IS(nvc_display_set(&d, &l, &l.m[3]), -1); IS(mk_now_ns() - t0 < 500000000ull, 1); }
    hangs = 0; nap(1000); IS(sets, n + 2); IS(last_mhz, i); IS(nvc_display_free(), 1);
    IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0); IS(nvc_display_set(&d, &l, m), 0); IS(last_mhz, hang_mhz);
    /* the driver goes with a report pending: the watch is out at once, and nothing is lit any more */
    nap(500); n = sets; plugit(1, 0); plugit(1, 1);
    leave = 1; nvc_display_leave();
    clock_gettime(CLOCK_MONOTONIC, &a); pthread_join(t, NULL); clock_gettime(CLOCK_MONOTONIC, &b);
    IS((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 300, 1);
    IS(nvc_display_look(&d, 0, 0), 0); IS(sets, n);
    { const NvU64 t0 = mk_now_ns(); nvc_display_wait(20000000); nvc_display_wait(20000000); IS(mk_now_ns() - t0 < 5000000000ull, 1); }
    nvc_display_stop(); IS(cb == NULL, 1);
    /* the PC sleeps while a call hangs: the display is given up, the card isn't stopped under the call and nothing is asked of it afterwards */
    IS(nvc_display_start(&d), 0); IS(nvc_display_modes(&l, &d) > 1, 1);
    m = &l.m[1]; hang_mhz = m->t.mhz; hangs = 1; IS(nvc_display_set(&d, &l, m), -3); n = sets; i = freed;
    IS(nvc_display_free(), 0); nvc_display_stop(); IS(freed, i);
    hangs = 0; nap(1000); IS(sets, n); IS(nvc_display_flip(0), -1); IS(nvc_display_set(&d, &l, &l.m[0]), -1); IS(nvc_display_start(&d), -1); IS(sets, n);
    printf(bad ? "plugsim: %d FAILED\n" : "plugsim: ok (%d)\n", bad ? bad : sets);
    return bad != 0;
}
