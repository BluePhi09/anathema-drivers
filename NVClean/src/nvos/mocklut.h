/* mocklut.h: the mock card's colour tables and checksums (nvc_mock). Included by kms.c. The mock has no modesetting core, so these few calls stand in
 * for it and olut.h runs as on a card. They take a table from where the core takes it: the REQUEST's offset into the surface's memory. The offset
 * the surface was made with does not count for a table, and nobody complains about one (620.70.06, src/nvidia-modeset/src: nvkms-hw-flip.c 596-660,
 * nvkms-evo4.c 86-106 and 692, before RTX 50 nvkms-evo3.c 5075-5106). The checksums are none of the chip's: only equal pictures give equal ones. */
static struct mock_head {                               /* by the CARD's head, as the chip has them; which one a screen has: mock_head_of */
    NvU32 w, h, pitch, mhz;                             /* pitch 0: the head is off */
    const volatile NvU8 *pic, *pic2;                    /* the two pictures of the screen it shows */
    int second;                                         /* the second picture is the shown one */
    const NvU8 *table;                                  /* where the head reads its table; NULL: none */
    struct NvKmsKapiRequestedModeSetConfig req;
} mock_heads[NVC_HEADS];

struct mock_mem { NvU64 size; NvU8 *at; };
struct mock_surf { struct mock_mem *mem; };

static struct NvKmsKapiMemory *mock_mem_make(struct NvKmsKapiDevice *d, struct NvKmsKapiAllocateMemoryParams *p)
{
    struct mock_mem *m = mk_alloc(sizeof(*m));
    (void)d;
    if (!m) return NULL;
    m->size = p->size;
    if (!(m->at = mk_alloc((size_t)p->size))) { mk_free(m, sizeof(*m)); return NULL; }
    return (void *)m;
}

static void mock_mem_free(struct NvKmsKapiDevice *d, struct NvKmsKapiMemory *mem)
{
    struct mock_mem *m = (void *)mem;
    (void)d;
    mk_free(m->at, (size_t)m->size);
    mk_free(m, sizeof(*m));
}

static NvBool mock_map(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *mem, NvKmsKapiMappingType t, void **at)
{
    (void)d; (void)t;
    *at = ((const struct mock_mem *)(const void *)mem)->at;
    return NV_TRUE;
}

static void mock_unmap(const struct NvKmsKapiDevice *d, const struct NvKmsKapiMemory *mem, NvKmsKapiMappingType t, const void *at) { (void)d; (void)mem; (void)t; (void)at; }

static struct NvKmsKapiSurface *mock_surf_make(struct NvKmsKapiDevice *d, struct NvKmsKapiCreateSurfaceParams *p)
{
    struct mock_surf *s;
    (void)d;
    if (p->planes[0].offset & 1023 || !(s = mk_alloc(sizeof(*s)))) return NULL;
    s->mem = (void *)p->planes[0].memory;
    return (void *)s;
}

static void mock_surf_free(struct NvKmsKapiDevice *d, struct NvKmsKapiSurface *s) { (void)d; mk_free(s, sizeof(struct mock_surf)); }

static NvBool mock_apply(struct NvKmsKapiDevice *d, const struct NvKmsKapiRequestedModeSetConfig *q, struct NvKmsKapiModeSetReplyConfig *r, const NvBool commit)
{
    NvU32 h, go;
    (void)d;
    r->flipResult = NV_KMS_FLIP_RESULT_INVALID_PARAMS;
    if (!q->headsMask || q->headsMask >> NVC_HEADS) return NV_FALSE;
    for (go = 0; go <= (NvU32)!!commit; go++)           /* all heads the request names, or none of them */
        for (h = 0; h < NVC_HEADS; h++) {
            const struct NvKmsKapiHeadModeSetConfig *c = &q->headRequestedConfig[h].modeSetConfig;
            const struct mock_surf *s = (const void *)c->olut.lutSurface;
            if (!(q->headsMask >> h & 1)) continue;
            if (go) mock_heads[h].table = c->olut.enabled ? s->mem->at + c->olut.offset : NULL;
            else if (c->olut.enabled && (!s || c->olut.lutEntries > OLUT_ENTRIES || c->olut.offset + (OLUT_HEADER + OLUT_ENTRIES) * 8 > s->mem->size)) return NV_FALSE;
        }
    r->flipResult = NV_KMS_FLIP_RESULT_SUCCESS;
    return NV_TRUE;
}

