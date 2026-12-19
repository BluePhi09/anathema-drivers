/*
 * accelcheck.c: src/nvos/accel.c on the build machine (build.sh), over a small model of RM's object and CPU mapping
 * rules. The mock card cannot show these paths: it runs none of RM.
 *
 * The model keeps the rule that broke the first run on a card: NV04_MAP_MEMORY follows the privilege its client was
 * made with. On a user client video memory "maps" to a bus address with status 0 and system memory fails. It also
 * checks that only kernel clients duplicate across clients, that memory is not freed under a mapping, and that nothing
 * is left over after each failure and after close.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../src/nvos/accel.c"

int printf(const char *, ...);
void *calloc(__SIZE_TYPE__, __SIZE_TYPE__);
void free(void *);

#define BAR1 0x80000000ull
#define BUS_AT(i) (BAR1 + 0x1000000ull * (i))
#define N 128
static struct obj { NvHandle client, h, parent; NvU32 cls; int mem, maps; } objs[N];
static struct mem { int refs, vram; NvU64 size; void *va; } mems[N];
static struct { NvHandle h; int kernel; } clients[N];
static int fails, nclient, channelPriv = -1;
static NvU32 failDup, failMap, misplace;
static nvc_dev dev;
nvc_dev *nvc_the_dev = &dev;
static nvc_regs regs;
const nvc_regs *nvc_r = &regs;
static NvU32 doorbellReg;
#define CHECK(c) do { if (!(c)) { printf("accelcheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

static int kernelClient(NvHandle h) { for (int i = 0; i < nclient; i++) if (clients[i].h == h) return clients[i].kernel; return -1; }
static struct obj *find(NvHandle c, NvHandle h)
{
    for (int i = 0; i < N; i++) if (objs[i].h && objs[i].client == c && objs[i].h == h) return &objs[i];
    return NULL;
}
/* objects of a class, 0: all (NV01_ROOT is 0 too) */
static int count(NvU32 cls) { int n = 0; for (int i = 0; i < N; i++) n += objs[i].h && (!cls || objs[i].cls == cls); return n; }
static int mapped(void) { int n = 0; for (int i = 0; i < N; i++) n += objs[i].h ? objs[i].maps : 0; return n; }
static int memories(void) { int n = 0; for (int i = 0; i < N; i++) n += mems[i].refs > 0; return n; }
static struct obj *add(NvHandle c, NvHandle h, NvHandle parent, NvU32 cls, int mem)
{
    for (int i = 0; i < N; i++) if (!objs[i].h) {
        objs[i] = (struct obj){ c, h, parent, cls, mem, 0 };
        return &objs[i];
    }
    CHECK(!"model full");
    return NULL;
}
static void drop(struct obj *o)
{
    NvHandle c = o->client, h = o->h;
    if (o->mem && --mems[o->mem].refs == 0) { free(mems[o->mem].va); mems[o->mem].va = NULL; }
    o->h = 0;
    for (int i = 0; i < N; i++) if (objs[i].h && objs[i].client == c && objs[i].parent == h && objs[i].h != h) drop(&objs[i]);
}
static void rm(nvidia_kernel_rmapi_ops_t *o, int kernel)
{
    switch (o->op) {
    case NV04_ALLOC: {
        NvHandle c = o->params.alloc.hRoot;
        NvU32 cls = o->params.alloc.hClass;
        void *p = NvP64_VALUE(o->params.alloc.pAllocParms);
        int m = 0;
        if (cls == NV01_ROOT) {
            c = 0xc1d00000u + (NvU32)nclient;
            clients[nclient].h = c; clients[nclient++].kernel = kernel;
            add(c, c, 0, cls, 0);
            *(NvHandle *)p = c;
            break;
        }
        CHECK(find(c, o->params.alloc.hObjectParent));
        CHECK(!find(c, o->params.alloc.hObjectNew));
        if (cls == NV01_MEMORY_LOCAL_USER || cls == NV01_MEMORY_SYSTEM)
            for (m = 1; m < N; m++) if (!mems[m].refs) {
                mems[m].refs = 1; mems[m].vram = cls == NV01_MEMORY_LOCAL_USER;
                mems[m].size = ((NV_MEMORY_ALLOCATION_PARAMS *)p)->size;
                mems[m].va = calloc(1, mems[m].size);
                break;
            }
        if (cls == regs.chan_class) channelPriv = kernelClient(c);
        add(c, o->params.alloc.hObjectNew, o->params.alloc.hObjectParent, cls, m);
        break; }
    case NV01_FREE: {
        struct obj *x = find(o->params.free.hRoot, o->params.free.hObjectOld);
        CHECK(x);
        if (x) { if (x->cls != NV01_ROOT) CHECK(!x->maps); drop(x); }
        break; }
    case NV04_DUP_OBJECT: {
        struct obj *x = find(o->params.dupObject.hClientSrc, o->params.dupObject.hObjectSrc);
        CHECK(x && x->mem && kernel && kernelClient(o->params.dupObject.hClient) == 1);
        CHECK(find(o->params.dupObject.hClient, o->params.dupObject.hParent));
        if ((o->params.dupObject.status = failDup) || !x) break;
        mems[x->mem].refs++;
        add(o->params.dupObject.hClient, o->params.dupObject.hObject, o->params.dupObject.hParent, x->cls, x->mem);
        break; }
    case NV04_MAP_MEMORY: {
        struct obj *x = find(o->params.mapMemory.hClient, o->params.mapMemory.hMemory);
        CHECK(x && x->mem && find(o->params.mapMemory.hClient, o->params.mapMemory.hDevice));
        if ((o->params.mapMemory.status = failMap) || !x) break;
        if (kernelClient(o->params.mapMemory.hClient) != 1) {
            /* RM without a Linux file: osMapPciMemoryAreaUser's bus address, or nv_alloc_user_mapping's refusal */
            if (mems[x->mem].vram) o->params.mapMemory.pLinearAddress = (NvP64)BUS_AT(x->mem);
            else o->params.mapMemory.status = NV_ERR_NOT_SUPPORTED;
            break;
        }
        CHECK(o->params.mapMemory.length <= mems[x->mem].size);
        x->maps++;
        o->params.mapMemory.pLinearAddress = NV_PTR_TO_NvP64(mems[x->mem].va);
        break; }
    case NV04_UNMAP_MEMORY: {
        struct obj *x = find(o->params.unmapMemory.hClient, o->params.unmapMemory.hMemory);
        CHECK(x && x->mem && x->maps == 1 && NvP64_VALUE(o->params.unmapMemory.pLinearAddress) == mems[x->mem].va);
        CHECK(find(o->params.unmapMemory.hClient, o->params.unmapMemory.hDevice));
        if (x) x->maps--;
        break; }
    default: break;         /* controls and GPU mappings succeed */
    }
}
void NV_API_CALL rm_kernel_rmapi_op(nvidia_stack_t *sp, void *ops) { rm(ops, 1); }
void NV_API_CALL nvc_rm_user_op(void *ops) { rm(ops, 0); }

