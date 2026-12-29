/* plugsim.c: src/nvos/kms.c itself on this machine, over a made-up modesetting core whose monitors are pulled and plugged at bad moments.
 * Proves what the driver asks for and when, nothing about a card. SPDX-License-Identifier: MIT */
#include "../src/nvos/kms.c"
static struct head_state *const hs = heads;             /* the only screen of these tests */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <malloc.h>
#include <sanitizer/asan_interface.h>
const char *__asan_default_options(void);
const char *__asan_default_options(void) { return "detect_leaks=0"; }       /* surfaces are kept on purpose: f_surffree */

static int bad;
/* the driver's clock runs four times as fast as the wall's, nap() and within() count in its milliseconds */
enum { SPEED = 4 };
static void nap(int ms) { usleep((useconds_t)(ms * 1000 / SPEED)); }
#define IS(e, want) do { long g_ = (long)(e), w_ = (long)(want); if (g_ != w_) { printf("plugsim:%d: " #e " is %ld, not %ld\n", __LINE__, g_, w_); bad++; } } while (0)

/* ---- the sockets */
#ifndef SIM_SOCKETS             /* headsim.c has more */
#define SIM_SOCKETS 4
#endif
enum { SOCKETS = SIM_SOCKETS };
static volatile struct { int there, noedid; NvU32 w, h, more[7]; } sock[SOCKETS];       /* more: rates beside 60 Hz; 1 is an interlaced one, 2 and 3 other sizes */
static volatile int asks, sets, fail_sets, lose_flips, pull_in_set = -1, freed, live;       /* live: surfaces */
static volatile NvU32 no_mhz, fail_mhz, last_mhz;      /* a rate the core refuses when asked, one it takes and then fails on */
static volatile int flying_in_set, hangs;               /* hangs: the call for hang_mhz doesn't come back as long as this is set */
static volatile NvU32 hang_mhz;
static volatile NvU64 mem_max, map_max, mem_size;       /* mem_max, map_max: the card gives, BAR1 shows no more than that at once */
struct made { NvU32 w, h, pitch, off, magic; const NvU8 *mem; };
/* the head's colour table: how many surfaces there are for one, what the head was told last, how often, and what it shall refuse */
static NvU32 lut_len = 1025;
static volatile int luts, lut_on, lut_says, lut_no, lut_flips, lut_nomem;
static const NvU8 *lut_at;      /* where the head reads it from */
/* as the chip does it: a request about the table counts from the next frame's start on, and one frame takes one request; until then the one before
 * it is on the screen */
static struct { const NvU8 *at; NvU64 from; } lut_lines[4][64];                                    /* for each head */
static unsigned lut_ns[4];
static const NvU8 *lut_of[4];
static int lut_in_use(NvU32 h, const NvU8 *at, NvU64 now)
{
    const unsigned lut_n = lut_ns[h];
    for (unsigned i = lut_n > 64 ? lut_n - 64 : 0; i < lut_n; i++)
        if (lut_lines[h][i % 64].at == at && (i + 1 == lut_n || lut_lines[h][(i + 1) % 64].from > now)) return 1;
    return 0;
}
static void lut_next(NvU32 h, const NvU8 *addr, NvU32 mhz)
{
    const unsigned lut_n = lut_ns[h];
    const NvU64 now = mk_now_ns(), frame = 1000000000000ULL / (mhz ? mhz : 60000), last = lut_n ? lut_lines[h][(lut_n - 1) % 64].from : 0;
    const NvU64 at = last > now ? last : now;
    lut_lines[h][lut_n % 64].at = addr; lut_lines[h][lut_n % 64].from = (at / frame + 1) * frame; lut_ns[h]++; lut_of[h] = addr;
}
static struct made *volatile last_su;
static struct NvKmsSize core_in;       /* what reached the modesetting core at the last set */
static struct NvKmsRect core_out;
static volatile NvU32 mask, last_sw, last_dw, last_dh, on_heads;
static void (*volatile cb)(const struct NvKmsKapiEvent *);
static NvU32 card_heads = 4;
static int (*set_hook)(const struct NvKmsKapiRequestedModeSetConfig *q);                  /* headsim.c: 0: turned down */
static int (*map_hook)(const void *m, NvU64 size, int on);                                  /* headsim.c: 0: no room */
static NvU32 heads_of[SOCKETS] = { 0xf, 0xf, 0xf, 0x2 };

/* the core at rest over a sleep that keeps RM (restkms.h): what is lit goes out, and a call then is a mistake */
static volatile int core_rests, core_naps;
static void (*rest_hook)(void);                         /* headsim.c: its heads are off */
#define AWAKE(what) do { if (core_rests) { printf("plugsim: " what " while the core rests\n"); bad++; } } while (0)
void nvKmsSuspend(NvU32 id) { (void)id; AWAKE("a suspend"); core_rests = 1; core_naps++; on_heads = 0; if (rest_hook) rest_hook(); }
void nvKmsResume(NvU32 id) { (void)id; if (!core_rests) { printf("plugsim: a resume of a core that runs\n"); bad++; } core_rests = 0; }
void nvKmsKapiSuspendResume(NvBool on) { static int held; if (!!on == held || core_rests) { printf("plugsim: the client side is stopped in the wrong place\n"); bad++; } held = !!on; }
/* the file RM saves into (pm.c); here for the simulated card's pictures */
#include "../src/nvos/tmpfile.h"
static void *file_get(unsigned long long n) { return malloc(n); }
static void file_put(void *p, unsigned long long n) { (void)n; free(p); }
static int file_go(void) { return 0; }
NV_STATUS NV_API_CALL os_allocate_temporary_file(void **f, NvU64 size) { struct nvc_file *n = calloc(1, sizeof(*n)); if (nvc_file_make(n, size, file_get, file_put, file_go)) { free(n); return NV_ERR_NO_MEMORY; } n->open = 1; *f = n; return NV_OK; }
void NV_API_CALL os_close_file(void *f) { nvc_file_drop(f, file_put); free(f); }
NV_STATUS NV_API_CALL os_write_file(void *f, NvU8 *p, NvU64 n, NvU64 at) { return nvc_file_copy(f, p, n, at, 1) ? NV_ERR_INVALID_ARGUMENT : NV_OK; }
NV_STATUS NV_API_CALL os_read_file(void *f, NvU8 *p, NvU64 n, NvU64 at) { return nvc_file_copy(f, p, n, at, 0) ? NV_ERR_INVALID_ARGUMENT : NV_OK; }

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
static NvBool f_res(struct NvKmsKapiDevice *d, struct NvKmsKapiDeviceResourcesInfo *r) { (void)d; memset(r, 0, sizeof(*r)); r->numHeads = card_heads; r->caps.pitchAlignment = 256; r->caps.hasVideoMemory = 1;
    r->lutCaps.olut.supported = 1; r->lutCaps.olut.lutEntries = lut_len; r->lutCaps.olut.entryFormat = NVKMS_LUT_FORMAT_UNORM16; return 1; }
