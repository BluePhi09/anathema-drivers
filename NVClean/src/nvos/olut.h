/* olut.h: the head's output table (OLUT), for the colour tables macOS hands a framebuffer. Included by kms.c.
 *
 * From NVIDIA's open modules 620.70.06 (MIT): a pitch surface of R16G16B16A16, one line, a header of four entries (zero: no segments) and
 * 1025 entries of 16 bits a colour, red first, the last one said twice (kernel-open/nvidia-drm/nvidia-drm-crtc.c 541-570, 970-1100;
 * src/nvidia-modeset/src/nvkms-evo.c 8480-8486; what a flip checks: nvkms-hw-flip.c 596-660). A flip that changes only the table sends no
 * report (kapi/src/nvkms-kapi.c 3706-3731), so nothing waits for one.
 *
 * The table is kept here and goes into every mode set, so a new mode, another monitor and a wake bring it back by themselves. The one that
 * is shown is never written: each new one takes the next of four places. The card takes one request per frame and lines the others up, so a
 * place is free again only when the request that replaced it has had its frame: a burst of tables waits here for that, one frame for each.
 * All of it only with plug_lock, or before anybody else is there. */
#define OLUT_ENTRIES 1025
#define OLUT_HEADER 4
#define OLUT_PITCH (((OLUT_HEADER + OLUT_ENTRIES) * 8 + 255) & ~255)
#define OLUT_PLACES 4
#define OLUT_STEP ((OLUT_PITCH + 4095) & ~4095)          /* the chip takes a table on any 256 bytes (nvkms-evo3.c 5088) */

static struct olut {                                    /* one for each screen (heads[]) */
    struct NvKmsKapiMemory *mem;
    void *va;
    struct NvKmsKapiSurface *surf;                      /* over all places */
    int at;                                             /* the place written last */
    int shown;                                          /* the place of the last table the head took, one more than it; 0: none */
    NvU64 until[OLUT_PLACES];                           /* a replaced one may be on the screen until then */
    NvU64 latched;                                      /* when the last request has had its frame */
    int can;                                            /* the chip has such a table */
    int fresh;                                          /* the kept one is in no place yet */
    int on;                                             /* there is one to show; else the plain picture */
    NvU32 name[OLUT_PLACES];                            /* a checksum of the table in each place, for the log */
    NvU16 kept[3][NVC_COLOURS];
} oluts[NVC_HEADS];
static struct olut *olut_of(const struct head_state *hs) { return oluts + (hs - heads); }

/* the request that says what the screen's head is to show; NULL: no display, or none lit */
static struct NvKmsKapiRequestedModeSetConfig *olut_request(struct head_state *hs);

static NvU32 olut_hash(NvU32 h, NvU32 v) { h = (h ^ v) * 0x01000193u; return h ^ h >> 15; }

static NvU32 olut_name(const struct olut *o)
{
    const NvU16 *p = o->kept[0];
    NvU32 i, h = 0x811c9dc5u;
    for (i = 0; i < 3 * NVC_COLOURS; i++) h = olut_hash(h, p[i]);
    return h;
}

static void olut_caps(const struct NvKmsKapiDeviceResourcesInfo *res)
{
    const struct NvKmsLUTCaps *c = &res->lutCaps.olut;
    const int can = c->supported && c->entryFormat == NVKMS_LUT_FORMAT_UNORM16 && c->lutEntries >= OLUT_ENTRIES;
    int i;
    for (i = 0; i < NVC_HEADS; i++) oluts[i].can = can;
    DLOG("display: colour table: %s (%u entries, format %u)", can ? "in the chip" : "none this driver can fill", c->lutEntries, (NvU32)c->entryFormat);
}

static void olut_free(struct head_state *hs)
{
    struct olut *o = olut_of(hs);
    if (o->surf) kapi.destroySurface(kdev, o->surf);
    o->surf = NULL;
    if (o->mem) {
        if (o->va) kapi.unmapMemory(kdev, o->mem, NVKMS_KAPI_MAPPING_TYPE_KERNEL, o->va);
        kapi.freeMemory(kdev, o->mem);
    }
    o->mem = NULL;
    o->va = NULL;
    o->fresh = 1;
    o->shown = 0;
    o->latched = 0;
    mk_memset(o->until, 0, sizeof(o->until));
}