/* stand-ins for the kext */
int nvc_mock(void) { return 0; }
int nvc_bar1_taken(void) { return 0; }
void *mk_alloc(size_t n) { return calloc(1, n); }
void mk_free(void *p, size_t n) { free(p); }
void *mk_memset(void *d, int c, size_t n) { return __builtin_memset(d, c, n); }
void *mk_memcpy(void *d, const void *s, size_t n) { return __builtin_memcpy(d, s, n); }
void mk_log(const char *fmt, ...) {}
void mk_trace_error(const char *fmt, ...) {}
uint64_t mk_now_ns(void) { return 0; }
void mk_delay_us(uint64_t us) {}
NvU32 NV_API_CALL os_string_length(const char *s) { return (NvU32)__builtin_strlen(s); }
void mk_unmap(void *va) {}
void *mk_map_phys(uint64_t phys, uint64_t size, int cache) { return &doorbellReg; }
uint64_t mk_mapped_phys(const void *va)
{
    for (int i = 1; i < N; i++) if (mems[i].refs && mems[i].va == va) return misplace ? 0x1000 : BUS_AT(i);
    return 0;
}

int main(void)
{
    static const uint32_t cls[1] = { 0xce97 }, sub[1] = { 0 };
    nvc_accel_conn *c = NULL;
    nvc_accel_bo *b = NULL;
    nvc_accel_chan *ch = NULL;
    uint64_t phys = 0, size = 0;
    int idle;
    dev.started = 1;
    dev.desc.bar[1].phys = BAR1; dev.desc.bar[1].size = 0x10000000;
    regs.chan_class = 0xca6f;
    CHECK(nvc_accel_open(&c) == AGPU_OK && c);
    if (!c) return 1;
    CHECK(nvc_accel_vm_init(c, 1ull << 39, 1ull << 39) == AGPU_OK);
    idle = count(0);

    /* a video memory buffer: mapped once, inside BAR1, and gone with the buffer */
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, 1, &b) == AGPU_OK);
    CHECK(nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_OK && size == 1 << 20);
    CHECK(phys >= BAR1 && phys + size <= BAR1 + 0x10000000 && mapped() == 1);
    CHECK(nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_OK && mapped() == 1);
    nvc_accel_bo_free(c, b);
    CHECK(!mapped() && !memories() && count(0) == idle);

    /* refusals reach the caller and leave nothing behind */
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, 1, &b) == AGPU_OK);
    failDup = NV_ERR_INVALID_ARGUMENT;
    CHECK(nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_EINVAL && !mapped() && memories() == 1);
    failDup = 0; failMap = NV_ERR_INSUFFICIENT_RESOURCES;
    CHECK(nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_ENOSPC && !mapped() && count(0) == idle + 1);
    failMap = 0; misplace = 1;
    CHECK(nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_EIO && !mapped() && count(0) == idle + 1);
    misplace = 0;
    CHECK(nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_OK);
    nvc_accel_bo_free(c, b);
    CHECK(!mapped() && !memories() && count(0) == idle);

    /* a channel: its block and error notifier mapped for the kernel, itself still a user's (not privileged) */
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, &ch) == AGPU_OK && ch);
    CHECK(channelPriv == 0 && mapped() == 2);
    if (ch) {
        CHECK(!nvc_accel_chan_error(ch));
        *(volatile NvU16 *)(ch->err + 14) = 0xffff;
        CHECK(nvc_accel_chan_error(ch));
        nvc_accel_chan_free(c, ch);
    }
    CHECK(!mapped());
    failMap = NV_ERR_NO_MEMORY;
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, &ch) != AGPU_OK && !ch && !mapped());
    failMap = 0;

    /* close with a buffer still mapped: everything goes but the completion event's client (device, subdevice, event) */
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, 1, &b) == AGPU_OK && nvc_accel_bo_bar1(c, b, &phys, &size) == AGPU_OK);
    nvc_accel_close(c);
    CHECK(!mapped() && !memories() && count(0) == 4 && count(NV01_EVENT_KERNEL_CALLBACK_EX) == 1);
    if (fails) return 1;
    printf("accelcheck: ok\n");
    return 0;
}
