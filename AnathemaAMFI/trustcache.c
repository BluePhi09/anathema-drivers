/* AnathemaAMFI's build-time trust cache (see trustcache.h). No libc and no kernel calls: the kext and the host test
 * build this same file. */
#include "trustcache.h"

/* ------------------------------------------------------------------------------------------------ SHA-256 (FIPS 180-4) */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t h[8], const uint8_t *b) {
    uint32_t w[64], v[8];
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (i = 0; i < 8; i++) v[i] = h[i];
    for (i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K256[i] + w[i];
        uint32_t t2 = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1;
        v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) h[i] += v[i];
}

void anx_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t tail[128];
    size_t full = len / 64 * 64, rem = len - full, n, i;
    uint64_t bits = (uint64_t)len * 8;
    for (i = 0; i < full; i += 64) sha256_block(h, data + i);
    for (i = 0; i < rem; i++) tail[i] = data[full + i];
    tail[rem] = 0x80;
    n = rem < 56 ? 64 : 128;
    for (i = rem + 1; i < n - 8; i++) tail[i] = 0;
    for (i = 0; i < 8; i++) tail[n - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha256_block(h, tail);
    if (n == 128) sha256_block(h, tail + 64);
    for (i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(h[i] >> 8);
        out[4 * i + 3] = (uint8_t)h[i];
    }
}

/* ------------------------------------------------------------------------------------------------ the table */

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t rd_le64(const uint8_t *p) { return (uint64_t)rd_le32(p) | (uint64_t)rd_le32(p + 4) << 32; }