/* one colour of 8 bits through the table, between two entries in proportion */
static NvU32 mock_colour(const NvU16 *table, NvU32 c, NvU32 v)
{
    const NvU32 pos = v * 1024 * 16 / 255, i = pos / 16, f = pos % 16, a = table[(OLUT_HEADER + i) * 4 + c];
    const NvU32 b = table[(OLUT_HEADER + (i < 1024 ? i + 1 : i)) * 4 + c];
    return (a * (16 - f) + b * f) / 16 >> 8;
}

static NvBool mock_crc(struct NvKmsKapiDevice *d, NvU32 head, struct NvKmsKapiCrcs *c)
{
    const struct mock_head *m = mock_heads + head;
    const NvU16 *t = (const void *)m->table;
    const volatile NvU8 *pic = m->second ? m->pic2 : m->pic;
    NvU32 x, y, in = 0x811c9dc5u, out = in;
    (void)d;
    if (head >= NVC_HEADS || !m->pitch) return NV_FALSE;
    for (y = 8; y < m->h; y += 16) {
        const volatile NvU32 *line = (const volatile NvU32 *)(pic + (NvU64)y * m->pitch);
        for (x = 4; x < m->w; x += 8) {
            const NvU32 p = line[x] & 0xffffff;
            in = olut_hash(in, p);
            out = olut_hash(out, t ? mock_colour(t, 0, p >> 16) << 16 | mock_colour(t, 1, p >> 8 & 255) << 8 | mock_colour(t, 2, p & 255) : p);
        }
    }
    c->compositorCrc32.value = in; c->rasterGeneratorCrc32.value = out; c->outputCrc32.value = olut_hash(olut_hash(out, m->w), m->mhz);
    c->compositorCrc32.supported = c->rasterGeneratorCrc32.supported = c->outputCrc32.supported = NV_TRUE;
    return NV_TRUE;
}

/* The last screen has the card's first head: whoever takes one number for the other shows it at once. */
static struct mock_head *mock_head_of(const struct head_state *hs) { return mock_heads + hs->flip_head; }

static struct NvKmsKapiRequestedModeSetConfig *mock_request(struct head_state *hs) { return mock_head_of(hs)->pitch ? &mock_head_of(hs)->req : NULL; }

/* Its monitor is gone; the table stays with olut.h. */
static void mock_head_off(struct head_state *hs) { struct mock_head *m = mock_head_of(hs); m->pitch = 0; m->table = NULL; m->second = 0; }

/* The mock's head shows the screen's w x h from now on; a mode set always says the table too. With plug_lock, or before anybody else is there. */
static void mock_head_on(struct head_state *hs, NvU32 w, NvU32 h, NvU32 pitch, NvU32 mhz)
{
    struct NvKmsKapiModeSetReplyConfig *r = mk_alloc(sizeof(*r));
    struct NvKmsKapiHeadModeSetConfig *c;
    struct mock_head *m;
    hs->flip_head = (NvU32)(heads_n - 1 - (hs - heads));
    m = mock_head_of(hs);
    c = &m->req.headRequestedConfig[hs->flip_head].modeSetConfig;
    kapi.allocateMemory = mock_mem_make; kapi.freeMemory = mock_mem_free; kapi.mapMemory = mock_map; kapi.unmapMemory = mock_unmap;
    kapi.createSurface = mock_surf_make; kapi.destroySurface = mock_surf_free; kapi.applyModeSetConfig = mock_apply; kapi.getCRC32 = mock_crc;
    olut_of(hs)->can = 1;
    m->w = w; m->h = h; m->pitch = pitch; m->mhz = mhz;
    m->pic = hs->mock_va; m->pic2 = m->pic + hs->mock_second;
    m->req.headsMask = 1u << hs->flip_head;
    c->mode.timings.refreshRate = mhz;
    olut_into(hs, c);
    if (r && mock_apply(kdev, &m->req, r, NV_TRUE)) olut_taken(hs, c);
    if (r) mk_free(r, sizeof(*r));
}