/* The head has taken a request that says c about the table. */
static void olut_taken(struct head_state *hs, const struct NvKmsKapiHeadModeSetConfig *c)
{
    struct olut *o = olut_of(hs);
    const NvU32 mhz = c->mode.timings.refreshRate;
    const NvU64 now = mk_now_ns(), frame = 1000000000000ULL / (mhz >= 10000 ? mhz : 10000);
    const int shown = c->olut.enabled ? o->at + 1 : 0;
    o->latched = (o->latched > now ? o->latched : now) + frame;
    if (o->shown && o->shown != shown) o->until[o->shown - 1] = o->latched;
    o->shown = shown;
}

static int olut_room(struct head_state *hs)
{
    struct olut *o = olut_of(hs);
    struct NvKmsKapiAllocateMemoryParams mp;
    struct NvKmsKapiCreateSurfaceParams sp;
    NvU8 compressible = 0;
    if (o->va) return 1;
    mk_memset(&mp, 0, sizeof(mp));
    mp.layout = NvKmsSurfaceMemoryLayoutPitch;
    mp.type = NVKMS_KAPI_ALLOCATION_TYPE_SCANOUT;
    mp.size = (OLUT_PLACES * OLUT_STEP + 0xffff) & ~0xffffULL;
    mp.useVideoMemory = NV_TRUE;
    mp.noDisplayCaching = NV_TRUE;
    mp.compressible = &compressible;
    o->mem = kapi.allocateMemory(kdev, &mp);
    if (!o->mem || !kapi.mapMemory(kdev, o->mem, NVKMS_KAPI_MAPPING_TYPE_KERNEL, &o->va) || !o->va) { o->va = NULL; goto no; }
    mk_memset(&sp, 0, sizeof(sp));
    sp.planes[0].memory = o->mem;
    sp.planes[0].pitch = OLUT_PITCH;
    sp.width = OLUT_HEADER + OLUT_ENTRIES;
    sp.height = 1;
    sp.format = NvKmsSurfaceMemoryFormatR16G16B16A16;
    if ((o->surf = kapi.createSurface(kdev, &sp))) return 1;
no:
    DLOG("display: colour table: no memory or no surface for it, the picture stays plain");
    olut_free(hs);
    o->can = 0;                                       /* until the next start of the display: not once per table */
    return 0;
}

/* Says in a request what the head's table is; also when there is none. */
static void olut_into(struct head_state *hs, struct NvKmsKapiHeadModeSetConfig *c)
{
    struct olut *o = olut_of(hs);
    mk_memset(&c->olut, 0, sizeof(c->olut));
    if (!o->on || !o->can || !olut_room(hs)) return;
    if (o->fresh) {
        int next = (o->at + 1) % OLUT_PLACES;
        volatile NvU16 *p;
        NvU32 i;
        if (next + 1 == o->shown) next = (next + 1) % OLUT_PLACES;    /* those after it were refused */
        for (i = 0; i < 400 && mk_now_ns() < o->until[next]; i++) mk_sleep_ms(1);     /* three frames at most */
        p = (volatile NvU16 *)((NvU8 *)o->va + next * OLUT_STEP);
        for (i = 0; i < OLUT_HEADER * 4; i++) *p++ = 0;
        for (i = 0; i < OLUT_ENTRIES; i++, p += 4) {
            const NvU32 k = i < NVC_COLOURS ? i : NVC_COLOURS - 1;
            p[0] = o->kept[0][k]; p[1] = o->kept[1][k]; p[2] = o->kept[2][k]; p[3] = 0;
        }
        __asm__ volatile("sfence" ::: "memory");
        o->name[next] = olut_name(o);
        o->at = next;
        o->fresh = 0;
    }
    c->olut.enabled = NV_TRUE;
    c->olut.lutSurface = o->surf;
    c->olut.offset = (NvU32)o->at * OLUT_STEP;          /* for a table only the request's offset counts, never the surface's own (nvkms-hw-flip.c 618, nvkms-evo4.c 692 and 101) */
    c->olut.lutEntries = OLUT_ENTRIES;
}

