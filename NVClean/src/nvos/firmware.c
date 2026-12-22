/*
 * firmware.c: NVIDIA's GSP firmware for the resource manager.
 *
 * Turing: a local build embeds gsp_tu10x.bin and ucodes_tu10x.bin from NVIDIA's 620.70.06 Linux package, xz-compressed
 * (mk.h: nvc_firmware[]). They are unpacked on first request. A build made to be distributed (NVC_NO_FIRMWARE=1)
 * carries no NVIDIA firmware at all: Turing's images are then read from the Data volume like Blackwell's.
 * Ampere, Ada and Blackwell use gsp_ga10x.bin and ucodes_ga10x.bin from the same package (nv-firmware.h). Those are
 * 74 MB, 50 MB with xz: more than the kext collection has room for (it must end below 0x6000000). Unless the build
 * embedded them, they are read from the Data volume, /private/var/db/nvclean/, by the start-up thread before
 * rm_init_adapter (the thread waits for the Data volume anyway, for the record). tools/fetch_firmware.sh fetches them.
 * Either way every image is checked against the size and SHA-256 pinned here for this exact release, and a wrong one
 * is refused before the GPU sees it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "xz.h"

/* ---- the release this driver was built against ------------------------------------------------------------- */
typedef struct {
    nv_firmware_type_t type;
    int ga10x;                  /* 0: the Turing images, 1: Ampere and later (NV_FIRMWARE_CHIP_FAMILY_GA10X and up) */
    const char *name;
    NvU64 size;
    const char *sha256;
} fw_pin;

static const fw_pin pins[] = {
    { NV_FIRMWARE_TYPE_GSP,    0, "gsp_tu10x.bin",    16692112, "92af243e48c22325568ce24ef2edf5fa257b9bacc10a18fd38342cddeaf83fd8" },
    { NV_FIRMWARE_TYPE_UCODES, 0, "ucodes_tu10x.bin", 12532480, "db482009e834e26e901bfdf1f3428d1ab54b59b645ea9b987d0f6f14f4567a4f" },
    { NV_FIRMWARE_TYPE_GSP,    1, "gsp_ga10x.bin",    18266264, "26a32926507e19e8c92911ed6a9b7981c9699c7a10bb78cc76b4f4abcbff84b6" },
    { NV_FIRMWARE_TYPE_UCODES, 1, "ucodes_ga10x.bin", 56128512, "b8f3d94d33cc284da4e0b758f069271818694b2ce8b50769d6a14b46df5d3cbf" },
};
#define FW_DIR "/private/var/db/nvclean/"
#define NPINS (sizeof(pins) / sizeof(pins[0]))

static struct { NvU8 *data; NvU64 size; int state; } loaded[NPINS];   /* state: 0 not tried, 1 ok, -1 refused */