static NvBool f_disps(struct NvKmsKapiDevice *d, NvU32 *n, NvKmsKapiDisplay *o) { int i; (void)d; for (i = 0; i < SOCKETS; i++) o[i] = 0x100u << i; *n = SOCKETS; return 1; }
static NvBool f_static(struct NvKmsKapiDevice *d, NvKmsKapiDisplay x, struct NvKmsKapiStaticDisplayInfo *s) { (void)d; s->headMask = heads_of[which(x)]; return 1; }
static NvBool f_conn(struct NvKmsKapiDevice *d, NvKmsKapiConnector x, struct NvKmsKapiConnectorInfo *s) { (void)d; (void)x; s->type = NVKMS_CONNECTOR_TYPE_HDMI; s->signalFormat = NVKMS_CONNECTOR_SIGNAL_FORMAT_TMDS; return 1; }
static NvBool f_dyn(struct NvKmsKapiDevice *d, struct NvKmsKapiDynamicDisplayParams *p)
{
    const int i = which(p->handle);
    (void)d; asks++; AWAKE("a question about a monitor");
    { struct NvKmsQueryDpyDynamicDataParams q = { 0 }; struct nvkms_per_open o = { 0 }; q.request.dpyId = nvNvU32ToDpyId(p->handle); nvkms_ioctl_from_kapi(&o, NVKMS_IOCTL_QUERY_DPY_DYNAMIC_DATA, &q, sizeof(q)); }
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
    { struct NvKmsValidateModeIndexParams q = { 0 }; struct nvkms_per_open o = { 0 }; q.request.modeIndex = n; nvkms_ioctl_from_kapi(&o, NVKMS_IOCTL_VALIDATE_MODE_INDEX, &q, sizeof(q)); }
    if (n) {
        const NvU32 mhz = sock[i].more[n - 1];
        *p = 0;
        if (mhz == 1) m->timings.flags.interlaced = 1;
        else if (mhz == 2) { m->timings.hVisible = 800; m->timings.vVisible = 600; m->timings.refreshRate = 72000; }
        else if (mhz == 3) { m->timings.hVisible = 2560; m->timings.vVisible = 1440; m->timings.hTotal = 2720; m->timings.vTotal = 1481; m->timings.refreshRate = 75000; }
        else { m->timings.refreshRate = mhz; m->timings.pixelClockHz = (NvU32)((NvU64)m->timings.hTotal * m->timings.vTotal * mhz / 1000); }
        if (mhz == 200000) *v = 0;
    }
    return 1;
}
/* a monitor that says nothing of itself takes the standard mode; one that does only its own */
static NvBool f_valid(struct NvKmsKapiDevice *d, NvKmsKapiDisplay x, const struct NvKmsKapiDisplayMode *m) { (void)d; (void)m; return sock[which(x)].noedid == 1; }
static volatile int slow_flips;                         /* the report comes 20 ms after the flip */
static void *f_later(void *e) { nap(20); if (mask & 1u << NVKMS_EVENT_TYPE_FLIP_OCCURRED) cb(e); free(e); return NULL; }
static NvBool f_set(struct NvKmsKapiDevice *d, const struct NvKmsKapiRequestedModeSetConfig *q, struct NvKmsKapiModeSetReplyConfig *r, const NvBool commit)
{
    NvU32 h = (NvU32)__builtin_ctz(q->headsMask);
    const struct NvKmsKapiHeadRequestedConfig *c = &q->headRequestedConfig[h];
    const struct NvKmsKapiLayerConfig *l = &c->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].config;
    const struct made *su = (const void *)l->surface;
    (void)d; AWAKE("a mode set or flip");
    if (su && (su->magic != 0x5afe || (c->flags.activeChanged && (l->srcWidth != su->w || l->srcHeight != su->h)))) { printf("plugsim: a surface that is gone or of another size\n"); bad++; }
    r->flipResult = NV_KMS_FLIP_RESULT_SUCCESS;
    if (c->flags.activeChanged || c->flags.olutChanged) {       /* nvkms-kapi.c: a mode set always says it, a flip only when asked */
        const struct made *lu = (const void *)c->modeSetConfig.olut.lutSurface;
        /* The place is the REQUEST's offset into the surface's memory. The surface's own offset counts for pictures and the cursor, not for a
         * table (nvkms-hw-flip.c 618; nvkms-evo4.c 692, 86-106; before RTX 50: nvkms-evo3.c 5106, 5075-5090), and nobody complains about one. */
        const NvU8 *at = lu ? lu->mem + c->modeSetConfig.olut.offset : NULL;
        if (c->modeSetConfig.olut.enabled && (!lu || lu->magic != 0x107 || c->modeSetConfig.olut.lutEntries > lut_len)) { printf("plugsim: a colour table that is gone\n"); bad++; return 0; }
        if (c->modeSetConfig.olut.enabled && !c->flags.activeChanged && (lut_in_use(0, at, mk_now_ns()) || lut_in_use(1, at, mk_now_ns()) || lut_in_use(2, at, mk_now_ns()) || lut_in_use(3, at, mk_now_ns()))) { printf("plugsim: the shown colour table was written\n"); bad++; }
        if (c->modeSetConfig.olut.enabled && (c->modeSetConfig.olut.offset & 255 || c->modeSetConfig.olut.offset + 1029 * 8 > 0x10000)) { printf("plugsim: a colour table outside its memory\n"); bad++; return 0; }
        if (c->modeSetConfig.olut.enabled && lut_no) { r->flipResult = NV_KMS_FLIP_RESULT_INVALID_PARAMS; return 0; }
        if (commit) { lut_on = c->modeSetConfig.olut.enabled; lut_at = lut_on ? at : NULL; lut_says++; lut_next(h, lut_at, c->modeSetConfig.mode.timings.refreshRate); }
        if (!c->flags.activeChanged) {
            lut_flips++;
            for (int k = 0; k < NVKMS_KAPI_LAYER_MAX; k++) if (c->layerRequestedConfig[k].flags.surfaceChanged) { printf("plugsim: the colours moved the picture\n"); bad++; }
            return 1;                                           /* and no report */
        }
    }
    if (!commit) return c->modeSetConfig.mode.timings.refreshRate != no_mhz;
    if (c->flags.activeChanged) {
        if (set_hook && !set_hook(q)) { r->flipResult = NV_KMS_FLIP_RESULT_INVALID_PARAMS; sets++; return 0; }
        if (!c->modeSetConfig.bActive) { on_heads &= ~(1u << h); return 1; }
        sets++;
        while (hangs && c->modeSetConfig.mode.timings.refreshRate == hang_mhz) nap(10);
        report(which(c->modeSetConfig.displays[0]));                    /* the link's training stirs up a report of its own */
        if (pull_in_set >= 0) { plugit(pull_in_set, 0); pull_in_set = -1; }
        if (hs->flips_done != hs->flips_asked) flying_in_set++;
        if (fail_sets || c->modeSetConfig.mode.timings.refreshRate == fail_mhz) return 0;
        {   /* kapi's part: the head fetches the mode's size, whatever the layer has */
            struct NvKmsSetModeParams *s = calloc(1, sizeof(*s));
            const struct NvKmsKapiDisplayModeTimings *t = &c->modeSetConfig.mode.timings;
            s->request.disp[0].requestedHeadsBitMask = 1u << h;
            s->request.disp[0].head[h].mode.timings.hVisible = t->hVisible; s->request.disp[0].head[h].mode.timings.vVisible = t->vVisible;
            s->request.disp[0].head[h].viewPortSizeIn.width = t->hVisible; s->request.disp[0].head[h].viewPortSizeIn.height = t->vVisible;
            nvkms_ioctl_from_kapi_try_pmlock(&(struct nvkms_per_open){ 0 }, NVKMS_IOCTL_SET_MODE, s, sizeof(*s));
            free(s);
            /* seen on a RTX 3070: a chip with a scaler behind the head has none for a layer, NVKMS turns the set down */
            if (l->srcWidth != l->dstWidth || l->srcHeight != l->dstHeight || l->dstX || l->dstY || core_in.width != l->srcWidth || core_in.height != l->srcHeight) {
                r->flipResult = NV_KMS_FLIP_RESULT_INVALID_PARAMS; return 0;
            }
            if (core_out.x + core_out.width > t->hVisible || core_out.y + core_out.height > t->vVisible) { printf("plugsim: a picture outside the monitor\n"); bad++; }
        }
        last_mhz = c->modeSetConfig.mode.timings.refreshRate;
        on_heads |= 1u << h;
        last_su = su;
        last_sw = core_in.width; last_dw = core_out.width; last_dh = core_out.height;
        return 1;
    }
    { struct NvKmsKapiEvent e; memset(&e, 0, sizeof(e)); e.type = NVKMS_EVENT_TYPE_FLIP_OCCURRED; e.u.flipOccurred.head = h; e.u.flipOccurred.layer = NVKMS_KAPI_LAYER_PRIMARY_IDX;
      if (slow_flips) { pthread_t t; struct NvKmsKapiEvent *x = malloc(sizeof(e)); *x = e; pthread_create(&t, NULL, f_later, x); pthread_detach(t); }
      else if (on_heads & 1u << h && mask & 1u << e.type && !lose_flips) cb(&e); }
    return 1;
}
static NvBool f_interest(const struct NvKmsKapiDevice *d, const NvU32 m) { (void)d; mask = m; return 1; }
static struct NvKmsKapiMemory *f_mem(struct NvKmsKapiDevice *d, struct NvKmsKapiAllocateMemoryParams *p) { (void)d; if (p->size == 0x10000) mem_size = p->size;
    if (p->size == 0x10000) return lut_nomem ? NULL : (void *)calloc(1, p->size);
    if (mem_max && p->size > mem_max) return NULL; mem_size = p->size; return (void *)calloc(1, p->size); }