/* The table from now on: three times NVC_COLOURS values of 16 bits, red first; NULL: the plain picture. 0: the request was taken, 1: kept for the
 * next mode set (no head is on, or the chip has no table), -1: the card did not take it. */
int nvc_head_colours(int head, const uint16_t *rgb)
{
    struct head_state *hs = heads + head;
    struct olut *o = olut_of(hs);
    struct NvKmsKapiModeSetReplyConfig *reply;
    struct NvKmsKapiHeadRequestedConfig *h;
    struct NvKmsKapiRequestedModeSetConfig *q;
    int rc = 1;
    if (!(reply = mk_alloc(sizeof(*reply)))) return -1;
    mk_memset(reply, 0, sizeof(*reply));
    if (!plug_take()) { mk_free(reply, sizeof(*reply)); return -1; }
    if (rgb) mk_memcpy(o->kept, rgb, sizeof(o->kept));
    o->fresh = 1;
    o->on = rgb != NULL;
    if (hs->dark || !o->can || !(q = olut_request(hs))) goto out;
    h = &q->headRequestedConfig[hs->flip_head];
    olut_into(hs, &h->modeSetConfig);
    h->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].flags.surfaceChanged = NV_FALSE;
    h->flags.olutChanged = NV_TRUE;
    rc = kapi.applyModeSetConfig(kdev, q, reply, NV_TRUE) && reply->flipResult == NV_KMS_FLIP_RESULT_SUCCESS ? 0 : -1;
    if (!rc) olut_taken(hs, &h->modeSetConfig);
    h->flags.olutChanged = NV_FALSE;
    h->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].flags.surfaceChanged = NV_TRUE;
out:
    plug_give();
    mk_free(reply, sizeof(*reply));
    return rc;
}

static void olut_shown(const struct olut *o, uint32_t is[2])
{
    is[0] = (uint32_t)o->shown;
    is[1] = o->shown ? o->name[o->shown - 1] : 0;
}

/* The table of the last request the card took for this screen: its place, 1 to 4, and its checksum; 0: none, the plain picture. That the light on
 * the monitor follows it only the head's own checksums can say (below). */
void nvc_head_table(int head, uint32_t is[2])
{
    is[0] = is[1] = 0;
    if (!plug_take()) return;
    olut_shown(olut_of(heads + head), is);
    plug_give();
}

/* For tests (nvc_crc=1): what the head really sends, as the chip's own checksums over one whole frame: after the compositor, after the raster
 * generator, at the output (kapi/src/nvkms-kapi.c 3978-4005, nvkms-evo.c 9187-9310). The chip has no way to hand the picture itself back. Takes one
 * or two frames. The bits of what the chip has; 0: no answer. is: the table all of it was sent with, as nvc_head_table; is[2] 0: another one was
 * on its way, so nobody can say which. */
int nvc_head_crc(int head, uint32_t v[3], uint32_t is[3])
{
    struct head_state *hs = heads + head;
    struct NvKmsKapiCrcs c;
    int rc = 0;
    mk_memset(&c, 0, sizeof(c));
    if (!plug_take()) return 0;
    olut_shown(olut_of(hs), is);
    is[2] = mk_now_ns() >= olut_of(hs)->latched;
    if (!hs->dark && olut_request(hs) && kapi.getCRC32(kdev, hs->flip_head, &c)) {
        v[0] = c.compositorCrc32.value; v[1] = c.rasterGeneratorCrc32.value; v[2] = c.outputCrc32.value;
        rc = !!c.compositorCrc32.supported | !!c.rasterGeneratorCrc32.supported << 1 | !!c.outputCrc32.supported << 2;
    }
    plug_give();
    return rc;
}