/* ---- SHA-256 (FIPS 180-4) ------------------------------------------------------------------------------------ */
static const NvU32 K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,
    0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,
    0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,
    0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,
    0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
    0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(NvU32 h[8], const NvU8 *p)
{
    NvU32 w[64], a, b, c, d, e, f, g, hh, i;
    for (i = 0; i < 16; i++) w[i] = (NvU32)p[4*i] << 24 | (NvU32)p[4*i+1] << 16 | (NvU32)p[4*i+2] << 8 | p[4*i+3];
    for (i = 16; i < 64; i++) {
        NvU32 s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        NvU32 s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (i = 0; i < 64; i++) {
        NvU32 t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        NvU32 t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void sha256(const NvU8 *data, NvU64 len, NvU8 out[32])
{
    NvU32 h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    NvU8 tail[128] = { 0 };
    NvU64 i, full = len & ~63ULL, rest = len - full, bits = len * 8;
    unsigned n;
    for (i = 0; i < full; i += 64) sha256_block(h, data + i);
    mk_memcpy(tail, data + full, rest);
    tail[rest] = 0x80;
    n = rest < 56 ? 64 : 128;
    for (i = 0; i < 8; i++) tail[n - 1 - i] = (NvU8)(bits >> (8 * i));
    sha256_block(h, tail);
    if (n == 128) sha256_block(h, tail + 64);
    for (i = 0; i < 8; i++) { out[4*i] = h[i] >> 24; out[4*i+1] = h[i] >> 16; out[4*i+2] = h[i] >> 8; out[4*i+3] = h[i]; }
}

static void hex(const NvU8 *b, char *s) { static const char x[] = "0123456789abcdef"; int i; for (i = 0; i < 32; i++) { s[2*i] = x[b[i] >> 4]; s[2*i+1] = x[b[i] & 15]; } s[64] = 0; }

/* ---- XZ memory hooks --------------------------------------------------------------------------------------- */
void *nvc_xz_alloc(size_t size) { void *p = NULL; return os_alloc_mem(&p, size) == NV_OK ? p : NULL; }
void nvc_xz_free(void *p) { os_free_mem(p); }
void *nvc_xz_memcpy(void *d, const void *s, size_t n) { return mk_memcpy(d, s, n); }
void *nvc_xz_memmove(void *d, const void *s, size_t n) { return mk_memmove(d, s, n); }
void *nvc_xz_memset(void *d, int c, size_t n) { return mk_memset(d, c, n); }
int nvc_xz_memcmp(const void *a, const void *b, size_t n) { return mk_memcmp(a, b, n); }

/* ---- loading ----------------------------------------------------------------------------------------------- */
static const mk_blob *find_blob(const char *name)
{
    const mk_blob *b;
    for (b = nvc_firmware; b->name; b++) if (os_string_compare(b->name, name) == 0) return b;
    return NULL;
}

/* a refused image: the kernel log and the record's error list */
#define FW_ERR(...) do { mk_log(__VA_ARGS__); mk_trace_error(__VA_ARGS__); } while (0)

static int load(unsigned i)
{
    const fw_pin *p = &pins[i];
    const mk_blob *b = find_blob(p->name);
    struct xz_dec *dec;
    struct xz_buf buf;
    enum xz_ret r;
    NvU8 digest[32];
    char got[65];
    NvU64 t0 = mk_now_ns();

    mk_trace("firmware: unpacking %s", p->name);

    if (!b) { FW_ERR("firmware: %s is not in this build", p->name); return -1; }
    if (b->size != p->size) {
        FW_ERR("firmware: %s REFUSED: built-in image is %llu bytes, release 620.70.06 has %llu",
               p->name, (unsigned long long)b->size, (unsigned long long)p->size);
        return -1;
    }
    loaded[i].data = mk_alloc(p->size);
    if (!loaded[i].data) { FW_ERR("firmware: no memory for %s (%llu bytes)", p->name, (unsigned long long)p->size); return -1; }
    xz_crc32_init();
    dec = xz_dec_init(XZ_SINGLE, 0);
    if (!dec) { mk_free(loaded[i].data, p->size); loaded[i].data = NULL; return -1; }
    buf.in = b->xz; buf.in_pos = 0; buf.in_size = b->xz_size;
    buf.out = loaded[i].data; buf.out_pos = 0; buf.out_size = p->size;
    r = xz_dec_run(dec, &buf);
    xz_dec_end(dec);
    if (r != XZ_STREAM_END || buf.out_pos != p->size) {
        FW_ERR("firmware: %s REFUSED: unpacking failed (xz %d, %llu of %llu bytes)", p->name, (int)r,
               (unsigned long long)buf.out_pos, (unsigned long long)p->size);
        goto refuse;
    }
    sha256(loaded[i].data, p->size, digest);
    hex(digest, got);
    if (os_string_compare(got, p->sha256) != 0) {
        FW_ERR("firmware: %s REFUSED: SHA-256 %s, release 620.70.06 has %s", p->name, got, p->sha256);
        goto refuse;
    }
    loaded[i].size = p->size;
    mk_trace("firmware: %s ok (%llu ms)", p->name, (unsigned long long)((mk_now_ns() - t0) / 1000000));
    mk_log("firmware: %s ok (%llu bytes, SHA-256 matches 620.70.06, %llu ms)", p->name,
           (unsigned long long)p->size, (unsigned long long)((mk_now_ns() - t0) / 1000000));
    return 1;
refuse:
    mk_free(loaded[i].data, p->size);
    loaded[i].data = NULL;
    return -1;
}

static int uses_ga10x(nv_firmware_chip_family_t family)
{
    return family != NV_FIRMWARE_CHIP_FAMILY_TU10X && family != NV_FIRMWARE_CHIP_FAMILY_TU11X;
}

/* An image that is not embedded, read from FW_DIR and checked as an embedded one. */
static int load_file(unsigned i)
{
    const fw_pin *p = &pins[i];
    char path[96];
    NvU8 digest[32];
    char got[65];
    uint8_t *data = NULL;
    uint64_t size = 0;
    NvU64 t0 = mk_now_ns();

    mk_memcpy(path, FW_DIR, sizeof(FW_DIR) - 1);
    mk_memcpy(path + sizeof(FW_DIR) - 1, p->name, os_string_length(p->name) + 1);
    mk_trace("firmware: reading %s", path);
    if (!mk_file_read(path, p->size, &data, &size)) {
        FW_ERR("firmware: %s not found or not readable: copy it from NVIDIA's 620.70.06 package "
               "(tools/fetch_firmware.sh) to %s", p->name, FW_DIR);
        return -1;
    }
    if (size != p->size) {
        FW_ERR("firmware: %s REFUSED: the file is %llu bytes, release 620.70.06 has %llu", path,
               (unsigned long long)size, (unsigned long long)p->size);
        mk_free(data, size);
        return -1;
    }
    sha256(data, p->size, digest);
    hex(digest, got);
    if (os_string_compare(got, p->sha256) != 0) {
        FW_ERR("firmware: %s REFUSED: SHA-256 %s, release 620.70.06 has %s", path, got, p->sha256);
        mk_free(data, size);
        return -1;
    }
    loaded[i].data = data;
    loaded[i].size = p->size;
    mk_log("firmware: %s ok (%llu bytes from the Data volume, SHA-256 matches 620.70.06, %llu ms)", p->name,
           (unsigned long long)p->size, (unsigned long long)((mk_now_ns() - t0) / 1000000));
    return 1;
}

/* From the start-up thread, before rm_init_adapter: RM asks for the images under its own locks and deep in its stack,
 * where a file read must not happen. Embedded images are left for nvc_fw_get as before. 1 if every image of the
 * family is there. */
int nvc_fw_needs_files(int family)
{
    unsigned i;
    int ga = family != NVC_FAMILY_TURING;
    for (i = 0; i < NPINS; i++)
        if (pins[i].ga10x == ga && !find_blob(pins[i].name)) return 1;
    return 0;
}

int nvc_fw_preload(int family)
{
    unsigned i;
    int ok = 1, ga = family != NVC_FAMILY_TURING;
    for (i = 0; i < NPINS; i++) {
        if (pins[i].ga10x != ga || find_blob(pins[i].name)) continue;
        if (loaded[i].state == 0) loaded[i].state = load_file(i);
        if (loaded[i].state != 1) ok = 0;
    }
    return ok;
}

int nvc_fw_get(nv_firmware_type_t type, nv_firmware_chip_family_t family, const void **data, NvU32 *size)
{
    unsigned i;
    int ga = uses_ga10x(family);
    for (i = 0; i < NPINS; i++) {
        if (pins[i].type != type || pins[i].ga10x != ga) continue;
        if (loaded[i].state == 0) loaded[i].state = load(i);
        if (loaded[i].state != 1) return 0;
        *data = loaded[i].data;
        *size = (NvU32)loaded[i].size;
        return 1;
    }
    if (type != NV_FIRMWARE_TYPE_GSP_LOG) FW_ERR("firmware: type %d is not built in", (int)type);
    return 0;
}

/* only once the GPU no longer needs them (driver stop): RM keeps pointers into the images */
void nvc_fw_release_all(void)
{
    unsigned i;
    for (i = 0; i < NPINS; i++) {
        if (loaded[i].data) mk_free(loaded[i].data, pins[i].size);
        loaded[i].data = NULL; loaded[i].size = 0; loaded[i].state = 0;
    }
}