static void f_memfree(struct NvKmsKapiDevice *d, struct NvKmsKapiMemory *m) { (void)d; __asan_unpoison_memory_region(m, malloc_usable_size(m)); free(m); }
static NvBool f_map(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *m, NvKmsKapiMappingType t, void **o) { (void)d; (void)t; if (map_max && mem_size > map_max) return 0; if (map_hook && !map_hook(m, mem_size, 1)) return 0; *o = (void *)m; return 1; }
/* src/rm/kapi_mem.c: what lies behind the first bytes is out of the processor's reach */
void *nvc_kapi_map(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *m, NvU64 bytes)
{
    (void)d;
    if (bytes > mem_size || (map_max && bytes > map_max) || (map_hook && !map_hook(m, bytes, 1))) return NULL;
    __asan_poison_memory_region((const char *)m + bytes, mem_size - bytes);
    return (void *)m;
}
static void f_unmap(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *m, NvKmsKapiMappingType t, const void *o) { (void)d; (void)t; (void)o; if (map_hook) map_hook(m, 0, 0); }
static struct NvKmsKapiSurface *f_surf(struct NvKmsKapiDevice *d, struct NvKmsKapiCreateSurfaceParams *p) 
{
    struct made *s;
    (void)d;
    if (p->planes[0].offset & 1023) return NULL;            /* nvkms-surface.c: "The offset must be 1KB-aligned", refused without a word */
    s = malloc(sizeof(*s));
    s->w = p->width; s->h = p->height; s->pitch = p->planes[0].pitch; s->off = (NvU32)p->planes[0].offset; s->magic = 0x5afe;
    s->mem = (const void *)p->planes[0].memory;
    if (p->format == NvKmsSurfaceMemoryFormatR16G16B16A16) {
        if (s->w != 1029 || s->h != 1 || s->pitch < s->w * 8 || s->pitch % 256 || s->off % 256 || s->off + s->pitch > 0x10000) { printf("plugsim: a colour table of a wrong shape\n"); bad++; }
        s->magic = 0x107;
        luts++;
        return (void *)s;
    }
    if (s->pitch < s->w * 4 || s->pitch % 256 || (NvU64)s->off + (NvU64)s->pitch * s->h > malloc_usable_size((void *)s->mem)) { printf("plugsim: a surface past its memory\n"); bad++; }
    live++;
    return (void *)s;
}
static void f_surffree(struct NvKmsKapiDevice *d, struct NvKmsKapiSurface *s) { (void)d; if (((struct made *)s)->magic == 0x107) luts--; else live--; ((struct made *)s)->magic = 0; }       /* not freed: a later use is seen */