static int cmp20(const uint8_t *a, const uint8_t *b) {
    int i;
    for (i = 0; i < ANX_TC_CDHASH; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

const char *anx_tc_reason(int s) {
    switch (s) {
    case ANX_TC_OK: return "ok";
    case ANX_TC_ABSENT: return "none built in";
    case ANX_TC_SHORT: return "too short";
    case ANX_TC_MAGIC: return "bad magic";
    case ANX_TC_VERSION: return "unknown version";
    case ANX_TC_RESERVED: return "reserved field not 0";
    case ANX_TC_TOO_MANY: return "too many entries";
    case ANX_TC_SIZE: return "size does not match the entry count";
    case ANX_TC_CHECKSUM: return "checksum does not match";
    case ANX_TC_ORDER: return "entries not sorted or duplicated";
    case ANX_TC_SLOT: return "its size does not fit the room for it";
    }
    return "?";
}

static int fail(struct anx_tc *t, int s) {
    t->entries = 0;
    t->count = 0;
    t->status = s;
    return s;
}

int anx_tc_load(struct anx_tc *t, const uint8_t *b, size_t len) {
    uint8_t sum[32];
    uint32_t n, i;
    int k, diff = 0;
    for (k = 0; k < 16; k++) t->uuid[k] = 0;
    if (!b || len == 0) return fail(t, ANX_TC_ABSENT);
    if (len < ANX_TC_HEADER + ANX_TC_TRAILER) return fail(t, ANX_TC_SHORT);
    if (b[0] != 'A' || b[1] != 'N' || b[2] != 'T' || b[3] != 'C') return fail(t, ANX_TC_MAGIC);
    if (rd_le32(b + 4) != 1) return fail(t, ANX_TC_VERSION);
    if (rd_le32(b + 28) != 0) return fail(t, ANX_TC_RESERVED);
    n = rd_le32(b + 24);
    if (n > ANX_TC_MAX_ENTRIES) return fail(t, ANX_TC_TOO_MANY);
    if (len != ANX_TC_HEADER + (size_t)n * ANX_TC_ENTRY + ANX_TC_TRAILER) return fail(t, ANX_TC_SIZE);
    anx_sha256(b, len - ANX_TC_TRAILER, sum);
    for (k = 0; k < 32; k++) diff |= sum[k] ^ b[len - ANX_TC_TRAILER + k];
    if (diff) return fail(t, ANX_TC_CHECKSUM);
    for (i = 1; i < n; i++)
        if (cmp20(b + ANX_TC_HEADER + (size_t)(i - 1) * ANX_TC_ENTRY, b + ANX_TC_HEADER + (size_t)i * ANX_TC_ENTRY) >= 0)
            return fail(t, ANX_TC_ORDER);
    for (k = 0; k < 16; k++) t->uuid[k] = b[8 + k];
    t->entries = b + ANX_TC_HEADER;
    t->count = n;
    t->status = ANX_TC_OK;
    return ANX_TC_OK;
}

int anx_tc_load_slot(struct anx_tc *t, const uint8_t *slot, size_t size) {
    uint32_t len;
    int s = anx_tc_load(t, 0, 0);
    if (!slot || size < ANX_TC_SLOT_HEADER || rd_le32(slot + 16) != size - ANX_TC_SLOT_HEADER) return fail(t, ANX_TC_SLOT);
    len = rd_le32(slot + 20);
    if (len > size - ANX_TC_SLOT_HEADER) return fail(t, ANX_TC_SLOT);
    return len ? anx_tc_load(t, slot + ANX_TC_SLOT_HEADER, len) : s;
}

int anx_tc_flags(const struct anx_tc *t, const uint8_t *h) {
    uint32_t lo = 0, hi = t->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *e = t->entries + (size_t)mid * ANX_TC_ENTRY;
        int c = cmp20(e, h);
        if (c == 0) return e[ANX_TC_CDHASH + 1];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

int anx_tc_contains(const struct anx_tc *t, const uint8_t *h) { return anx_tc_flags(t, h) >= 0; }

int anx_tc_platform_mark(const struct anx_tc *t, int cpu_type, const uint8_t *h, uint32_t *cs_flags) {
    int f;
    if (!h || !cs_flags || (cpu_type != ANX_CPU_TYPE_X86_64 && cpu_type != ANX_CPU_TYPE_ANY)) return 0;
    f = anx_tc_flags(t, h);
    /* an entry with none of the three kinds is not ours to mark (a future flag must opt in, not slip in) */
    if (f < 0 || (f & ANX_TC_FLAG_NO_PLATFORM) ||
        !(f & (ANX_TC_FLAG_M27AOT | ANX_TC_FLAG_APPLE | ANX_TC_FLAG_APPLE_PATCHED)))
        return 0;
    /* CS_HARD | CS_KILL: the mark is given for the cdhash, which covers the CodeDirectory, not the file's pages. A copy
     * changed after signing keeps that cdhash; without these, cs_invalid_page only clears CS_VALID on its first
     * changed page and the process runs on as a platform binary (csb_platform_binary stays). With them it is killed. */
    *cs_flags |= ANX_CS_PLATFORM_BINARY | ANX_CS_SIGNED | ANX_CS_HARD | ANX_CS_KILL;
    return 1;
}

int anx_tc_platform_on(int found, int value) { return !(found && value == 0); }

int anx_tc_call95(const struct anx_tc *t, uint64_t arg, anx_copyin_fn in, anx_copyout_fn out, void *ctx,
                  uint8_t *cdhash_out, int *found_out) {
    uint8_t a[24], h[ANX_TC_CDHASH], res[8];
    uint32_t len;
    int found, i;
    if (in(arg, a, sizeof a, ctx)) return ANX_EFAULT;
    len = rd_le32(a + 8);
    /* 27.3's library refuses other lengths before it calls; a caller that does not is answered as it would be */
    if (len < 20 || len > 64) return ANX_EINVAL;
    if (in(rd_le64(a), h, sizeof h, ctx)) return ANX_EFAULT;
    found = anx_tc_contains(t, h);
    /* exactly 1 or 0: Security's validation category reads "== 1" as platform, `anchor apple` reads "!= 0" */
    for (i = 0; i < 8; i++) res[i] = 0;
    res[0] = (uint8_t)found;
    if (cdhash_out)
        for (i = 0; i < ANX_TC_CDHASH; i++) cdhash_out[i] = h[i];
    if (found_out) *found_out = found;
    if (out(res, arg + 16, sizeof res, ctx)) return ANX_EFAULT;
    return 0;
}