static NvBool f_crc(struct NvKmsKapiDevice *d, NvU32 h, struct NvKmsKapiCrcs *c) { (void)d; if (!on_heads) { printf("plugsim: a checksum of a head that is off\n"); bad++; } c->outputCrc32.value = 7 + h; c->outputCrc32.supported = 1; return 1; }

NvBool nvKmsKapiGetFunctionsTableInternal(struct NvKmsKapiFunctionsTable *t)
{
    t->enumerateGpus = f_enum; t->allocateDevice = f_dev; t->freeDevice = f_free; t->grabOwnership = f_grab; t->releaseOwnership = f_rel;
    t->getDeviceResourcesInfo = f_res; t->getDisplays = f_disps; t->getStaticDisplayInfo = f_static; t->getConnectorInfo = f_conn;
    t->getDynamicDisplayInfo = f_dyn; t->getDisplayMode = f_mode; t->validateDisplayMode = f_valid; t->applyModeSetConfig = f_set;
    t->declareEventInterest = f_interest; t->allocateMemory = f_mem; t->freeMemory = f_memfree; t->mapMemory = f_map; t->unmapMemory = f_unmap;
    t->getCRC32 = f_crc;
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

#ifdef HEADSIM
#define main plugsim_main
int main(int argc, char **argv);
#endif
/* The mock card's own head (nvc_mock, mocklut.h): five tables in turn through the four places. A table has the same checksum in every place, another one
 * than the other tables, the plain picture and a black one; the compositor's, before the table, never moves. */
static void mock_tables(void)
{
    static NvU16 g[3][NVC_COLOURS];
    const struct NvKmsKapiFunctionsTable was = kapi;
    uint32_t v[3], is[3], plain, black, of[5] = { 0 }, comp, places = 0;
    NvU32 *pic = malloc(640 * 480 * 4);
    for (int i = 0; i < 640 * 480; i++) pic[i] = (NvU32)i * 2654435761u;
    heads[0].mock_va = pic; mock_head_on(heads, 640, 480, 640 * 4, 60000);
    IS(nvc_display_crc(v, is), 7); comp = v[0]; plain = v[1]; IS(is[0], 0); IS(v[0] == v[1], 1);
    IS(nvc_display_colours(g[0]), 0); nap(100); IS(nvc_display_crc(v, is), 7); black = v[1]; IS(black != plain, 1); IS(is[2], 1);
    for (int k = 0; k < 20; k++) {
        for (int i = 0; i < NVC_COLOURS; i++) for (int c = 0; c < 3; c++) g[c][i] = (NvU16)(k % 5 ? i * 64 * (c == k % 5 % 3 ? 5 - k % 5 : 5) / 6 : 65535 - i * 64);
        IS(nvc_display_colours(g[0]), 0); nap(100); IS(nvc_display_crc(v, is), 7); IS(v[0], comp); IS(is[2], 1); places |= 1u << is[0];
        if (k < 5) of[k] = v[1];
        IS(v[1], of[k % 5]); IS(v[1] != black && v[1] != plain, 1);
        for (int j = 0; j < 5; j++) if (j != k % 5 && of[j] == v[1]) { printf("plugsim: two tables with one checksum on the mock\n"); bad++; }
    }
    IS(places, 30);
    IS(nvc_display_colours(NULL), 0); IS(nvc_display_crc(v, is), 7); IS(v[1], plain);
    nvc_display_stop(); IS(heads[0].mock_va == NULL, 1); IS(oluts[0].va == NULL, 1); IS(nvc_display_colours(NULL), 1);
    free(pic); kapi = was; oluts[0].can = 0;
}

int main(int argc, char **argv)
{
    nvc_display d;
    pthread_t t, t2;
    int i, n, k;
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
    {   /* the colour table: shown at once, over a mode set, for another monitor; refused or without memory: plain, never dark */
        static NvU16 g[3][NVC_COLOURS];
        const NvU16 *e;
        int k;
#define AT(i, c) (((const NvU16 *)(const void *)lut_at)[((i) + 4) * 4 + (c)])
        for (k = 0; k < NVC_COLOURS; k++) { g[0][k] = (NvU16)(k * 64); g[1][k] = (NvU16)(k * 32); g[2][k] = (NvU16)(65535 - k * 64); }
        nap(9000); IS(lut_on, 0); IS(luts, 0); n = lut_says;
        for (k = 0; k < 9; k++) { g[0][5] = (NvU16)k; IS(nvc_display_colours(g[0]), 0); IS(lut_on, 1); IS(AT(5, 0), k); IS(lut_says, n + k + 1); }
        e = (const void *)lut_at;
        for (k = 0; k < 16; k++) IS(e[k], 0);
        for (k = 0; k < 1025; k++) { const int j = k < 1024 ? k : 1023; IS(AT(k, 0), g[0][j]); IS(AT(k, 1), g[1][j]); IS(AT(k, 2), g[2][j]); IS(AT(k, 3), 0); }
        IS(luts, 1); IS(nvc_display_flip_pending(), 0); IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0); IS(lut_says, n + 9);
        lut_no = 1; IS(nvc_display_colours(g[0]), -1); IS(lut_on, 1); lut_no = 0; IS(nvc_display_colours(g[0]), 0); IS(lut_on, 1);
        {   /* five tables in turn through the four places: every place shows every one of them, and what the driver says about it is what the head reads */
            const NvU8 *place[4] = { 0 }; unsigned seen[4] = { 0 }; uint32_t is[2], sum[5] = { 0 };
            for (k = 0; k < 40; k++) {
                g[0][6] = (NvU16)(1000 + k % 5); IS(nvc_display_colours(g[0]), 0); IS(AT(6, 0), 1000 + k % 5);
                nvc_display_table(is); IS(is[0] >= 1 && is[0] <= 4, 1);
                if (is[0] < 1 || is[0] > 4) continue;
                if (!place[is[0] - 1]) place[is[0] - 1] = lut_at;
                IS(place[is[0] - 1] == lut_at, 1); seen[is[0] - 1] |= 1u << k % 5;
                if (k < 5) sum[k] = is[1];
                IS(is[1], sum[k % 5]);
            }
            for (k = 0; k < 4; k++) IS(seen[k], 31);
            for (k = 0; k < 20; k++) if (k % 5 != k / 5 && sum[k % 5] == sum[k / 5]) { printf("plugsim: two tables with one name\n"); bad++; }
            for (k = 0; k < 6; k++) if (place[k % 4] == place[(k + 1 + k / 4) % 4]) { printf("plugsim: two places are one\n"); bad++; }
        }
        for (k = 0; k < 60; k++) IS(nvc_display_colours(k % 7 == 6 ? NULL : g[0]), 0);          /* a program's burst: none is written while it is on the screen (f_set looks) */
        nap(100); lut_no = 1; for (k = 0; k < 6; k++) IS(nvc_display_colours(g[0]), -1); lut_no = 0; IS(nvc_display_colours(g[0]), 0);      /* refused ones don't use the shown one's place up */
        {   uint32_t v[3] = { 0 }, is[3], now[2]; nap(100); IS(nvc_display_crc(v, is), 4); IS(v[2], 7 + heads[0].flip_head); nvc_display_table(now); IS(is[0], now[0]); IS(is[1], now[1]); IS(is[2], 1); }
        IS(nvc_display_colours(NULL), 0); IS(lut_on, 0); IS(nvc_display_flip(0), 0); IS(nvc_display_flip_pending(), 0);
        sets = 1;                                       /* the count below goes on as if this had not been */
    }
    nap(4000);
    IS(sets, 1);                                    /* the report of its own mode set: no second one */
    /* pulled and back so fast that no look saw it gone */
    plugit(1, 0); nap(100); plugit(1, 1);
    IS(within(&lit_count, 2, 2500), 1);
    /* pulled: flips go on; swapped for one of another size without the running mode: it gets its own */
    plugit(1, 0); nap(900);
    IS(nvc_display_seen(), 0);
    IS(nvc_display_flip(1), 0);
    sock[1].w = 1280; sock[1].h = 1024;
    plugit(1, 1);
    IS(within(&lit_count, 3, 5000), 1);
    IS(lit_w, 1280); IS(lit_h, 1024); IS(last_sw, 1280); IS(last_dw, 1280); IS(last_dh, 1024);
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
    core_says = "1920 x 1080 @ 200 Hz\n  Pixel Clock      : 1.00 MHz\nMode is rejected: DP Bandwidth check failed.\n"; look_for = "200.000 Hz, 465920 kHz: refused: DP Bandwidth check failed"; found = 0;
    look_way = "connector HDMI, sent as TMDS, pixel clock up to 600000 kHz"; look_text = "| Pixel Clock      : 1.00 MHz";
    IS(nvc_display_modes(&l, &d), 5);                                   /* no interlaced one, none the core calls bad, 59.945 is 59.94 */
    IS(found_way, 1); IS(found_text, 1);                                /* all the core says about a refused one, and the way it goes out */
    IS(found, 1); look_for = "monitor mode "; found = 0; IS(nvc_display_modes(&l, &d), 5); IS(found, 8); IS(found_way, 1); IS(found_text, 1);        /* each mode it names has a line, with its reason */
    core_says = NULL; look_for = "refused: no reason given"; found = 0; IS(nvc_display_modes(&l, &d), 5); IS(found, 1); look_for = NULL; IS((void *)mode_said == NULL, 1);
    IS(l.m[0].t.mhz, 60000); IS(l.m[0].id, 2); IS(l.m[0].preferred, 1); IS(l.m[1].t.mhz, 144000); IS(l.m[2].t.mhz, 120000); IS(l.m[3].preferred, 0); IS(l.m[4].w, 800); IS(l.m[4].pitch, 3328); IS(l.m[0].pitch, 7680);
    /* a change with a flip under way: the head changes only when it is reported or given up, and the next ones are not taken for it */
    m = modes_find(&l, l.m[1].id); n = sets; i = (int)d.serial;
    lose_flips = 1; IS(nvc_display_flip(1), 0); lose_flips = 0;
    { const NvU64 t0 = mk_now_ns(); IS(nvc_display_set(&d, &l, m), 0); IS(mk_now_ns() - t0 >= 100000000ull, 1); IS(mk_now_ns() - t0 < 2000000000ull, 1); }
    IS(last_mhz, 144000); IS(sets, n + 1); IS(d.mode.refresh_mhz, 144000); IS(d.shown.mhz, 144000); IS(d.serial, i); IS(lit_w, 1280);
    IS(nvc_display_flip_pending(), 0); IS(nvc_display_flip(0), 0); IS(nvc_display_flip_pending(), 0);
    nap(2000); IS(sets, n + 1);                                         /* its own report lights nothing again */
    /* one the core refuses when asked: nothing is touched */
    no_mhz = 120000; IS(nvc_display_set(&d, &l, &l.m[2]), -1); IS(sets, n + 1); IS(d.shown.mhz, 144000); no_mhz = 0;
    /* one that fails when it is set: the last good one is back, and flips go on */
    fail_mhz = 120000; IS(nvc_display_set(&d, &l, &l.m[2]), -2); IS(last_mhz, 144000); IS(d.shown.mhz, 144000); IS(sets, n + 3); IS(nvc_display_seen(), 1);
    IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0); fail_mhz = 0;
    /* another size: the picture starts black in both surfaces, the old ones are gone, and flips go on */
    {
        const int big = l.m[1].id, small = l.m[4].id;
        NvU32 k, lit = 0;
        nap(9000); IS(live, 2); memset(hs->kmem_va, 0xff, mem_size); n = sets;
        IS(nvc_display_set(&d, &l, modes_find(&l, small)), 0); IS(sets, n + 1); nap(100); IS(live, 2); IS(last_sw, 800); IS(last_dw, 800); IS(last_dh, 600); IS(last_mhz, 72000);
        IS(d.mode.width, 800); IS(d.mode.height, 600); IS(d.mode.h_active, 800); IS(d.pitch, 3328); IS(d.shown.mhz, 72000);
        for (k = 0; k < 3328 * 600; k++) lit += ((unsigned char *)hs->kmem_va)[k] | ((unsigned char *)hs->kmem_va)[hs->surf2_off + k];
        IS(lit, 0); IS(((struct made *)hs->ksurf)->pitch, 3328); IS(((struct made *)hs->ksurf2)->off, hs->surf2_off);
        for (i = 0; i < 4; i++) { IS(nvc_display_flip(i & 1), 0); IS(nvc_display_flip_pending(), 0); }       /* the second one is shown from here on */
        IS(nvc_display_modes(&l, &d), 5); IS(l.m[0].id, small); IS(l.m[1].preferred, 1); IS(l.m[2].id, big); IS(l.m[2].pitch, 7680);
        /* a flip under way is waited for; the first of the new surfaces is the one shown, and stays so when only the rate changes */
        slow_flips = 1; i = flying_in_set; IS(nvc_display_flip(1), 0); IS(nvc_display_set(&d, &l, modes_find(&l, big)), 0); slow_flips = 0; IS(flying_in_set, i); nap(100);
        IS((void *)last_su == (void *)hs->ksurf, 1); IS(nvc_display_modes(&l, &d), 5);
        for (i = 0; i < (int)l.n && !(l.m[i].w == d.mode.width && l.m[i].h == d.mode.height && l.m[i].id != big); i++) { }
        IS(i < (int)l.n, 1); IS(nvc_display_set(&d, &l, &l.m[i]), 0); IS((void *)last_su == (void *)hs->ksurf, 1); nap(100);
        IS(nvc_display_modes(&l, &d), 5); IS(nvc_display_set(&d, &l, modes_find(&l, small)), 0); nap(100); IS(nvc_display_modes(&l, &d), 5); IS(l.m[0].id, small);
        /* refused, failed, late: the size, the surfaces and the picture of before; macOS would not draw it again */
        memset(hs->kmem_va, 0x5a, mem_size);
#define KEPT() do { NvU32 o = 0; for (k = 0; k < 3328 * 600; k++) o += ((unsigned char *)hs->kmem_va)[k] != 0x5a || ((unsigned char *)hs->kmem_va)[hs->surf2_off + k] != 0x5a; IS(o, 0); } while (0)
        no_mhz = 144000; n = sets; IS(nvc_display_set(&d, &l, &l.m[2]), -1); no_mhz = 0; IS(sets, n); nap(100); IS(live, 2); IS(nvc_display_flip_pending(), 0); IS(nvc_display_flip(1), 0);
        fail_mhz = 144000; IS(nvc_display_set(&d, &l, &l.m[2]), -2); fail_mhz = 0; IS(sets, n + 2); nap(100); KEPT(); IS(live, 2); IS(last_sw, 800); IS(last_mhz, 72000); IS(d.mode.width, 800);
        IS(nvc_display_flip(0), 0); IS(nvc_display_flip_pending(), 0);
        hang_mhz = 144000; hangs = 1; IS(nvc_display_set(&d, &l, &l.m[2]), -3); KEPT(); hangs = 0; nap(1000); KEPT(); IS(live, 2); IS(last_sw, 800); IS(last_mhz, 72000); IS(d.mode.width, 800); IS(hs->surf_w, 800);
        IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0);
        /* pulled and back: the size that was chosen */
        keep = 72000; nap(9000); n = lit_count; plugit(1, 0); nap(900); plugit(1, 1); IS(within(&lit_count, n + 1, 9500), 1); IS(last_sw, 800); IS(last_dw, 800); IS(lit_w, 800); IS(live, 2);
        nap(9000); d = shown; IS(nvc_display_modes(&l, &d), 5); IS(l.m[0].id, small);
        IS(nvc_display_set(&d, &l, modes_find(&l, big)), 0); nap(100); IS(live, 2); IS(last_sw, 1920); IS(last_mhz, 144000); IS(d.pitch, 7680); IS(hs->surf_w, 1920);
        IS(nvc_display_modes(&l, &d), 5); m = modes_find(&l, big); IS(nvc_display_flip(1), 0); nap(9000);
    }
    /* pulled and back: the rate that was chosen, and the numbers are the same */
    keep = 144000; n = lit_count; plugit(1, 0); nap(900);
    IS(nvc_display_set(&d, &l, &l.m[0]), -1);                           /* nobody there */
    plugit(1, 1); IS(within(&lit_count, n + 1, 9500), 1); IS(last_mhz, 144000);
    IS(nvc_display_set(&d, &l, &l.m[0]), -1);                           /* the list of before */
    { const int id = m->id; d = shown; IS(nvc_display_modes(&l, &d), 5); IS(l.m[0].id, id); IS(l.m[0].t.mhz, 144000); IS(l.m[1].id, 2); IS(l.m[1].preferred, 1); }
    /* it comes back but no longer takes that rate: the one near 60 Hz after the first try */
    n = lit_count; fail_mhz = 144000; plugit(1, 0); nap(900); plugit(1, 1); IS(within(&lit_count, n + 1, 19000), 1); IS(last_mhz, 60000); fail_mhz = 0;
    /* neither the new one nor the one before: dark, flips go on, and the watch lights it by itself */
    nap(9000); d = shown; IS(nvc_display_modes(&l, &d), 5); keep = 0; n = lit_count;
    fail_sets = 1; IS(nvc_display_set(&d, &l, &l.m[1]), -2); IS(nvc_display_seen(), 0); IS(nvc_display_flip(0), 0); fail_sets = 0;
    IS(within(&lit_count, n + 1, 9500), 1); IS(last_mhz, 60000); IS(nvc_display_seen(), 1);
    /* another monitor that its own size fails on twice: scaled, its rates with macOS's size, and its own sizes */
    n = lit_count; plugit(1, 0); nap(900); sock[1].w = 1280; sock[1].h = 1024; k = sets; fail_sets = 1; plugit(1, 1);
    for (i = 0; i < 3000 && sets - k < 2; i++) nap(10);
    fail_sets = 0; IS(sets, k + 2); IS(within(&lit_count, n + 1, 19000), 1);
    d = shown; IS(nvc_display_modes(&l, &d), 9); IS(l.m[0].w, 1920); IS(l.m[1].w, 1280); IS(l.m[1].preferred, 1); IS(l.m[8].w, 800); IS(l.m[0].t.h, 1280); IS(d.mode.h_active, 1920);
    m = modes_lit(&l, 1920, 1080, 144000); IS(m != NULL, 1);
    IS(nvc_display_set(&d, &l, m), 0); IS(last_sw, 1920); IS(last_dw, 1280); IS(last_mhz, 144000); IS(d.mode.width, 1920);
    /* a call that is slow is waited for, and so is the flip behind it */
    nap(9000); IS(nvc_display_modes(&l, &d), 9);
    m = modes_lit(&l, 1920, 1080, 120000); hang_mhz = m->t.mhz; hangs = 1; pthread_create(&t2, NULL, unhang, (void *)3000L);
    { const NvU64 t0 = mk_now_ns(); IS(nvc_display_set(&d, &l, m), 0); IS(mk_now_ns() - t0 >= 3000000000ull, 1); } pthread_join(t2, NULL); IS(d.shown.mhz, hang_mhz);
    /* one that hangs: the gate is free after 10 s, nobody else waits longer; when it comes back after all, the mode macOS counts on is set again */
    m = modes_lit(&l, 1920, 1080, 59945); hang_mhz = m->t.mhz; hangs = 1; n = sets; i = (int)d.shown.mhz;
    { const NvU64 t0 = mk_now_ns(); IS(nvc_display_set(&d, &l, m), -3); IS(mk_now_ns() - t0 >= 10000000000ull, 1); IS(mk_now_ns() - t0 < 11000000000ull, 1); }
    IS(d.shown.mhz, i); IS(sets, n + 1); nap(300);
    { static nvc_display d2; const NvU64 t0 = mk_now_ns(); IS(nvc_display_flip(1), -1); IS(nvc_display_look(&d2, 0, 0), 0); IS(nvc_display_set(&d, &l, &l.m[3]), -1); IS(mk_now_ns() - t0 < 500000000ull, 1); }
    hangs = 0; nap(1000); IS(sets, n + 2); IS(last_mhz, i); IS(nvc_display_free(), 1);
    IS(nvc_display_flip(1), 0); IS(nvc_display_flip_pending(), 0); IS(nvc_display_set(&d, &l, m), 0); IS(last_mhz, hang_mhz);
    {   static NvU16 g[3][NVC_COLOURS]; nap(9000);
        /* nobody there: the head runs on and takes it, and the monitor that comes gets it */
        n = lit_count; plugit(1, 0); nap(900); g[1][7] = 77; IS(nvc_display_colours(g[0]), 0); lut_on = 0;
        plugit(1, 1); IS(within(&lit_count, n + 1, 9500), 1); IS(lut_on, 1); IS(AT(7, 1), 77);
        n = lit_count; lut_no = 1; plugit(1, 0); nap(900); plugit(1, 1); IS(within(&lit_count, n + 1, 9500), 1); IS(lut_on, 0);   /* refused: lit all the same */
        IS(nvc_display_colours(g[0]), -1); IS(lut_on, 0); lut_no = 0; IS(nvc_display_colours(g[0]), 0); IS(lut_on, 1);
        IS(nvc_display_colours(NULL), 0); IS(lut_on, 0);
    }
    /* somebody asks for a look (Detect Displays): nothing new, nothing is lit; another monitor whose report was lost is found, and only by asking */
    nap(61000);                                                         /* the monitors just lit above make the watch wait longer each time, up to 8 s, until it was calm for a minute (PLUG_CALM) */
    k = asks; for (i = 0; asks == k && i < 1200; i++) nap(10);
    nap(300); n = sets; i = lit_count; k = asks; nvc_display_ask(); nap(2000); IS(asks > k, 1); IS(sets, n); IS(lit_count, i);
    sock[1].w = sock[1].w == 1280 ? 1920 : 1280; sock[1].h = sock[1].w == 1280 ? 720 : 1080; k = asks; nap(2000); IS(asks, k); IS(lit_count, i);
    nvc_display_ask(); IS(within(&lit_count, i + 1, 3000), 1);
    /* asked every 5 ms without an end: that can't hold the look off (the other monitor is found), and doesn't make it a look each time */
    nap(1500); n = sets; i = lit_count; k = asks; sock[1].w = sock[1].w == 1280 ? 1920 : 1280; sock[1].h = sock[1].w == 1280 ? 720 : 1080;
    { const NvU64 t0 = mk_now_ns(); while (mk_now_ns() - t0 < 7000000000ull) { nvc_display_ask(); usleep(5000); } }
    IS(lit_count, i + 1); IS(sets, n + 1); IS(asks - k >= 2 * SOCKETS, 1); IS(asks - k <= 4 * SOCKETS, 1); nap(1000);
    /* the driver goes with a report pending: the watch is out at once, and nothing is lit any more */
    nap(500); n = sets; plugit(1, 0); plugit(1, 1);
    leave = 1; nvc_display_leave();
    clock_gettime(CLOCK_MONOTONIC, &a); pthread_join(t, NULL); clock_gettime(CLOCK_MONOTONIC, &b);
    IS((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 300, 1);
    IS(nvc_display_look(&d, 0, 0), 0); IS(sets, n);
    { const NvU64 t0 = mk_now_ns(); nvc_display_wait(20000000); nvc_display_wait(20000000); IS(mk_now_ns() - t0 < 5000000000ull, 1); }
    nvc_display_stop(); IS(cb == NULL, 1);
    /* the PC sleeps while a call hangs: the display is given up, the card isn't stopped under the call and nothing is asked of it afterwards */
    /* a mode larger than the one it starts with: room for it from the start, or not offered when the card hasn't so much */
    sock[1].w = 1920; sock[1].h = 1080; sock[1].more[6] = 3; mem_max = 2 * 1920 * 1080 * 4 + 0x20000;
    IS(nvc_display_start(&d), 0); IS(d.mode.width, 1920); IS(nvc_display_modes(&l, &d), 4); IS(l.m[1].w, 1920); nvc_display_stop(); IS(live, 0); map_max = mem_max; mem_max = 0;
    IS(nvc_display_start(&d), 0); IS(nvc_display_modes(&l, &d), 4); IS(l.m[1].w, 1920); nvc_display_stop(); IS(live, 0); map_max = 0;
    IS(nvc_display_start(&d), 0); IS(d.mode.width, 1920); IS(nvc_display_modes(&l, &d), 5); IS(l.m[1].w, 2560); IS(nvc_display_set(&d, &l, &l.m[1]), 0); IS(last_sw, 2560); IS(d.pitch, 10240);
    {   /* the display stops and starts (sleep): the table is there from the first mode set; a chip without one, no memory: plain */
        static NvU16 g[3][NVC_COLOURS];
        g[2][9] = 99;
        IS(nvc_display_colours(g[0]), 0); IS(luts, 1); nvc_display_stop(); IS(live, 0); IS(luts, 0);
        IS(nvc_display_start(&d), 0); IS(lut_on, 1); IS(AT(9, 2), 99); nvc_display_stop(); IS(luts, 0);
        lut_len = 1024; IS(nvc_display_start(&d), 0); IS(lut_on, 0); IS(nvc_display_colours(g[0]), 1); IS(luts, 0); nvc_display_stop(); lut_len = 1025;
        lut_nomem = 1; IS(nvc_display_start(&d), 0); IS(lut_on, 0); IS(nvc_display_colours(g[0]), 1); nvc_display_stop(); lut_nomem = 0;
        IS(nvc_display_start(&d), 0); IS(lut_on, 1);
        IS(nvc_display_colours(NULL), 0); IS(lut_on, 0);
    }
    nvc_display_stop(); IS(live, 0);
    mock_tables();
    IS(nvc_display_start(&d), 0); IS(nvc_display_modes(&l, &d) > 1, 1);
    m = &l.m[1]; hang_mhz = m->t.mhz; hangs = 1; IS(nvc_display_set(&d, &l, m), -3); n = sets; i = freed;
    IS(nvc_display_free(), 0); nvc_display_stop(); IS(freed, i);
    hangs = 0; nap(1000); IS(sets, n); IS(nvc_display_flip(0), -1); IS(nvc_display_set(&d, &l, &l.m[0]), -1); IS(nvc_display_start(&d), -1); IS(sets, n);
    printf(bad ? "plugsim: %d FAILED\n" : "plugsim: ok (%d)\n", bad ? bad : sets);
    return bad != 0;
}
