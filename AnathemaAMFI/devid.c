/* AnathemaAMFI's offline Developer ID / Mac App Store check (see devid.h). No libc, no kernel calls. */
#include "devid.h"
#include "xml_walk.h"
#include "trustcache.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

static int eq(const u8 *a, size_t an, const u8 *b, size_t bn) {
    size_t i;
    if (an != bn) return 0;
    for (i = 0; i < an; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}
static void cpy(u8 *d, const u8 *s, size_t n) {
    while (n--) *d++ = *s++;
}
static void zero(void *p, size_t n) {
    u8 *d = p;
    while (n--) *d++ = 0;
}
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

/* ------------------------------------------------------------------------------------------------ SHA-1 (FIPS 180-4) */

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(u32 h[5], const u8 *b) {
    u32 w[80], a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4], t;
    int i;
    for (i = 0; i < 16; i++) w[i] = be32(b + 4 * i);
    for (i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (i = 0; i < 80; i++) {
        u32 f, k;
        if (i < 20) f = (bb & c) | (~bb & d), k = 0x5a827999;
        else if (i < 40) f = bb ^ c ^ d, k = 0x6ed9eba1;
        else if (i < 60) f = (bb & c) | (bb & d) | (c & d), k = 0x8f1bbcdc;
        else f = bb ^ c ^ d, k = 0xca62c1d6;
        t = ROL(a, 5) + f + e + k + w[i];
        e = d; d = c; c = ROL(bb, 30); bb = a; a = t;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e;
}

void anx_sha1(const u8 *data, size_t len, u8 out[20]) {
    u32 h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    u8 tail[128];
    size_t full = len / 64 * 64, rem = len - full, n, i;
    u64 bits = (u64)len * 8;
    for (i = 0; i < full; i += 64) sha1_block(h, data + i);
    for (i = 0; i < rem; i++) tail[i] = data[full + i];
    tail[rem] = 0x80;
    n = rem < 56 ? 64 : 128;
    for (i = rem + 1; i < n - 8; i++) tail[i] = 0;
    for (i = 0; i < 8; i++) tail[n - 1 - i] = (u8)(bits >> (8 * i));
    sha1_block(h, tail);
    if (n == 128) sha1_block(h, tail + 64);
    for (i = 0; i < 20; i++) out[i] = (u8)(h[i / 4] >> (24 - 8 * (i % 4)));
}

/* ------------------------------------------------------------------------------------------------ SHA-384/512 */

static const u64 K512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull,
    0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull, 0xd807aa98a3030242ull, 0x12835b0145706fbeull,
    0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull, 0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull,
    0xc19bf174cf692694ull, 0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull, 0x983e5152ee66dfabull,
    0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
    0x06ca6351e003826full, 0x142929670a0e6e70ull, 0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull,
    0x53380d139d95b3dfull, 0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull,
    0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull, 0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull,
    0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull,
    0x682e6ff3d6b2b8a3ull, 0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull, 0xca273eceea26619cull,
    0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull,
    0x113f9804bef90daeull, 0x1b710b35131c471bull, 0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull,
    0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};

#define ROR64(x, n) (((x) >> (n)) | ((x) << (64 - (n))))

static void sha512_block(u64 h[8], const u8 *b) {
    u64 w[80], v[8];
    int i, j;
    for (i = 0; i < 16; i++) {
        w[i] = 0;
        for (j = 0; j < 8; j++) w[i] = w[i] << 8 | b[8 * i + j];
    }
    for (i = 16; i < 80; i++) {
        u64 s0 = ROR64(w[i - 15], 1) ^ ROR64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        u64 s1 = ROR64(w[i - 2], 19) ^ ROR64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (i = 0; i < 8; i++) v[i] = h[i];
    for (i = 0; i < 80; i++) {
        u64 t1 = v[7] + (ROR64(v[4], 14) ^ ROR64(v[4], 18) ^ ROR64(v[4], 41)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K512[i] + w[i];
        u64 t2 = (ROR64(v[0], 28) ^ ROR64(v[0], 34) ^ ROR64(v[0], 39)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1;
        v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) h[i] += v[i];
}

void anx_sha512_family(const u8 *data, size_t len, u8 *out, int bits384) {
    static const u64 i512[8] = {0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
                                0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull};
    static const u64 i384[8] = {0xcbbb9d5dc1059ed8ull, 0x629a292a367cd507ull, 0x9159015a3070dd17ull, 0x152fecd8f70e5939ull,
                                0x67332667ffc00b31ull, 0x8eb44a8768581511ull, 0xdb0c2e0d64f98fa7ull, 0x47b5481dbefa4fa4ull};
    u64 h[8];
    u8 tail[256];
    size_t full = len / 128 * 128, rem = len - full, n, i;
    u64 bits = (u64)len * 8;
    for (i = 0; i < 8; i++) h[i] = bits384 ? i384[i] : i512[i];
    for (i = 0; i < full; i += 128) sha512_block(h, data + i);
    for (i = 0; i < rem; i++) tail[i] = data[full + i];
    tail[rem] = 0x80;
    n = rem < 112 ? 128 : 256;
    for (i = rem + 1; i < n - 8; i++) tail[i] = 0; /* the length field's upper 64 bits stay 0 */
    for (i = 0; i < 8; i++) tail[n - 1 - i] = (u8)(bits >> (8 * i));
    sha512_block(h, tail);
    if (n == 256) sha512_block(h, tail + 128);
    for (i = 0; i < (size_t)(bits384 ? 48 : 64); i++) out[i] = (u8)(h[i / 8] >> (56 - 8 * (i % 8)));
}

static size_t hash_len(int alg) {
    return alg == ANX_H_SHA1 ? 20 : alg == ANX_H_SHA256 ? 32 : alg == ANX_H_SHA384 ? 48 : alg == ANX_H_SHA512 ? 64 : 0;
}
static size_t hash(int alg, const u8 *d, size_t n, u8 *out) {
    switch (alg) {
    case ANX_H_SHA1: anx_sha1(d, n, out); break;
    case ANX_H_SHA256: anx_sha256(d, n, out); break;
    case ANX_H_SHA384: anx_sha512_family(d, n, out, 1); break;
    case ANX_H_SHA512: anx_sha512_family(d, n, out, 0); break;
    default: return 0;
    }
    return hash_len(alg);
}

/* ------------------------------------------------------------------------------------------------ scratch memory */

#define LIMBS 128         /* 4096-bit moduli at most */
#define ATTRS_MAX 16384   /* signed attributes, re-tagged as a SET for hashing */

enum { PV_DICT = 1, PV_ARRAY, PV_STRING, PV_TRUE, PV_FALSE, PV_INT, PV_DATA, PV_DATE, PV_REAL };
#define PV_MAX 1024
#define PV_ARENA 8192
#define PV_DEPTH 16
#define PV_KEY_MAX 1024 /* bytes of a key that is compared with every key before it */
#define DATA_MAX 8192
struct pv {
    const u8 *s;
    size_t n;
    int64_t i;
    int child, next, count; /* first child, next sibling (-1: none), number of children (a dict counts keys and values) */
    u8 type, b64;
};
struct ptree {
    struct pv v[PV_MAX];
    int nv;
    size_t na;
    u8 arena[PV_ARENA];
};

struct work {
    u32 n[LIMBS], r2[LIMBS], a[LIMBS], x[LIMBS], y[LIMBS], t[LIMBS + 2];
    u8 em[LIMBS * 4];
    u8 attrs[ATTRS_MAX];
    struct anx_cert certs[8];
    /* the provisioning profile: its certificates, its plist, the code's two entitlement blobs, base64 scratch */
    struct anx_cert pcerts[6];
    struct ptree prof, cder, cxml;
    u8 t0[DATA_MAX], t1[DATA_MAX];
};
size_t anx_devid_work_size(void) { return sizeof(struct work); }

/* ------------------------------------------------------------------------------------------------ RSA (PKCS#1 v1.5) */

/* t = a * b * R^-1 mod n (CIOS Montgomery, 32-bit limbs, little-endian) */
static void mont_mul(u32 *r, const u32 *a, const u32 *b, const u32 *n, u32 n0, int L, u32 *t) {
    int i, j;
    for (i = 0; i < L + 2; i++) t[i] = 0;
    for (i = 0; i < L; i++) {
        u64 c = 0, s;
        u32 m;
        for (j = 0; j < L; j++) {
            s = (u64)t[j] + (u64)a[j] * b[i] + c;
            t[j] = (u32)s;
            c = s >> 32;
        }
        s = (u64)t[L] + c;
        t[L] = (u32)s;
        t[L + 1] = (u32)(s >> 32);
        m = t[0] * n0;
        s = (u64)t[0] + (u64)m * n[0];
        c = s >> 32;
        for (j = 1; j < L; j++) {
            s = (u64)t[j] + (u64)m * n[j] + c;
            t[j - 1] = (u32)s;
            c = s >> 32;
        }
        s = (u64)t[L] + c;
        t[L - 1] = (u32)s;
        t[L] = t[L + 1] + (u32)(s >> 32);
    }
    /* t < 2n: subtract n once if t >= n */
    {
        int ge = t[L] != 0;
        if (!ge) {
            ge = 1;
            for (i = L - 1; i >= 0; i--)
                if (t[i] != n[i]) {
                    ge = t[i] > n[i];
                    break;
                }
        }
        if (ge) {
            u64 bor = 0;
            for (i = 0; i < L; i++) {
                u64 d = (u64)t[i] - n[i] - bor;
                t[i] = (u32)d;
                bor = (d >> 32) & 1;
            }
        }
        for (i = 0; i < L; i++) r[i] = t[i];
    }
}

static void from_be(u32 *x, int L, const u8 *b, size_t n) {
    size_t i;
    for (i = 0; i < (size_t)L; i++) x[i] = 0;
    for (i = 0; i < n; i++) x[i / 4] |= (u32)b[n - 1 - i] << (8 * (i % 4));
}

static int cmp_limbs(const u32 *a, const u32 *b, int L) {
    int i;
    for (i = L - 1; i >= 0; i--)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* DigestInfo prefixes (RFC 8017, 9.2 note 1) */
static const u8 DI_SHA1[] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
static const u8 DI_SHA256[] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20};
static const u8 DI_SHA384[] = {0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30};
static const u8 DI_SHA512[] = {0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40};

int anx_rsa_verify(const u8 *n, size_t n_len, u64 e, const u8 *sig, size_t sig_len, int halg, const u8 *h, void *work) {
    struct work *w = work;
    const u8 *di;
    size_t di_len, hl = hash_len(halg), k, i, ps;
    int L, bit, top;
    u32 n0;
    while (n_len && !*n) n++, n_len--;
    k = n_len;
    if (!hl || k < 128 || k > LIMBS * 4 || !(n[k - 1] & 1) || e < 3 || !(e & 1) || sig_len != k) return 0;
    switch (halg) {
    case ANX_H_SHA1: di = DI_SHA1, di_len = sizeof DI_SHA1; break;
    case ANX_H_SHA256: di = DI_SHA256, di_len = sizeof DI_SHA256; break;
    case ANX_H_SHA384: di = DI_SHA384, di_len = sizeof DI_SHA384; break;
    default: di = DI_SHA512, di_len = sizeof DI_SHA512; break;
    }
    if (k < di_len + hl + 11) return 0;
    L = (int)((k + 3) / 4);
    from_be(w->n, L, n, k);
    from_be(w->a, L, sig, sig_len);
    if (cmp_limbs(w->a, w->n, L) >= 0) return 0;
    /* n0 = -n^-1 mod 2^32 (Newton: each step doubles the correct low bits) */
    n0 = w->n[0];
    for (i = 0; i < 4; i++) n0 *= 2 - w->n[0] * n0;
    n0 = (u32)0 - n0;
    /* r2 = R^2 mod n, R = 2^(32L), by doubling 1 */
    for (i = 0; i < (size_t)L; i++) w->r2[i] = 0;
    w->r2[0] = 1;
    for (i = 0; i < (size_t)(64 * L); i++) {
        u32 carry = 0;
        int j;
        for (j = 0; j < L; j++) {
            u32 v = w->r2[j];
            w->r2[j] = v << 1 | carry;
            carry = v >> 31;
        }
        if (carry || cmp_limbs(w->r2, w->n, L) >= 0) {
            u64 bor = 0;
            for (j = 0; j < L; j++) {
                u64 d = (u64)w->r2[j] - w->n[j] - bor;
                w->r2[j] = (u32)d;
                bor = (d >> 32) & 1;
            }
        }
    }
    mont_mul(w->a, w->a, w->r2, w->n, n0, L, w->t);  /* a in Montgomery form */
    for (i = 0; i < (size_t)L; i++) w->y[i] = 0;
    w->y[0] = 1;
    mont_mul(w->x, w->y, w->r2, w->n, n0, L, w->t);  /* x = R mod n (1 in Montgomery form) */
    for (top = 63; top >= 0 && !((e >> top) & 1); top--) {}
    for (bit = top; bit >= 0; bit--) {
        mont_mul(w->x, w->x, w->x, w->n, n0, L, w->t);
        if ((e >> bit) & 1) mont_mul(w->x, w->x, w->a, w->n, n0, L, w->t);
    }
    mont_mul(w->x, w->x, w->y, w->n, n0, L, w->t);   /* out of Montgomery form */
    for (i = 0; i < k; i++) w->em[k - 1 - i] = (u8)(w->x[i / 4] >> (8 * (i % 4)));
    /* EM = 00 01 FF..FF 00 DigestInfo H */
    ps = k - 3 - di_len - hl;
    if (w->em[0] != 0 || w->em[1] != 1) return 0;
    for (i = 0; i < ps; i++)
        if (w->em[2 + i] != 0xff) return 0;
    if (w->em[2 + ps] != 0) return 0;
    if (!eq(w->em + 3 + ps, di_len, di, di_len)) return 0;
    return eq(w->em + 3 + ps + di_len, hl, h, hl);
}

/* ------------------------------------------------------------------------------------------------ BER/DER */

struct tlv {
    u8 tag;
    const u8 *v, *start; /* content; whole element */
    size_t len, size;    /* content length (EOC excluded); element length */
};

/* Reads the element at *p (before end), BER: definite lengths up to 4 bytes, and the indefinite length of a
 * constructed element, whose end is found by walking its children (depth-limited). Single-byte tags only. */
static int ber_read(const u8 **p, const u8 *end, struct tlv *t, int depth) {
    const u8 *q = *p;
    size_t len = 0;
    if (depth > 24 || end - q < 2) return -1;
    t->start = q;
    t->tag = *q++;
    if ((t->tag & 0x1f) == 0x1f) return -1;
    if (*q < 0x80) len = *q++;
    else if (*q == 0x80) {
        const u8 *c;
        if (!(t->tag & 0x20)) return -1;
        c = ++q;
        for (;;) {
            struct tlv k;
            if (end - c < 2) return -1;
            if (c[0] == 0 && c[1] == 0) break;
            if (ber_read(&c, end, &k, depth + 1)) return -1;
        }
        t->v = q;
        t->len = (size_t)(c - q);
        t->size = (size_t)(c + 2 - t->start);
        *p = c + 2;
        return 0;
    } else {
        int nb = *q++ & 0x7f, i;
        if (nb > 4 || end - q < nb) return -1;
        for (i = 0; i < nb; i++) len = len << 8 | *q++;
    }
    if ((size_t)(end - q) < len) return -1;
    t->v = q;
    t->len = len;
    t->size = (size_t)(q + len - t->start);
    *p = q + len;
    return 0;
}
static int rd(const u8 **p, const u8 *end, struct tlv *t) { return ber_read(p, end, t, 0); }
/* the next element, which must carry `tag` */
static int rd_tag(const u8 **p, const u8 *end, struct tlv *t, u8 tag) { return rd(p, end, t) || t->tag != tag ? -1 : 0; }
#define END(t) ((t).v + (t).len)

static int oid_is(const struct tlv *t, const u8 *o, size_t n) { return t->tag == 0x06 && eq(t->v, t->len, o, n); }

/* OIDs (content bytes) */
static const u8 OID_SIGNED_DATA[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x02};
static const u8 OID_DATA[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x01};
static const u8 OID_CONTENT_TYPE[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x03};
static const u8 OID_MESSAGE_DIGEST[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x04};
static const u8 OID_RSA[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01};
static const u8 OID_RSA_PFX[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01}; /* + 5/11/12/13: sha1/256/384/512 */
static const u8 OID_SHA1[] = {0x2b, 0x0e, 0x03, 0x02, 0x1a};
static const u8 OID_SHA2_PFX[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02}; /* + 1/2/3: sha256/384/512 */
static const u8 OID_APPLE[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x63, 0x64};         /* 1.2.840.113635.100 */
static const u8 ATTR_AGILITY_V1[] = {0x09, 0x01}, ATTR_AGILITY_V2[] = {0x09, 0x02};
static const u8 OID_SIGNING_TIME[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x05};
static const u8 OID_PROFILE_SIGNER[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x63, 0x64, 0x04, 0x0b}; /* ...100.4.11 */
static const u8 OID_WWDR[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x63, 0x64, 0x06, 0x02, 0x01};    /* ...100.6.2.1 */
/* Extensions follow RFC 5280: an unknown one is ignored unless it is critical, then the certificate is refused. Apple's Developer ID
 * CPS (4.0, sections 4.11.2 and 4.11.3) lists what a Developer ID application certificate may carry as critical: 6.1.13, and for
 * makers who may sign kexts as well also 6.1.18, always both. Chrome, Dropbox, VirtualBox, macFUSE and Microsoft's apps have the second
 * kind. 6.1.18 gives no flag here: alone it makes nothing Developer ID, and it does not let a kext in. */
static const u8 OID_DEVID_KEXT[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x63, 0x64, 0x06, 0x01, 0x12}; /* ...100.6.1.18 */

/* ------------------------------------------------------------------------------------------------ time */

/* days since 1970-01-01 of a proleptic Gregorian date (H. Hinnant's days_from_civil) */
static int64_t days_from_civil(int64_t y, int m, int d) {
    int64_t era;
    int yoe, doy;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (int)(y - era * 400);
    doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097 + (int64_t)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}
static int num(const u8 *s, int n, int *v) {
    int i;
    *v = 0;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        *v = *v * 10 + (s[i] - '0');
    }
    return 0;
}
static int utc(int y, int mo, int d, int h, int mi, int sec, int64_t *out) {
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || sec > 60) return -1;
    *out = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec;
    return 0;
}
/* X.509 / CMS Time: UTCTime YYMMDDHHMMSSZ (YY < 50 is 20YY, RFC 5280) or GeneralizedTime YYYYMMDDHHMMSSZ */
static int asn1_time(const struct tlv *t, int64_t *out) {
    int y, mo, d, h, mi, sec, yl = t->tag == 0x17 ? 2 : t->tag == 0x18 ? 4 : 0;
    const u8 *s = t->v;
    if (!yl || t->len != (size_t)yl + 11 || s[yl + 10] != 'Z') return -1;
    if (num(s, yl, &y) || num(s + yl, 2, &mo) || num(s + yl + 2, 2, &d) || num(s + yl + 4, 2, &h) ||
        num(s + yl + 6, 2, &mi) || num(s + yl + 8, 2, &sec))
        return -1;
    if (yl == 2) y += y < 50 ? 2000 : 1900;
    return utc(y, mo, d, h, mi, sec, out);
}
/* plist <date>: YYYY-MM-DDTHH:MM:SSZ */
static int plist_date(const u8 *s, size_t n, int64_t *out) {
    int y, mo, d, h, mi, sec;
    if (n != 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':' || s[19] != 'Z') return -1;
    if (num(s, 4, &y) || num(s + 5, 2, &mo) || num(s + 8, 2, &d) || num(s + 11, 2, &h) || num(s + 14, 2, &mi) ||
        num(s + 17, 2, &sec))
        return -1;
    return utc(y, mo, d, h, mi, sec, out);
}

/* AlgorithmIdentifier -> ANX_H_*: a digest OID, or `*rsa` = 1 for an RSA signature OID (rsaEncryption gives 0: the
 * hash then comes from elsewhere) */
static int alg_hash(const struct tlv *alg, int *rsa) {
    const u8 *p = alg->v;
    struct tlv o;
    if (alg->tag != 0x30 || rd_tag(&p, END(*alg), &o, 0x06)) return -1;
    if (rsa) *rsa = 0;
    if (oid_is(&o, OID_SHA1, sizeof OID_SHA1)) return ANX_H_SHA1;
    if (o.len == sizeof OID_SHA2_PFX + 1 && eq(o.v, sizeof OID_SHA2_PFX, OID_SHA2_PFX, sizeof OID_SHA2_PFX)) {
        u8 l = o.v[o.len - 1];
        return l == 1 ? ANX_H_SHA256 : l == 2 ? ANX_H_SHA384 : l == 3 ? ANX_H_SHA512 : 0;
    }
    if (o.len == sizeof OID_RSA_PFX + 1 && eq(o.v, sizeof OID_RSA_PFX, OID_RSA_PFX, sizeof OID_RSA_PFX)) {
        u8 l = o.v[o.len - 1];
        if (rsa) *rsa = 1;
        return l == 1 ? 0 : l == 5 ? ANX_H_SHA1 : l == 11 ? ANX_H_SHA256 : l == 12 ? ANX_H_SHA384 : l == 13 ? ANX_H_SHA512 : -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------ Apple policy flags */

/* spec 13, table 1.3: OID arcs after 1.2.840.113635.100 -> CoreTrust policy flag bits */
static const struct { u8 n, arc[4]; u64 flags; } APPLE_EXT[] = {
    {3, {6, 1, 13}, 0x20},              /* Developer ID leaf */
    {3, {6, 2, 6}, 0x20},               /* Developer ID CA */
    {3, {6, 1, 12}, 0x10},              /* Mac Developer leaf */
    {3, {6, 1, 9}, 0x40},               /* Mac App Store leaf */
    {4, {6, 1, 9, 1}, 0x400000000000ull}, /* Mac App Store QA leaf */
    {3, {6, 1, 7}, 0x20000},            /* Mac Submission */
    {3, {6, 1, 2}, 0x80},               /* iPhone Developer */
    {3, {6, 1, 4}, 0x10000},            /* iPhone Distribution */
    {3, {6, 1, 3}, 0x100}, {4, {6, 1, 3, 1}, 0x200},
    {3, {6, 1, 24}, 0x1000}, {4, {6, 1, 24, 1}, 0x2000},
    {3, {6, 1, 36}, 0x80000000000ull}, {4, {6, 1, 36, 1}, 0x100000000000ull},
    {3, {6, 1, 6}, 0x400}, {4, {6, 1, 6, 1}, 0x800},
    {4, {6, 1, 25, 1}, 0x4000}, {4, {6, 1, 25, 2}, 0x8000},
    {3, {6, 2, 1}, 0x58600003f0d0ull},  /* WWDR CA */
    {3, {6, 2, 18}, 0xf00},             /* iPhone CA */
    {3, {6, 2, 20}, 0x800000100000ull}, /* Code Signing CA */
    {2, {6, 22}, 0x100008},             /* Mac platform */
    {3, {6, 22, 1}, 0x800000000000ull}, /* Mac platform QA */
    {2, {12, 19}, 0x8000000000ull},     /* provisioning profile signer */
    {3, {6, 1, 32}, 0x2000000000ull}, {3, {6, 1, 34}, 0x4000000000ull},
};
#define APPLE_ROOT_FLAGS 0x0003d8e30653fff8ull
#define POLICY_MASK 0xd8800013fff8ull
#define FLAG_DEVELOPER_ID 0x20ull
#define FLAG_MAC_APP_STORE 0x40ull
#define FLAG_MAC_PLATFORM 0x100008ull /* 0x100000 under a CA marked 6.2.20, 8 under the older Code Signing CA */
#define CD_PLATFORM 38 /* platform in CS_CodeDirectory: the OS a program of an OS belongs to, 0 for all others */

/* index into APPLE_EXT of an Apple OID, -1 for any other Apple OID, -2 for a non-Apple one (all arcs here are < 128) */
static int apple_ext(const struct tlv *o) {
    size_t i, k;
    if (o->len <= sizeof OID_APPLE || !eq(o->v, sizeof OID_APPLE, OID_APPLE, sizeof OID_APPLE)) return -2;
    for (i = 0; i < sizeof APPLE_EXT / sizeof APPLE_EXT[0]; i++) {
        if (o->len != sizeof OID_APPLE + APPLE_EXT[i].n) continue;
        for (k = 0; k < APPLE_EXT[i].n && o->v[sizeof OID_APPLE + k] == APPLE_EXT[i].arc[k]; k++) {}
        if (k == APPLE_EXT[i].n) return (int)i;
    }
    return -1;
}

/* ------------------------------------------------------------------------------------------------ X.509 */

/* the first value of attribute `type` (2.5.4.x) in a Name */
static void name_attr(const u8 *name, size_t name_len, u8 type, const u8 **out, size_t *out_len) {
    const u8 *p = name, *end = name + name_len;
    struct tlv seq, set, atv, o, val;
    *out = 0;
    *out_len = 0;
    if (rd_tag(&p, end, &seq, 0x30)) return;
    for (p = seq.v; p < END(seq);) {
        const u8 *q;
        if (rd_tag(&p, END(seq), &set, 0x31)) return;
        for (q = set.v; q < END(set);) {
            const u8 *r;
            if (rd_tag(&q, END(set), &atv, 0x30)) return;
            r = atv.v;
            if (rd_tag(&r, END(atv), &o, 0x06) || rd(&r, END(atv), &val)) return;
            if (o.len == 3 && o.v[0] == 0x55 && o.v[1] == 0x04 && o.v[2] == type && !*out) {
                *out = val.v;
                *out_len = val.len;
            }
        }
    }
}

static int bad(struct anx_cert *c) {
    zero(c, sizeof *c);
    return -1;
}

/* parses one DER certificate at *p; 0 or -1 (then nothing in *c is valid) */
static int cert_parse(const u8 **p, const u8 *end, struct anx_cert *c) {
    struct tlv cert, tbs, alg, sig, t, spki, o;
    const u8 *q, *r;
    int rsa, seen[sizeof APPLE_EXT / sizeof APPLE_EXT[0]] = {0}, unknown_critical = 0;
    zero(c, sizeof *c);
    c->path_len = -1;
    if (rd_tag(p, end, &cert, 0x30)) return bad(c);
    c->der = cert.start;
    c->der_len = cert.size;
    q = cert.v;
    if (rd_tag(&q, END(cert), &tbs, 0x30) || rd_tag(&q, END(cert), &alg, 0x30) || rd_tag(&q, END(cert), &sig, 0x03))
        return bad(c);
    c->tbs = tbs.start;
    c->tbs_len = tbs.size;
    c->sig_hash = alg_hash(&alg, &rsa);
    if (c->sig_hash < 0 || !rsa) c->sig_hash = 0;
    if (sig.len < 1 || sig.v[0] != 0) return bad(c);
    c->sig = sig.v + 1;
    c->sig_len = sig.len - 1;
    r = tbs.v;
    if (rd(&r, END(tbs), &t)) return bad(c);
    if (t.tag == 0xa0 && rd(&r, END(tbs), &t)) return bad(c); /* version */
    if (t.tag != 0x02) return bad(c);
    c->serial = t.v;
    c->serial_len = t.len;
    if (rd_tag(&r, END(tbs), &t, 0x30)) return bad(c); /* signature algorithm (inner) */
    if (rd_tag(&r, END(tbs), &t, 0x30)) return bad(c);
    c->issuer = t.start;
    c->issuer_len = t.size;
    if (rd_tag(&r, END(tbs), &t, 0x30)) return bad(c);
    {   /* validity: CoreTrust does not check it for code; the profile signer's policy does (spec 15, 1.5) */
        const u8 *z = t.v;
        struct tlv nb, na;
        c->dates = !rd(&z, END(t), &nb) && !rd(&z, END(t), &na) && !asn1_time(&nb, &c->not_before) &&
                   !asn1_time(&na, &c->not_after);
    }
    if (rd_tag(&r, END(tbs), &t, 0x30)) return bad(c);
    c->subject = t.start;
    c->subject_len = t.size;
    if (rd_tag(&r, END(tbs), &spki, 0x30)) return bad(c);
    c->spki = spki.start;
    c->spki_len = spki.size;
    {
        const u8 *s = spki.v, *k;
        struct tlv a, bits, key, n, e;
        if (rd_tag(&s, END(spki), &a, 0x30) || rd_tag(&s, END(spki), &bits, 0x03)) return bad(c);
        k = a.v;
        if (rd_tag(&k, END(a), &o, 0x06)) return bad(c);
        if (oid_is(&o, OID_RSA, sizeof OID_RSA) && bits.len > 1 && bits.v[0] == 0) {
            k = bits.v + 1;
            if (rd_tag(&k, END(bits), &key, 0x30)) return bad(c);
            k = key.v;
            if (rd_tag(&k, END(key), &n, 0x02) || rd_tag(&k, END(key), &e, 0x02) || e.len == 0 || e.len > 8) return bad(c);
            c->n = n.v;
            c->n_len = n.len;
            for (size_t i = 0; i < e.len; i++) c->e = c->e << 8 | e.v[i];
            c->rsa = 1;
        }
    }
    while (r < END(tbs)) {
        if (rd(&r, END(tbs), &t)) return bad(c);
        if (t.tag != 0xa3) continue; /* issuer/subject unique ids */
        {
            const u8 *x = t.v, *y;
            struct tlv exts, ext, val;
            if (rd_tag(&x, END(t), &exts, 0x30)) return bad(c);
            for (x = exts.v; x < END(exts);) {
                int critical = 0, i;
                if (rd_tag(&x, END(exts), &ext, 0x30)) return bad(c);
                y = ext.v;
                if (rd_tag(&y, END(ext), &o, 0x06) || rd(&y, END(ext), &val)) return bad(c);
                if (val.tag == 0x01) {
                    critical = val.len == 1 && val.v[0] != 0;
                    if (rd(&y, END(ext), &val)) return bad(c);
                }
                if (val.tag != 0x04) return bad(c);
                if (o.len == 3 && o.v[0] == 0x55 && o.v[1] == 0x1d) {
                    const u8 *z = val.v;
                    struct tlv in, f;
                    switch (o.v[2]) {
                    case 0x13: /* basicConstraints */
                        if (rd_tag(&z, END(val), &in, 0x30)) return bad(c);
                        z = in.v;
                        while (z < END(in)) {
                            if (rd(&z, END(in), &f)) return bad(c);
                            if (f.tag == 0x01 && f.len == 1) c->ca = f.v[0] != 0;
                            else if (f.tag == 0x02 && f.len >= 1 && f.len <= 2 && !(f.v[0] & 0x80))
                                c->path_len = f.len == 1 ? f.v[0] : f.v[0] << 8 | f.v[1];
                        }
                        continue;
                    case 0x0f: /* keyUsage: bit 0 digitalSignature, bit 5 keyCertSign */
                        if (rd_tag(&z, END(val), &in, 0x03)) return bad(c);
                        c->key_cert_sign = in.len >= 2 && (in.v[1] & 0x04);
                        c->digital_sig = in.len >= 2 && (in.v[1] & 0x80);
                        continue;
                    case 0x0e: /* subjectKeyIdentifier */
                        if (rd_tag(&z, END(val), &in, 0x04)) return bad(c);
                        c->skid = in.v;
                        c->skid_len = in.len;
                        continue;
                    case 0x23: /* authorityKeyIdentifier [0] keyIdentifier */
                        if (rd_tag(&z, END(val), &in, 0x30)) return bad(c);
                        z = in.v;
                        while (z < END(in)) {
                            if (rd(&z, END(in), &f)) return bad(c);
                            if (f.tag == 0x80) c->akid = f.v, c->akid_len = f.len;
                        }
                        continue;
                    case 0x25: case 0x20: case 0x1f: case 0x11: case 0x12: case 0x1e: case 0x24:
                        continue; /* EKU (parsed and not matched, as for AMFI), policies, CRL points, names, constraints */
                    }
                }
                i = apple_ext(&o);
                if (oid_is(&o, OID_PROFILE_SIGNER, sizeof OID_PROFILE_SIGNER)) c->marks |= ANX_MARK_PROFILE_SIGNER;
                if (oid_is(&o, OID_WWDR, sizeof OID_WWDR)) c->marks |= ANX_MARK_WWDR;
                if (i >= 0) {
                    if (seen[i]++) return bad(c); /* only one copy of each Apple extension */
                    c->flags |= APPLE_EXT[i].flags;
                    c->apple_ext = 1;
                    continue;
                }
                if (i == -1) {
                    c->apple_ext = 1; /* an Apple extension without flags of its own (e.g. 6.2.x of another CA) */
                    /* the profile signer's marker is one its policy knows, critical or not */
                    if (critical && !oid_is(&o, OID_PROFILE_SIGNER, sizeof OID_PROFILE_SIGNER) &&
                        !oid_is(&o, OID_DEVID_KEXT, sizeof OID_DEVID_KEXT)) unknown_critical = 1;
                    continue;
                }
                if (critical) unknown_critical = 1;
            }
        }
    }
    if (unknown_critical) return bad(c);
    name_attr(c->subject, c->subject_len, 0x0b, &c->ou, &c->ou_len);
    name_attr(c->subject, c->subject_len, 0x03, &c->cn, &c->cn_len);
    return 0;
}

int anx_roots_load(struct anx_roots *r, const u8 *der, size_t len) {
    const u8 *p = der, *end = der + len;
    r->count = 0;
    while (der && p < end) {
        if (r->count == ANX_DEVID_MAX_ROOTS || cert_parse(&p, end, &r->cert[r->count])) {
            r->count = 0;
            return -1;
        }
        r->count++;
    }
    return r->count;
}

/* the flags CoreTrust gives a certificate in position `pos` (0 leaf, 1 intermediate) */
static u64 cert_flags(const struct anx_cert *c, int pos) {
    static const u8 IPHONE_CA[] = "Apple iPhone Certification Authority";
    static const u8 CODESIGN_CA[] = "Apple Code Signing Certification Authority";
    if (pos == 1 && !c->apple_ext) {
        if (eq(c->cn, c->cn_len, IPHONE_CA, sizeof IPHONE_CA - 1)) return 0xf00;
        if (eq(c->cn, c->cn_len, CODESIGN_CA, sizeof CODESIGN_CA - 1)) return 0x800000000008ull;
    }
    return c->flags;
}

/* child issued by parent: names, key identifiers, signature; and parent may issue certificates */
static int link_ok(const struct anx_cert *child, const struct anx_cert *parent, void *w, int *status) {
    u8 h[64];
    *status = ANX_DV_LINK;
    if (!eq(child->issuer, child->issuer_len, parent->subject, parent->subject_len)) return 0;
    if (!child->akid || !parent->skid || !eq(child->akid, child->akid_len, parent->skid, parent->skid_len)) return 0;
    *status = ANX_DV_CA;
    if (!parent->ca || !parent->key_cert_sign) return 0;
    *status = ANX_DV_ALGORITHM;
    if (!parent->rsa || !child->sig_hash) return 0;
    hash(child->sig_hash, child->tbs, child->tbs_len, h);
    *status = ANX_DV_LINK;
    return anx_rsa_verify(parent->n, parent->n_len, parent->e, child->sig, child->sig_len, child->sig_hash, h, w);
}

/* ------------------------------------------------------------------------------------------------ superblob */

#define CSMAGIC_EMBEDDED_SIGNATURE 0xfade0cc0u
#define CSMAGIC_CODEDIRECTORY 0xfade0c02u
#define CSMAGIC_BLOBWRAPPER 0xfade0b01u
#define CSMAGIC_EMBEDDED_ENTITLEMENTS 0xfade7171u
#define CSMAGIC_EMBEDDED_DER_ENTITLEMENTS 0xfade7172u
#define CSSLOT_CODEDIRECTORY 0u
#define CSSLOT_ENTITLEMENTS 5u
#define CSSLOT_DER_ENTITLEMENTS 7u
#define CSSLOT_SIGNATURESLOT 0x10000u

/* the blob in `slot` of the superblob (its whole length, header included, in *n), or 0. -1 in *n: not the shape. */
static const u8 *sb_slot(const u8 *sb, size_t len, u32 slot, u32 magic, size_t *n) {
    u32 count, i;
    *n = 0;
    if (len < 12 || be32(sb) != CSMAGIC_EMBEDDED_SIGNATURE || be32(sb + 4) > len) return 0;
    len = be32(sb + 4);
    /* the blob's own length is checked again: under 12, len - 12 below wraps and the slot table is read past the end */
    if (len < 12) return 0;
    count = be32(sb + 8);
    if (count > (len - 12) / 8) return 0;
    for (i = 0; i < count; i++) {
        const u8 *e = sb + 12 + (size_t)i * 8;
        u32 off = be32(e + 4), bl;
        if (be32(e) != slot) continue;
        if (off > len - 8 || be32(sb + off) != magic) return 0;
        bl = be32(sb + off + 4);
        if (bl < 8 || bl > len - off) return 0;
        *n = bl;
        return sb + off;
    }
    return 0;
}

int anx_devid_has_cms(const u8 *sb, size_t len) {
    size_t n;
    return sb && sb_slot(sb, len, CSSLOT_SIGNATURESLOT, CSMAGIC_BLOBWRAPPER, &n) && n > 8;
}

int anx_devid_cms_names_apple(const u8 *sb, size_t len) {
    size_t n;
    const u8 *c = sb ? sb_slot(sb, len, CSSLOT_SIGNATURESLOT, CSMAGIC_BLOBWRAPPER, &n) : 0;
    if (!c || n <= 8) return 0;
    for (const u8 *p = c + 8, *e = c + n; (size_t)(e - p) > sizeof OID_APPLE + 1; p++)
        if (p[0] == 0x06 && p[1] > sizeof OID_APPLE && eq(p + 2, sizeof OID_APPLE, OID_APPLE, sizeof OID_APPLE)) return 1;
    return 0;
}

/* hash type of a CodeDirectory (cs_blobs.h CS_HASHTYPE_*) -> ANX_H_* and the digest length it keeps */
static int cd_hash(const u8 *cd, size_t *keep) {
    switch (cd[37]) {
    case 1: *keep = 20; return ANX_H_SHA1;
    case 2: *keep = 32; return ANX_H_SHA256;
    case 3: *keep = 20; return ANX_H_SHA256; /* SHA256_TRUNCATED */
    case 4: *keep = 48; return ANX_H_SHA384;
    }
    return 0;
}

/* base64 of up to `max` bytes; returns the decoded length or -1 */
static int b64(const u8 *s, size_t n, u8 *out, size_t max) {
    u32 acc = 0;
    int bits = 0;
    size_t o = 0, i;
    for (i = 0; i < n; i++) {
        u8 ch = s[i];
        int v;
        if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
        else if (ch == '+') v = 62;
        else if (ch == '/') v = 63;
        else if (ch == '=' || ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') continue;
        else return -1;
        acc = acc << 6 | (u32)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o == max) return -1;
            out[o++] = (u8)(acc >> bits);
        }
    }
    return (int)o;
}

/* v1 hash agility: a plist whose <data> elements are the truncated (20-byte) cdhashes of the CodeDirectories */
static int agility_v1_has(const u8 *pl, size_t n, const u8 *cdhash20) {
    size_t i = 0;
    while (i + 6 <= n) {
        if (eq(pl + i, 6, (const u8 *)"<data>", 6)) {
            size_t s = i + 6, e = s;
            u8 d[24];
            while (e + 7 <= n && !eq(pl + e, 7, (const u8 *)"</data>", 7)) e++;
            if (e + 7 > n) return 0;
            if (b64(pl + s, e - s, d, sizeof d) == 20 && eq(d, 20, cdhash20, 20)) return 1;
            i = e + 7;
        } else i++;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------ entitlements */

enum { ENT_UNRESTRICTED, ENT_SANDBOX, ENT_EXEMPT, ENT_RESTRICTED, ENT_SOFT, ENT_PLATFORM };

static int starts(const u8 *k, size_t n, const char *pfx) {
    size_t i;
    for (i = 0; pfx[i]; i++)
        if (i >= n || k[i] != (u8)pfx[i]) return 0;
    return 1;
}
static int is(const u8 *k, size_t n, const char *s) {
    size_t i;
    for (i = 0; s[i]; i++)
        if (i >= n || k[i] != (u8)s[i]) return 0;
    return i == n;
}

/* spec 13, 3.1, plus the rule of #413 and the entitlement groups: private Apple families only for platform code */
static int ent_class(const u8 *k, size_t n) {
    /* the one private key AMFI lists as unrestricted: a Mac runs any program that has it */
    if (is(k, n, "com.apple.private.signing-identifier")) return ENT_UNRESTRICTED;
    if (starts(k, n, "com.apple.private.") || starts(k, n, "com.apple.rootless.") ||
        starts(k, n, "com.apple.system-task-ports") || is(k, n, "task_for_pid-allow") ||
        starts(k, n, "com.apple.keystore.") || starts(k, n, "com.apple.applekeystore."))
        return ENT_PLATFORM;
    if (is(k, n, "com.apple.application-identifier") || starts(k, n, "com.apple.security.application-groups"))
        return ENT_SOFT;
    if (is(k, n, "com.apple.security.app-sandbox") || is(k, n, "com.apple.security.app-protection")) return ENT_SANDBOX;
    if (starts(k, n, "com.apple.security.") || is(k, n, "com.apple.developer.hardened-process") ||
        starts(k, n, "com.apple.developer.hardened-process."))
        return ENT_UNRESTRICTED;
    if (starts(k, n, "com.apple.developer.") || is(k, n, "keychain-access-groups") ||
        is(k, n, "com.apple.tcc.delegated-services") || is(k, n, "beta-reports-active"))
        return ENT_EXEMPT;
    return ENT_RESTRICTED;
}

struct ents {
    int worst_dev, worst_mas; /* ANX_DV_OK or the status that stops it */
    int hard, soft, platform; /* how many restricted (exempt ones included), soft-restricted, platform-only keys */
    int key_soft;             /* the key named is soft-restricted (a restricted one is named in preference) */
    uint32_t cs_dev, cs_mas;
    const u8 *key;
    size_t key_len;
};

static void ent_key(struct ents *s, const u8 *k, size_t n, int value_true) {
    int c = ent_class(k, n);
    s->hard += c == ENT_RESTRICTED || c == ENT_EXEMPT;
    s->soft += c == ENT_SOFT;
    s->platform += c == ENT_PLATFORM;
    if (c == ENT_PLATFORM || c == ENT_RESTRICTED || c == ENT_SOFT || c == ENT_EXEMPT) {
        int st = c == ENT_PLATFORM ? ANX_DV_ENT_PLATFORM : ANX_DV_ENT_PROFILE;
        if (s->worst_dev == ANX_DV_OK || (st == ANX_DV_ENT_PLATFORM && s->worst_dev != ANX_DV_ENT_PLATFORM) ||
            (s->worst_dev == st && s->key_soft && c != ENT_SOFT)) {
            s->worst_dev = st;
            s->key = k, s->key_len = n;
            s->key_soft = c == ENT_SOFT;
        }
        if (c == ENT_PLATFORM && s->worst_mas == ANX_DV_OK) s->worst_mas = st;
        /* restricted keys kill on invalidation; those outside the exemptions also restrict (spec 13, 3.1). The
         * soft-restricted ones are taken as exempt: spec 13 names no CS_RESTRICT for them */
        s->cs_mas |= ANX_DV_CS_KILL | (c == ENT_RESTRICTED ? ANX_DV_CS_RESTRICT : 0);
    }
    if (c == ENT_SANDBOX) s->cs_dev |= ANX_DV_CS_KILL, s->cs_mas |= ANX_DV_CS_KILL;
    if (value_true && is(k, n, "get-task-allow")) s->cs_dev |= ANX_DV_CS_GET_TASK_ALLOW, s->cs_mas |= ANX_DV_CS_GET_TASK_ALLOW;
}

/* DER entitlements come in two layouts: today's, [APPLICATION 16] { INTEGER 1, dict } with every dict a [CONTEXT 16], and
 * the one codesign wrote from mid-2020 on (Audacity had it until 2022), a dict alone with every dict a SET. Both hold SEQUENCE
 * { UTF8String key, value } in the dict. A blob is read as strictly as genuine 27.3 does (asked with 80 signatures): what it
 * kills a program for is refused here. Let through, Apple's reader in the programs that ask about such a program never
 * came back from several of them. */
#define DER_DEPTH 11    /* a Mac takes 11 levels and refuses 14 */
#define DER_KEYS 1024   /* pairs in one blob, all dicts together: looking for a key twice compares each with those before it */
#define DER_KEY_MAX 256 /* bytes of a key */

/* the next element, with a definite length in its shortest form */
static int der_next(const u8 **p, const u8 *end, struct tlv *t) {
    if (rd(p, end, t) || t->start[1] == 0x80) return -1;
    return t->start[1] < 0x80 || (t->start[2] && t->len >= 0x80) ? 0 : -1;
}
static int has_nul(const struct tlv *t) {
    size_t i;
    for (i = 0; i < t->len && t->v[i]; i++) {}
    return i < t->len;
}
/* a sorts before b */
static int key_before(const struct tlv *a, const struct tlv *b) {
    size_t i;
    for (i = 0; i < a->len && i < b->len; i++)
        if (a->v[i] != b->v[i]) return a->v[i] < b->v[i];
    return a->len < b->len;
}
static int der_value(const struct tlv *e, u8 dt, int depth, int *left);
/* the next pair of a dict of layout dt */
static int der_pair(const u8 **p, const u8 *end, u8 dt, int depth, int *left, struct tlv *k, struct tlv *v) {
    struct tlv kv;
    const u8 *q;
    if (!(*left)-- || der_next(p, end, &kv) || kv.tag != 0x30) return -1;
    q = kv.v;
    return der_next(&q, END(kv), k) || k->tag != 0x0c || !k->len || k->len > DER_KEY_MAX || has_nul(k) ||
           der_next(&q, END(kv), v) || q != END(kv) || der_value(v, dt, depth + 1, left) ? -1 : 0;
}
/* today's layout has its keys in order, so none twice; the older one in any order, but none twice either */
static int der_dict(const struct tlv *d, u8 dt, int depth, int *left) {
    const u8 *p, *q, *r;
    struct tlv k, v, last, o;
    int any = 0;
    for (p = d->v; p < END(*d); any = 1, last = k) {
        const u8 *at = p;
        if (der_pair(&p, END(*d), dt, depth, left, &k, &v)) return -1;
        if (dt == 0xb0 && any && !key_before(&last, &k)) return -1;
        for (q = d->v; dt == 0x31 && q < at;) {
            if (rd(&q, at, &o)) return -1;
            r = o.v;
            if (rd(&r, END(o), &o) || eq(o.v, o.len, k.v, k.len)) return -1;
        }
    }
    return 0;
}
static int der_value(const struct tlv *e, u8 dt, int depth, int *left) {
    const u8 *p = e->v;
    struct tlv c;
    int tag = -1;
    if (depth > DER_DEPTH) return -1;
    if (e->tag == dt) return der_dict(e, dt, depth, left);
    switch (e->tag) {
    case 0x01: return e->len == 1 ? 0 : -1;
    case 0x02: /* shortest form, 64 bits */
        return e->len < 1 || e->len > 8 || (e->len > 1 && ((!p[0] && p[1] < 0x80) || (p[0] == 0xff && p[1] >= 0x80))) ? -1 : 0;
    case 0x0c: return has_nul(e) ? -1 : 0;
    case 0x30: /* an array holds values of one type */
        while (p < END(*e)) {
            if (der_next(&p, END(*e), &c) || (tag >= 0 && c.tag != tag) || der_value(&c, dt, depth + 1, left)) return -1;
            tag = c.tag;
        }
        return 0;
    }
    return -1;
}
/* the outermost dict, whose tag says which layout it is, after a check of everything in it */
static int der_top(const u8 *d, size_t n, struct tlv *dict) {
    const u8 *p = d, *end = d + n;
    struct tlv app, ver;
    int left = DER_KEYS;
    if (n && d[0] == 0x31) { /* bytes behind this layout's dict are not looked at, as on a Mac */
        if (der_next(&p, end, dict)) return -1;
    } else {
        if (der_next(&p, end, &app) || app.tag != 0x70) return -1;
        p = app.v;
        if (der_next(&p, END(app), &ver) || ver.tag != 0x02 || ver.len != 1 || ver.v[0] != 1 || der_next(&p, END(app), dict) ||
            dict->tag != 0xb0 || p != END(app))
            return -1;
    }
    return der_dict(dict, dict->tag, 0, &left);
}

static int ents_der(struct ents *s, const u8 *d, size_t n) {
    const u8 *q, *r;
    struct tlv dict, kv, k, v;
    if (der_top(d, n, &dict)) return -1;
    for (q = dict.v; q < END(dict);) {
        if (rd_tag(&q, END(dict), &kv, 0x30)) return -1;
        r = kv.v;
        if (rd_tag(&r, END(kv), &k, 0x0c) || rd(&r, END(kv), &v) || (v.tag == 0x01 && v.len != 1)) return -1;
        ent_key(s, k.v, k.len, v.tag == 0x01 && v.v[0] != 0);
    }
    return 0;
}

/* XML entitlements: the keys of the top-level <dict>, read by the same plist parser as the profile check (comments,
 * white space inside tags and character references in keys are what CoreFoundation reads too: a scan that missed
 * them let a key it could not see go unjudged) */
static int xml_plist(struct ptree *t, const u8 *d, size_t n, int code);
static int ents_xml(struct ents *s, struct ptree *t, const u8 *x, size_t n) {
    int r = xml_plist(t, x, n, 1), k;
    if (r < 0 || t->v[r].type != PV_DICT) return -1;
    for (k = t->v[r].child; k >= 0; k = t->v[t->v[k].next].next) {
        int v = t->v[k].next;
        if (v < 0) return -1;
        ent_key(s, t->v[k].s, t->v[k].n, t->v[v].type == PV_TRUE);
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------ property lists */

/* A parsed property list (an XML plist, or DER entitlements) for comparing entitlement values: nodes in an array,
 * linked by index. A dict's children alternate key (a string) and value, and a dict never holds a key twice (refused
 * when parsed, so a lookup has one answer). Strings point into the input, or into the arena when an XML entity had to
 * be decoded; XML <data> keeps its base64 text (b64 = 1) and is decoded only to compare. */
static int pv_new(struct ptree *t, int type) {
    struct pv *v;
    if (t->nv == PV_MAX) return -1;
    v = &t->v[t->nv];
    zero(v, sizeof *v);
    v->type = (u8)type;
    v->child = v->next = -1;
    return t->nv++;
}
/* the value of key (k, n) in dict d, or -1 */
static int pv_get_n(const struct ptree *t, int d, const u8 *k, size_t n) {
    int i;
    for (i = t->v[d].child; i >= 0 && t->v[i].next >= 0; i = t->v[t->v[i].next].next)
        if (eq(t->v[i].s, t->v[i].n, k, n)) return t->v[i].next;
    return -1;
}
static int pv_get(const struct ptree *t, int d, const char *k) {
    size_t n = 0;
    while (k[n]) n++;
    return pv_get_n(t, d, (const u8 *)k, n);
}
/* appends c to p (*last: p's last child so far, -1 if none); a key already in the dict p, or an overlong one, is refused */
static int pv_add(struct ptree *t, int p, int *last, int c, int is_key) {
    if (is_key && (t->v[c].n > PV_KEY_MAX || pv_get_n(t, p, t->v[c].s, t->v[c].n) >= 0)) return -1;
    if (*last < 0) t->v[p].child = c;
    else t->v[*last].next = c;
    *last = c;
    t->v[p].count++;
    return 0;
}
/* the bytes of a data node: as they are (DER), or decoded from base64 into buf (DATA_MAX bytes) */
static int pv_bytes(const struct ptree *t, int v, u8 *buf, const u8 **out, size_t *n) {
    int r;
    if (!t->v[v].b64) {
        *out = t->v[v].s, *n = t->v[v].n;
        return 0;
    }
    if ((r = b64(t->v[v].s, t->v[v].n, buf, DATA_MAX)) < 0) return -1;
    *out = buf, *n = (size_t)r;
    return 0;
}

/* XML plist (what Apple's writer emits: no CDATA, no comments inside values, no internal DTD subset); its tags: xml_walk.h */
/* &lt; &gt; &amp; &quot; &apos; &#N; &#xH; of (*s, *n) decoded into the arena */
static int xdecode(struct ptree *t, const u8 **s, size_t *n) {
    const u8 *in = *s;
    size_t i = 0, start = t->na;
    while (i < *n) {
        u32 cp = in[i];
        size_t j = i + 1;
        if (in[i] == '&') {
            const u8 *e = in + i + 1;
            size_t el;
            while (j < *n && in[j] != ';' && j - i < 12) j++;
            if (j == *n || in[j] != ';') return -1;
            el = j - i - 1;
            if (is(e, el, "lt")) cp = '<';
            else if (is(e, el, "gt")) cp = '>';
            else if (is(e, el, "amp")) cp = '&';
            else if (is(e, el, "quot")) cp = '"';
            else if (is(e, el, "apos")) cp = '\'';
            else if (el >= 2 && e[0] == '#') {
                size_t k = 1;
                int hex = e[1] == 'x';
                cp = 0;
                if (hex) k++;
                if (k == el) return -1;
                for (; k < el; k++) {
                    u8 c = e[k];
                    u32 d = c >= '0' && c <= '9' ? (u32)(c - '0') : hex && c >= 'a' && c <= 'f' ? (u32)(c - 'a' + 10) :
                            hex && c >= 'A' && c <= 'F' ? (u32)(c - 'A' + 10) : 99;
                    if (d >= (hex ? 16u : 10u) || cp > 0x10ffff) return -1;
                    cp = cp * (hex ? 16 : 10) + d;
                }
                if (!cp || cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) return -1;
            } else
                return -1;
            j++;
        }
        if (PV_ARENA - t->na < 4) return -1;
        if (cp < 0x80) t->arena[t->na++] = (u8)cp;
        else if (cp < 0x800) {
            t->arena[t->na++] = (u8)(0xc0 | cp >> 6);
            t->arena[t->na++] = (u8)(0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            t->arena[t->na++] = (u8)(0xe0 | cp >> 12);
            t->arena[t->na++] = (u8)(0x80 | (cp >> 6 & 0x3f));
            t->arena[t->na++] = (u8)(0x80 | (cp & 0x3f));
        } else {
            t->arena[t->na++] = (u8)(0xf0 | cp >> 18);
            t->arena[t->na++] = (u8)(0x80 | (cp >> 12 & 0x3f));
            t->arena[t->na++] = (u8)(0x80 | (cp >> 6 & 0x3f));
            t->arena[t->na++] = (u8)(0x80 | (cp & 0x3f));
        }
        i = j;
    }
    *s = t->arena + start;
    *n = t->na - start;
    return 0;
}
/* the text of an element whose open tag was just read, up to its </name> right after (no markup inside) */
static int xtext(struct xp *x, const char *name, int decode, const u8 **s, size_t *n) {
    const u8 *b = x->p, *e = b, *nm;
    size_t nl, i;
    int kind;
    while (e < x->end && *e != '<') e++;
    if (x->end - e < 2 || e[1] != '/') return -1;
    x->p = e;
    if (xtag(x, &nm, &nl, &kind) || kind != 1 || !is(nm, nl, name)) return -1;
    *s = b, *n = (size_t)(e - b);
    if (!decode) return 0;
    for (i = 0; i < *n && b[i] != '&'; i++) {}
    return i == *n ? 0 : xdecode(x->t, s, n);
}
static int xval(struct xp *x, int depth) {
    const u8 *nm, *s;
    size_t nl, n = 0;
    int kind, v, type, last = -1;
    if (depth > PV_DEPTH || xtag(x, &nm, &nl, &kind) || kind == 1) return -1;
    if (is(nm, nl, "dict") || is(nm, nl, "array")) {
        int dict = nm[0] == 'd';
        if ((v = pv_new(x->t, dict ? PV_DICT : PV_ARRAY)) < 0) return -1;
        if (kind == 2) return v;
        for (;;) {
            int c;
            if (xskip(x)) return -1;
            if (x->end - x->p >= 2 && x->p[0] == '<' && x->p[1] == '/') {
                if (xtag(x, &nm, &nl, &kind) || !is(nm, nl, dict ? "dict" : "array")) return -1;
                return v;
            }
            if (dict) {
                if (xtag(x, &nm, &nl, &kind) || kind != 0 || !is(nm, nl, "key") || xtext(x, "key", 1, &s, &n) ||
                    (c = pv_new(x->t, PV_STRING)) < 0)
                    return -1;
                x->t->v[c].s = s, x->t->v[c].n = n;
                if (pv_add(x->t, v, &last, c, depth || !x->code)) return -1;
            }
            if ((c = xval(x, depth + 1)) < 0 || pv_add(x->t, v, &last, c, 0)) return -1;
        }
    }
    if (is(nm, nl, "true") || is(nm, nl, "false")) {
        if (kind == 0 && (xtext(x, nm[0] == 't' ? "true" : "false", 0, &s, &n) || n)) return -1;
        return pv_new(x->t, nm[0] == 't' ? PV_TRUE : PV_FALSE);
    }
    type = is(nm, nl, "string") ? PV_STRING : is(nm, nl, "data") ? PV_DATA : is(nm, nl, "date") ? PV_DATE :
           is(nm, nl, "integer") ? PV_INT : is(nm, nl, "real") ? PV_REAL : 0;
    if (!type || (v = pv_new(x->t, type)) < 0) return -1;
    s = x->p;
    if (kind == 0 && xtext(x, (const char *)(type == PV_STRING ? "string" : type == PV_DATA ? "data" : type == PV_DATE ?
                                             "date" : type == PV_INT ? "integer" : "real"), type == PV_STRING, &s, &n))
        return -1;
    x->t->v[v].s = s, x->t->v[v].n = n, x->t->v[v].b64 = type == PV_DATA;
    if (type == PV_INT) {
        size_t k = 0;
        u64 m = 0;
        int neg = n && s[0] == '-';
        if (neg) k++;
        if (k == n || n - k > 19) return -1;
        for (; k < n; k++) {
            if (s[k] < '0' || s[k] > '9') return -1;
            m = m * 10 + (u64)(s[k] - '0');
        }
        /* outside int64 is refused; INT64_MIN is made without negating a value that has no positive form */
        if (m > (neg ? 0x8000000000000000ull : 0x7fffffffffffffffull)) return -1;
        x->t->v[v].i = neg ? -(int64_t)(m - 1) - 1 : (int64_t)m;
    }
    return v;
}
/* the root value of an XML plist, or -1; trailing white space and NULs (a signature's padding) are allowed */
/* code: these are a program's entitlements, whose outermost dict may name a key twice (KeePassXC 2.5 does; genuine 27.3
 * runs such a program). Its readers here go through all entries and never look one up, so each is judged. */
static int xml_plist(struct ptree *t, const u8 *d, size_t n, int code) {
    struct xp x = {d, d + n, t, code, 0}, root;
    const u8 *nm;
    size_t nl;
    int kind, v;
    t->nv = 0, t->na = 0;
    /* a UTF-8 byte order mark, and a root value without the <plist> element, are read as the kernel's and Security's
     * parsers read them: left out, a Developer ID program signed that way was not verified at all */
    if (n >= 3 && d[0] == 0xef && d[1] == 0xbb && d[2] == 0xbf) x.p += 3;
    root = x;
    if (xtag(&x, &nm, &nl, &kind)) return -1;
    if (kind == 0 && is(nm, nl, "plist")) {
        if ((v = xval(&x, 0)) < 0) return -1;
        if (xtag(&x, &nm, &nl, &kind) || kind != 1 || !is(nm, nl, "plist") || xskip(&x)) return -1;
    } else if (x = root, (v = xval(&x, 0)) < 0 || xskip(&x))
        return -1;
    while (x.p < x.end && (!*x.p || xws(*x.p))) x.p++;
    return x.p == x.end ? v : -1;
}

/* DER entitlements: UTF8String, BOOLEAN, INTEGER, OCTET STRING (data), GeneralizedTime (date), SEQUENCE (array),
 * and SEQUENCE { key, value } ... in a dict, whose tag is the layout's (der_top): `dt` */
static int dval(struct ptree *t, const u8 **p, const u8 *end, u8 dt, int depth) {
    struct tlv e;
    int v, last = -1;
    size_t k;
    if (depth > PV_DEPTH || rd(p, end, &e)) return -1;
    if ((e.tag == 0xb0 || e.tag == 0x31) && e.tag != dt) return -1;
    switch (e.tag) {
    case 0x0c: case 0x04: case 0x18:
        if ((v = pv_new(t, e.tag == 0x0c ? PV_STRING : e.tag == 0x04 ? PV_DATA : PV_DATE)) >= 0) t->v[v].s = e.v, t->v[v].n = e.len;
        return v;
    case 0x01:
        return e.len == 1 ? pv_new(t, e.v[0] ? PV_TRUE : PV_FALSE) : -1;
    case 0x02: {
        u64 m = e.len && (e.v[0] & 0x80) ? ~0ull : 0;
        if (e.len < 1 || e.len > 8 || (v = pv_new(t, PV_INT)) < 0) return -1;
        for (k = 0; k < e.len; k++) m = m << 8 | e.v[k];
        t->v[v].i = (int64_t)m;
        return v;
    }
    case 0x30: case 0xb0: case 0x31: {
        const u8 *q = e.v;
        if ((v = pv_new(t, e.tag == 0x30 ? PV_ARRAY : PV_DICT)) < 0) return -1;
        while (q < END(e)) {
            int c;
            if (e.tag == dt) {
                struct tlv kv;
                const u8 *r;
                int key;
                if (rd_tag(&q, END(e), &kv, 0x30)) return -1;
                r = kv.v;
                if ((key = dval(t, &r, END(kv), dt, depth + 1)) < 0 || t->v[key].type != PV_STRING ||
                    (c = dval(t, &r, END(kv), dt, depth + 1)) < 0 || r != END(kv) || pv_add(t, v, &last, key, 1))
                    return -1;
            } else if ((c = dval(t, &q, END(e), dt, depth + 1)) < 0)
                return -1;
            if (pv_add(t, v, &last, c, 0)) return -1;
        }
        return v;
    }
    }
    return -1;
}
static int der_ents(struct ptree *t, const u8 *d, size_t n) {
    const u8 *p;
    struct tlv dict;
    t->nv = 0, t->na = 0;
    if (der_top(d, n, &dict)) return -1;
    p = dict.start;
    return dval(t, &p, END(dict), dict.tag, 0);
}

static int pv_eq(const struct ptree *a, int x, const struct ptree *b, int y, u8 *t0, u8 *t1, int depth) {
    const struct pv *p = &a->v[x], *q = &b->v[y];
    int i, j;
    if (depth > PV_DEPTH || p->type != q->type) return 0;
    switch (p->type) {
    case PV_TRUE: case PV_FALSE: return 1;
    case PV_INT: return p->i == q->i;
    case PV_STRING: case PV_DATE: case PV_REAL: return eq(p->s, p->n, q->s, q->n);
    case PV_DATA: {
        const u8 *u, *w;
        size_t un, wn;
        return !pv_bytes(a, x, t0, &u, &un) && !pv_bytes(b, y, t1, &w, &wn) && eq(u, un, w, wn);
    }
    case PV_ARRAY:
        if (p->count != q->count) return 0;
        for (i = p->child, j = q->child; i >= 0 && j >= 0; i = a->v[i].next, j = b->v[j].next)
            if (!pv_eq(a, i, b, j, t0, t1, depth + 1)) return 0;
        return 1;
    case PV_DICT:
        if (p->count != q->count) return 0;
        for (i = p->child; i >= 0 && a->v[i].next >= 0; i = a->v[a->v[i].next].next) {
            int k = pv_get_n(b, y, a->v[i].s, a->v[i].n);
            if (k < 0 || !pv_eq(a, a->v[i].next, b, k, t0, t1, depth + 1)) return 0;
        }
        return 1;
    }
    return 0;
}
/* does the profile value (p, y) allow the code value (c, x)? spec 15, 1.7 step 3 */
static int pv_match(const struct ptree *c, int x, const struct ptree *p, int y, u8 *t0, u8 *t1, int depth) {
    const struct pv *cv = &c->v[x], *pv = &p->v[y];
    int i, j;
    if (depth > PV_DEPTH) return 0;
    if (pv_eq(c, x, p, y, t0, t1, 0)) return 1;
    if (pv->type == PV_STRING) {
        if (pv->n == 1 && pv->s[0] == '*') return 1;
        return cv->type == PV_STRING && pv->n >= 2 && pv->s[pv->n - 2] == '.' && pv->s[pv->n - 1] == '*' &&
               cv->n >= pv->n - 1 && eq(cv->s, pv->n - 1, pv->s, pv->n - 1);
    }
    if (pv->type != PV_ARRAY) return 0;
    if (cv->type == PV_STRING) {
        for (j = pv->child; j >= 0; j = p->v[j].next)
            if (pv_match(c, x, p, j, t0, t1, depth + 1)) return 1;
        return 0;
    }
    if (cv->type != PV_ARRAY || (cv->count && !pv->count)) return 0;
    for (i = cv->child; i >= 0; i = c->v[i].next) {
        int ok = 0;
        for (j = pv->child; j >= 0 && !ok; j = p->v[j].next) ok = pv_match(c, i, p, j, t0, t1, depth + 1);
        if (!ok) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------------------------------ provisioning profile */

/* the signer of a SignedData among its certificates (by issuer and serial, or subject key id), or -1 */
static int signer_cert(const struct tlv *sid, const struct anx_cert *certs, size_t ncerts) {
    size_t i;
    for (i = 0; i < ncerts; i++) {
        const struct anx_cert *c = &certs[i];
        if (sid->tag == 0x30) {
            const u8 *r = sid->v;
            struct tlv iss, ser;
            if (rd_tag(&r, END(*sid), &iss, 0x30) || rd_tag(&r, END(*sid), &ser, 0x02)) return -1;
            if (eq(iss.start, iss.size, c->issuer, c->issuer_len) && eq(ser.v, ser.len, c->serial, c->serial_len)) return (int)i;
        } else if (sid->tag == 0x80 && c->skid && eq(sid->v, sid->len, c->skid, c->skid_len))
            return (int)i;
    }
    return -1;
}

static int valid_at(const struct anx_cert *c, int64_t t) { return c->dates && c->not_before <= t && t <= c->not_after; }

/* The profile's CMS (spec 15, 1.4-1.5): SignedData with the plist attached, one signer whose messageDigest is the
 * plist's hash and whose signature verifies, signer = profile signer (4.11, digitalSignature) issued by a WWDR
 * intermediate (6.2.1) from the CMS issued by a built-in Apple root, every link checked as for code, all three valid at
 * the signingTime attribute (now without one; a countersignature timestamp is not looked at). OCSP is not asked: the
 * policy does not require a response and this runs offline. */
static int profile_cms(const u8 *d, size_t n, const struct anx_roots *roots, struct work *w, int64_t now,
                       const u8 **content, size_t *content_n) {
    struct tlv ci, o, wrap, sd, t, eci, ec, oct, certs, signers, si, sid, dalg, attrs, salg, sig;
    const u8 *p, *q, *msg_digest = 0;
    size_t md_n = 0, ncerts = 0, i;
    int dh, sh, rsa, leaf, s, timed = 0;
    int64_t when = now;
    const struct anx_cert *L, *I = 0, *root = 0;
    u8 md[64], h[64];
    p = d;
    if (rd_tag(&p, d + n, &ci, 0x30)) return ANX_PF_CMS;
    p = ci.v;
    if (rd_tag(&p, END(ci), &o, 0x06) || !oid_is(&o, OID_SIGNED_DATA, sizeof OID_SIGNED_DATA) ||
        rd_tag(&p, END(ci), &wrap, 0xa0))
        return ANX_PF_CMS;
    p = wrap.v;
    if (rd_tag(&p, END(wrap), &sd, 0x30)) return ANX_PF_CMS;
    p = sd.v;
    if (rd_tag(&p, END(sd), &t, 0x02) || rd_tag(&p, END(sd), &t, 0x31) || rd_tag(&p, END(sd), &eci, 0x30)) return ANX_PF_CMS;
    /* attached: eContentType data, [0] { OCTET STRING } (a constructed OCTET STRING is refused: profiles are DER) */
    q = eci.v;
    if (rd_tag(&q, END(eci), &o, 0x06) || !oid_is(&o, OID_DATA, sizeof OID_DATA) || rd_tag(&q, END(eci), &ec, 0xa0) ||
        q != END(eci))
        return ANX_PF_CMS;
    q = ec.v;
    if (rd_tag(&q, END(ec), &oct, 0x04) || q != END(ec)) return ANX_PF_CMS;
    certs.len = 0;
    certs.v = p;
    for (;;) {
        if (rd(&p, END(sd), &t)) return ANX_PF_CMS;
        if (t.tag == 0xa0) certs = t;
        else if (t.tag != 0xa1) break;
    }
    if (t.tag != 0x31 || p != END(sd)) return ANX_PF_CMS;
    signers = t;
    p = signers.v;
    if (rd_tag(&p, END(signers), &si, 0x30) || p != END(signers)) return ANX_PF_CMS;
    for (q = certs.v; q < END(certs);) {
        if (ncerts == sizeof w->pcerts / sizeof w->pcerts[0] || cert_parse(&q, END(certs), &w->pcerts[ncerts])) return ANX_PF_CHAIN;
        ncerts++;
    }
    p = si.v;
    if (rd_tag(&p, END(si), &t, 0x02) || rd(&p, END(si), &sid) || rd_tag(&p, END(si), &dalg, 0x30) ||
        rd_tag(&p, END(si), &attrs, 0xa0) || rd_tag(&p, END(si), &salg, 0x30) || rd_tag(&p, END(si), &sig, 0x04))
        return ANX_PF_CMS;
    dh = alg_hash(&dalg, 0);
    sh = alg_hash(&salg, &rsa);
    if (dh <= 0 || sh < 0 || !rsa) return ANX_PF_SIGNATURE;
    if (sh == 0) sh = dh;
    if ((leaf = signer_cert(&sid, w->pcerts, ncerts)) < 0) return ANX_PF_CHAIN;
    for (q = attrs.v; q < END(attrs);) {
        const u8 *r;
        struct tlv a, vals, val;
        if (rd_tag(&q, END(attrs), &a, 0x30)) return ANX_PF_CMS;
        r = a.v;
        if (rd_tag(&r, END(a), &o, 0x06) || rd_tag(&r, END(a), &vals, 0x31)) return ANX_PF_CMS;
        r = vals.v;
        if (rd(&r, END(vals), &val)) return ANX_PF_CMS;
        if (oid_is(&o, OID_CONTENT_TYPE, sizeof OID_CONTENT_TYPE)) {
            if (!oid_is(&val, OID_DATA, sizeof OID_DATA)) return ANX_PF_CMS;
        } else if (oid_is(&o, OID_MESSAGE_DIGEST, sizeof OID_MESSAGE_DIGEST)) {
            if (val.tag != 0x04 || msg_digest) return ANX_PF_CMS;
            msg_digest = val.v, md_n = val.len;
        } else if (oid_is(&o, OID_SIGNING_TIME, sizeof OID_SIGNING_TIME)) {
            if (timed++ || asn1_time(&val, &when)) return ANX_PF_CMS;
        }
    }
    if (!msg_digest || md_n != hash_len(dh) || !eq(msg_digest, md_n, md, hash(dh, oct.v, oct.len, md))) return ANX_PF_CMS;
    if (attrs.size > ATTRS_MAX || attrs.v - attrs.start > 6 || attrs.start[1] == 0x80) return ANX_PF_CMS;
    cpy(w->attrs, attrs.start, attrs.size);
    w->attrs[0] = 0x31;
    hash(sh, w->attrs, attrs.size, h);
    L = &w->pcerts[leaf];
    if (!L->rsa || !anx_rsa_verify(L->n, L->n_len, L->e, sig.v, sig.len, sh, h, w)) return ANX_PF_SIGNATURE;

    if (!(L->marks & ANX_MARK_PROFILE_SIGNER) || !L->digital_sig) return ANX_PF_CHAIN;
    for (i = 0; i < ncerts && !I; i++)
        if ((int)i != leaf && eq(w->pcerts[i].subject, w->pcerts[i].subject_len, L->issuer, L->issuer_len))
            I = &w->pcerts[i];
    if (!I || !(I->marks & ANX_MARK_WWDR) || eq(I->subject, I->subject_len, I->issuer, I->issuer_len)) return ANX_PF_CHAIN;
    for (i = 0; i < (size_t)roots->count && !root; i++)
        if (eq(roots->cert[i].subject, roots->cert[i].subject_len, I->issuer, I->issuer_len)) root = &roots->cert[i];
    if (!root || !link_ok(L, I, w, &s) || !link_ok(I, root, w, &s) || (root->path_len >= 0 && root->path_len < 1))
        return ANX_PF_CHAIN;
    if (!valid_at(L, when) || !valid_at(I, when) || !valid_at(root, when)) return ANX_PF_TIME;
    *content = oct.v;
    *content_n = oct.len;
    return ANX_PF_OK;
}

/* Judges profile `pf` for the code whose leaf certificate is `leaf` and whose entitlements are in the superblob
 * (spec 15, 1.6-1.7 and 5). *hard / *soft: every restricted / soft-restricted key of the code is allowed. */
static int profile_eval(const struct anx_devid_profile *pf, const struct anx_roots *roots, struct work *w,
                        const struct anx_cert *leaf, const u8 *sb, size_t len, int *hard, int *soft, const u8 **key,
                        size_t *key_len) {
    const u8 *content, *x;
    size_t cn, n;
    int top, ents, k, i, s, pass;
    struct ptree *trees[2];
    int roots_of[2];
    *hard = *soft = 0;
    if (!pf->data) return ANX_PF_NONE;
    if ((s = profile_cms(pf->data, pf->len, roots, w, pf->now, &content, &cn))) return s;
    if ((top = xml_plist(&w->prof, content, cn, 0)) < 0 || w->prof.v[top].type != PV_DICT) return ANX_PF_PLIST;
    ents = pv_get(&w->prof, top, "Entitlements");
    if (ents < 0 || w->prof.v[ents].type != PV_DICT || pv_get(&w->prof, ents, "com.apple.application-identifier") < 0)
        return ANX_PF_NO_APPID;
    if ((k = pv_get(&w->prof, top, "ExpirationDate")) >= 0) {
        int64_t t;
        if (w->prof.v[k].type != PV_DATE || plist_date(w->prof.v[k].s, w->prof.v[k].n, &t)) return ANX_PF_PLIST;
        if (t <= pf->now) return ANX_PF_EXPIRED;
    }
    if ((k = pv_get(&w->prof, top, "ProvisionedDevices")) >= 0 && w->prof.v[k].type != PV_ARRAY) return ANX_PF_PLIST;
    if (k >= 0 && w->prof.v[k].count) {
        size_t dn = 0;
        int found = 0;
        while (pf->device && pf->device[dn]) dn++;
        for (i = w->prof.v[k].child; i >= 0 && !found; i = w->prof.v[i].next)
            found = pf->device && w->prof.v[i].type == PV_STRING && eq(w->prof.v[i].s, w->prof.v[i].n, (const u8 *)pf->device, dn);
        if (!found) return ANX_PF_DEVICE;
    } else if ((k = pv_get(&w->prof, top, "ProvisionsAllDevices")) < 0 || w->prof.v[k].type != PV_TRUE)
        return ANX_PF_NO_DEVICES;
    /* the team binding: the code's own leaf, byte for byte */
    if ((k = pv_get(&w->prof, top, "DeveloperCertificates")) < 0 || w->prof.v[k].type != PV_ARRAY) return ANX_PF_LEAF;
    for (i = w->prof.v[k].child, s = 0; i >= 0 && !s; i = w->prof.v[i].next) {
        const u8 *b;
        size_t bn;
        s = w->prof.v[i].type == PV_DATA && !pv_bytes(&w->prof, i, w->t0, &b, &bn) && eq(b, bn, leaf->der, leaf->der_len);
    }
    if (!s) return ANX_PF_LEAF;
    /* every restricted and soft-restricted key, from both entitlement blobs (the kernel hashed both) */
    roots_of[0] = roots_of[1] = -1;
    trees[0] = &w->cder, trees[1] = &w->cxml;
    if ((x = sb_slot(sb, len, CSSLOT_DER_ENTITLEMENTS, CSMAGIC_EMBEDDED_DER_ENTITLEMENTS, &n)) &&
        (roots_of[0] = der_ents(&w->cder, x + 8, n - 8)) < 0)
        return ANX_PF_ENTITLEMENT;
    if ((x = sb_slot(sb, len, CSSLOT_ENTITLEMENTS, CSMAGIC_EMBEDDED_ENTITLEMENTS, &n)) &&
        ((roots_of[1] = xml_plist(&w->cxml, x + 8, n - 8, 1)) < 0 || w->cxml.v[roots_of[1]].type != PV_DICT))
        return ANX_PF_ENTITLEMENT;
    *hard = *soft = 1;
    for (pass = 0; pass < 2; pass++) {
        const struct ptree *t = trees[pass];
        if (roots_of[pass] < 0) continue;
        for (i = t->v[roots_of[pass]].child; i >= 0 && t->v[i].next >= 0; i = t->v[t->v[i].next].next) {
            int c = ent_class(t->v[i].s, t->v[i].n), pk, ok;
            if (c != ENT_RESTRICTED && c != ENT_EXEMPT && c != ENT_SOFT) continue;
            pk = pv_get_n(&w->prof, ents, t->v[i].s, t->v[i].n);
            ok = pk >= 0 && pv_match(t, t->v[i].next, &w->prof, pk, w->t0, w->t1, 0);
            if (ok) continue;
            if (c != ENT_SOFT && *hard) *key = t->v[i].s, *key_len = t->v[i].n;
            else if (c == ENT_SOFT && *hard && *soft) *key = t->v[i].s, *key_len = t->v[i].n;
            *(c == ENT_SOFT ? soft : hard) = 0;
        }
    }
    return *hard && *soft ? ANX_PF_OK : ANX_PF_ENTITLEMENT;
}

const char *anx_pf_reason(int s) {
    switch (s) {
    case ANX_PF_OK: return "profile allows them";
    case ANX_PF_NOT_ASKED: return "no profile needed";
    case ANX_PF_NONE: return "no embedded.provisionprofile";
    case ANX_PF_CMS: return "profile is not a signed plist";
    case ANX_PF_SIGNATURE: return "profile signature does not verify";
    case ANX_PF_CHAIN: return "profile not signed by Apple's profile signer";
    case ANX_PF_TIME: return "profile signer chain not valid at its signing time";
    case ANX_PF_PLIST: return "profile plist not readable";
    case ANX_PF_NO_APPID: return "profile has no application identifier";
    case ANX_PF_EXPIRED: return "profile expired";
    case ANX_PF_DEVICE: return "profile does not list this machine";
    case ANX_PF_NO_DEVICES: return "profile neither lists devices nor provisions all";
    case ANX_PF_LEAF: return "profile does not list the signing certificate";
    case ANX_PF_ENTITLEMENT: return "profile does not allow";
    }
    return "?";
}

/* ------------------------------------------------------------------------------------------------ the check */

const char *anx_devid_reason(int s) {
    switch (s) {
    case ANX_DV_OK: return "verified";
    case ANX_DV_NO_CMS: return "no CMS signature";
    case ANX_DV_SUPERBLOB: return "signature not of the expected shape";
    case ANX_DV_CMS: return "CMS does not parse";
    case ANX_DV_DIGEST: return "CMS does not sign the CodeDirectory";
    case ANX_DV_AGILITY: return "CodeDirectory not covered by the hash agility attribute";
    case ANX_DV_SIGNATURE: return "CMS signature does not verify";
    case ANX_DV_ALGORITHM: return "key or hash algorithm not checked (only RSA)";
    case ANX_DV_CHAIN: return "not leaf + intermediate + root";
    case ANX_DV_ANCHOR: return "not issued under an Apple root";
    case ANX_DV_LINK: return "certificate link does not verify";
    case ANX_DV_CA: return "issuer is not a CA for certificates";
    case ANX_DV_EXTENSION: return "unknown critical or repeated Apple extension";
    case ANX_DV_POLICY: return "chain flags outside the code signing policy";
    case ANX_DV_KIND: return "Apple chain but neither Developer ID nor Mac App Store";
    case ANX_DV_TEAM: return "team id differs from the certificate's";
    case ANX_DV_ENT_FORMAT: return "entitlements do not parse";
    case ANX_DV_ENT_PLATFORM: return "entitlement for platform code only";
    case ANX_DV_ENT_PROFILE: return "restricted entitlement no provisioning profile allows";
    }
    return "?";
}

size_t anx_refusal_text(char *desc, size_t cap, const char *id, const char *what, const char *key) {
    const char *parts[5] = {"AnathemaAMFI: ", id && id[0] ? id : "(no identifier)", ": ", what ? what : "", key ? key : ""};
    size_t n = 0;
    if (!desc || !cap) return 0;
    for (int i = 0; i < 5; i++)
        for (const char *c = parts[i]; *c && n + 1 < cap; c++) desc[n++] = *c;
    desc[n] = 0;
    return n;
}

int anx_devid_exec_verdict(const struct anx_devid_result *r, int refuse, const char *id, char *desc, size_t cap) {
    char what[96];
    size_t n = 0;
    if (!r || !r->refuse || !refuse) return 0;
    /* "<reason>: <key>" when the check named the key that stopped it */
    for (const char *c = anx_devid_reason(r->status); *c && n + 3 < sizeof what; c++) what[n++] = *c;
    if (r->key[0]) what[n++] = ':', what[n++] = ' ';
    what[n] = 0;
    anx_refusal_text(desc, cap, id, what, r->key);
    return ANX_EPERM;
}

int anx_devid_oom_verdict(const u8 *sb, size_t len, int refuse, const char *id, char *desc, size_t cap) {
    if (!refuse || !anx_devid_cms_names_apple(sb, len)) return 0;
    anx_refusal_text(desc, cap, id, "no memory to verify its CMS signature, which names Apple's certificate extensions", 0);
    return ANX_ENOMEM;
}

static int fin(struct anx_devid_result *o, int s) {
    o->status = s;
    if (s != ANX_DV_OK) o->kind = ANX_DEVID_NONE, o->cs_add = 0, o->category = 0, o->signer_type = 0;
    return s;
}

int anx_devid_check(const u8 *sb, size_t len, const u8 *cd, const struct anx_roots *roots, void *work,
                    struct anx_devid_result *out) {
    return anx_devid_check_profile(sb, len, cd, roots, work, 0, out);
}

int anx_devid_check_profile(const u8 *sb, size_t len, const u8 *cd, const struct anx_roots *roots, void *work,
                            const struct anx_devid_profile *pf, struct anx_devid_result *out) {
    struct work *w = work;
    const u8 *cms, *cd0, *p, *q;
    size_t cms_n, cd0_n, cd_n, keep, ncerts = 0, i;
    struct tlv ci, o, wrap, sd, t, certs, signers, si, sid, dalg, attrs, salg, sig;
    int dh, sh, rsa, cdh, leaf = -1, inter = -1, s;
    const struct anx_cert *root = 0;
    u8 md[64], h[64], cdh_full[64];
    const u8 *msg_digest = 0, *v1 = 0, *v2 = 0;
    size_t msg_digest_len = 0, v1_len = 0, v2_len = 0;
    u64 flags;
    struct ents ents;

    zero(out, sizeof *out);
    out->profile = ANX_PF_NOT_ASKED;
    if (!sb || !cd || !roots || !work) return fin(out, ANX_DV_SUPERBLOB);
    if (!anx_devid_has_cms(sb, len)) return fin(out, ANX_DV_NO_CMS);
    cms = sb_slot(sb, len, CSSLOT_SIGNATURESLOT, CSMAGIC_BLOBWRAPPER, &cms_n);
    cd0 = sb_slot(sb, len, CSSLOT_CODEDIRECTORY, CSMAGIC_CODEDIRECTORY, &cd0_n);
    /* the CodeDirectory the kernel uses must lie inside the superblob, whole */
    len = be32(sb + 4);
    if (!cd0 || cd0_n < 44 || cd < sb || (size_t)(cd - sb) > len - 8 || be32(cd) != CSMAGIC_CODEDIRECTORY) return fin(out, ANX_DV_SUPERBLOB);
    cd_n = be32(cd + 4);
    if (cd_n < 44 || cd_n > len - (size_t)(cd - sb) || !(cdh = cd_hash(cd, &keep))) return fin(out, ANX_DV_SUPERBLOB);

    /* ContentInfo { signedData, [0] SignedData { version, digestAlgorithms, encapContentInfo, [0] certs, signerInfos } } */
    p = cms + 8;
    if (rd_tag(&p, cms + cms_n, &ci, 0x30)) return fin(out, ANX_DV_CMS);
    p = ci.v;
    if (rd_tag(&p, END(ci), &o, 0x06) || !oid_is(&o, OID_SIGNED_DATA, sizeof OID_SIGNED_DATA) ||
        rd_tag(&p, END(ci), &wrap, 0xa0))
        return fin(out, ANX_DV_CMS);
    p = wrap.v;
    if (rd_tag(&p, END(wrap), &sd, 0x30)) return fin(out, ANX_DV_CMS);
    p = sd.v;
    if (rd_tag(&p, END(sd), &t, 0x02) || rd_tag(&p, END(sd), &t, 0x31) || rd_tag(&p, END(sd), &t, 0x30))
        return fin(out, ANX_DV_CMS);
    q = t.v; /* detached: eContentType data, no eContent */
    if (rd_tag(&q, END(t), &o, 0x06) || !oid_is(&o, OID_DATA, sizeof OID_DATA) || q != END(t)) return fin(out, ANX_DV_CMS);
    certs.len = 0;
    certs.v = p;
    for (;;) {
        if (rd(&p, END(sd), &t)) return fin(out, ANX_DV_CMS);
        if (t.tag == 0xa0) certs = t;
        else if (t.tag != 0xa1) break; /* crls are ignored */
    }
    if (t.tag != 0x31 || p != END(sd)) return fin(out, ANX_DV_CMS);
    signers = t;
    p = signers.v;
    if (rd_tag(&p, END(signers), &si, 0x30) || p != END(signers)) return fin(out, ANX_DV_CMS); /* exactly one signer */
    for (q = certs.v; q < END(certs);) {
        if (ncerts == sizeof w->certs / sizeof w->certs[0]) return fin(out, ANX_DV_CHAIN);
        if (cert_parse(&q, END(certs), &w->certs[ncerts])) return fin(out, ANX_DV_EXTENSION);
        ncerts++;
    }

    /* SignerInfo { version, sid, digestAlgorithm, [0] signedAttrs, signatureAlgorithm, signature, ... } */
    p = si.v;
    if (rd_tag(&p, END(si), &t, 0x02) || rd(&p, END(si), &sid) || rd_tag(&p, END(si), &dalg, 0x30) ||
        rd_tag(&p, END(si), &attrs, 0xa0) || rd_tag(&p, END(si), &salg, 0x30) || rd_tag(&p, END(si), &sig, 0x04))
        return fin(out, ANX_DV_CMS);
    dh = alg_hash(&dalg, 0);
    sh = alg_hash(&salg, &rsa);
    if (dh <= 0 || sh < 0 || !rsa) return fin(out, ANX_DV_ALGORITHM);
    if (sh == 0) sh = dh; /* rsaEncryption: the digest algorithm's hash */
    if ((leaf = signer_cert(&sid, w->certs, ncerts)) < 0) return fin(out, ANX_DV_CHAIN);

    /* signed attributes: contentType data, messageDigest, hash agility */
    for (q = attrs.v; q < END(attrs);) {
        const u8 *r;
        struct tlv a, vals, val;
        if (rd_tag(&q, END(attrs), &a, 0x30)) return fin(out, ANX_DV_CMS);
        r = a.v;
        if (rd_tag(&r, END(a), &o, 0x06) || rd_tag(&r, END(a), &vals, 0x31)) return fin(out, ANX_DV_CMS);
        r = vals.v;
        if (rd(&r, END(vals), &val)) return fin(out, ANX_DV_CMS);
        if (oid_is(&o, OID_CONTENT_TYPE, sizeof OID_CONTENT_TYPE)) {
            if (!oid_is(&val, OID_DATA, sizeof OID_DATA)) return fin(out, ANX_DV_CMS);
        } else if (oid_is(&o, OID_MESSAGE_DIGEST, sizeof OID_MESSAGE_DIGEST)) {
            if (val.tag != 0x04 || msg_digest) return fin(out, ANX_DV_CMS);
            msg_digest = val.v, msg_digest_len = val.len;
        } else if (o.len == sizeof OID_APPLE + 2 && eq(o.v, sizeof OID_APPLE, OID_APPLE, sizeof OID_APPLE)) {
            if (eq(o.v + sizeof OID_APPLE, 2, ATTR_AGILITY_V1, 2)) {
                if (val.tag != 0x04 || v1) return fin(out, ANX_DV_CMS);
                v1 = val.v, v1_len = val.len;
            } else if (eq(o.v + sizeof OID_APPLE, 2, ATTR_AGILITY_V2, 2)) {
                if (v2) return fin(out, ANX_DV_CMS);
                v2 = vals.v, v2_len = vals.len;
            }
        }
    }
    if (!msg_digest) return fin(out, ANX_DV_CMS);
    /* the CMS signs the first CodeDirectory */
    if (msg_digest_len != hash_len(dh) || !eq(msg_digest, msg_digest_len, md, hash(dh, cd0, cd0_n, md)))
        return fin(out, ANX_DV_DIGEST);
    /* and the CodeDirectory the kernel uses is that one, or named by the hash agility attribute */
    if (cd != cd0) {
        int ok = 0;
        hash(cdh, cd, cd_n, cdh_full);
        if (v2) {
            const u8 *r = v2;
            while (!ok && r < v2 + v2_len) {
                struct tlv e, ho, hd;
                const u8 *x;
                /* SEQUENCE { hash OID, OCTET STRING digest } */
                if (rd_tag(&r, v2 + v2_len, &e, 0x30)) return fin(out, ANX_DV_CMS);
                x = e.v;
                if (rd_tag(&x, END(e), &ho, 0x06) || rd_tag(&x, END(e), &hd, 0x04)) return fin(out, ANX_DV_CMS);
                {
                    struct tlv alg = {0x30, ho.start, ho.start, ho.size, ho.size}; /* read as an AlgorithmIdentifier */
                    ho = alg;
                }
                if (alg_hash(&ho, 0) == cdh && hd.len >= keep && eq(hd.v, keep, cdh_full, keep)) ok = 1;
            }
        }
        if (!ok && v1) ok = agility_v1_has(v1, v1_len, cdh_full);
        if (!ok) return fin(out, ANX_DV_AGILITY);
    }
    /* the signature is over the DER of the attributes as a SET (tag 0x31 instead of [0]) */
    if (attrs.size > ATTRS_MAX || attrs.v - attrs.start > 6 || attrs.start[1] == 0x80) return fin(out, ANX_DV_CMS);
    cpy(w->attrs, attrs.start, attrs.size);
    w->attrs[0] = 0x31;
    hash(sh, w->attrs, attrs.size, h);
    if (!w->certs[leaf].rsa) return fin(out, ANX_DV_ALGORITHM);
    if (!anx_rsa_verify(w->certs[leaf].n, w->certs[leaf].n_len, w->certs[leaf].e, sig.v, sig.len, sh, h, work))
        return fin(out, ANX_DV_SIGNATURE);

    /* the chain: leaf, one intermediate from the CMS, a built-in root (by name and key id; the CMS's own copy of a root
     * is never what counts) */
    for (i = 0; i < ncerts && inter < 0; i++)
        if ((int)i != leaf && eq(w->certs[i].subject, w->certs[i].subject_len, w->certs[leaf].issuer, w->certs[leaf].issuer_len))
            inter = (int)i;
    if (inter < 0) return fin(out, ANX_DV_CHAIN);
    for (i = 0; i < (size_t)roots->count; i++)
        if (eq(roots->cert[i].subject, roots->cert[i].subject_len, w->certs[leaf].issuer, w->certs[leaf].issuer_len))
            return fin(out, ANX_DV_CHAIN); /* leaf straight under a root: a path of 2 */
    if (eq(w->certs[inter].subject, w->certs[inter].subject_len, w->certs[inter].issuer, w->certs[inter].issuer_len))
        return fin(out, ANX_DV_CHAIN);
    for (i = 0; i < (size_t)roots->count && !root; i++)
        if (eq(roots->cert[i].subject, roots->cert[i].subject_len, w->certs[inter].issuer, w->certs[inter].issuer_len))
            root = &roots->cert[i];
    if (!root) return fin(out, ANX_DV_ANCHOR);
    if (!link_ok(&w->certs[leaf], &w->certs[inter], work, &s)) return fin(out, s);
    if (!link_ok(&w->certs[inter], root, work, &s)) return fin(out, s);
    if ((root->path_len >= 0 && root->path_len < 1)) return fin(out, ANX_DV_CA);

    flags = cert_flags(&w->certs[leaf], 0) & cert_flags(&w->certs[inter], 1) & APPLE_ROOT_FLAGS;
    out->chain_flags = flags;
    if (!(flags & POLICY_MASK) || (flags & ~cert_flags(&w->certs[leaf], 0))) return fin(out, ANX_DV_POLICY);
    if (flags & FLAG_MAC_PLATFORM) { /* Apple's own: an OS's programs are the trust cache's business here */
        out->apple_tool = cd[CD_PLATFORM] == 0;
        return fin(out, ANX_DV_KIND);
    }
    if (flags & FLAG_MAC_APP_STORE) out->kind = ANX_DEVID_APP_STORE;
    else if (flags & FLAG_DEVELOPER_ID) out->kind = ANX_DEVID_DEVELOPER_ID;
    else return fin(out, ANX_DV_KIND);

    /* the leaf's OU is the team; a CodeDirectory that names one must name that one */
    if (w->certs[leaf].ou && w->certs[leaf].ou_len < sizeof out->team) {
        cpy((u8 *)out->team, w->certs[leaf].ou, w->certs[leaf].ou_len);
        out->team[w->certs[leaf].ou_len] = 0;
    }
    if (be32(cd + 8) >= 0x20200 && cd_n >= 0x34 && be32(cd + 0x30)) {
        size_t at = be32(cd + 0x30), e = at;
        if (at >= cd_n) return fin(out, ANX_DV_SUPERBLOB);
        while (e < cd_n && cd[e]) e++;
        if (e == cd_n) return fin(out, ANX_DV_SUPERBLOB);
        if (!w->certs[leaf].ou || !eq(cd + at, e - at, w->certs[leaf].ou, w->certs[leaf].ou_len)) return fin(out, ANX_DV_TEAM);
    }

    /* entitlements (the kernel checked both blobs against the CodeDirectory's special slots) */
    zero(&ents, sizeof ents);
    {
        size_t n;
        const u8 *x = sb_slot(sb, len, CSSLOT_DER_ENTITLEMENTS, CSMAGIC_EMBEDDED_DER_ENTITLEMENTS, &n);
        if (x && ents_der(&ents, x + 8, n - 8)) return fin(out, ANX_DV_ENT_FORMAT);
        x = sb_slot(sb, len, CSSLOT_ENTITLEMENTS, CSMAGIC_EMBEDDED_ENTITLEMENTS, &n);
        if (x && ents_xml(&ents, &w->cxml, x + 8, n - 8)) return fin(out, ANX_DV_ENT_FORMAT);
    }
    s = out->kind == ANX_DEVID_APP_STORE ? ents.worst_mas : ents.worst_dev;
    /* Developer ID: platform-only keys no profile allows, so a Mac refuses the exec (spec 15, 2 and 3) */
    if (out->kind == ANX_DEVID_DEVELOPER_ID && s == ANX_DV_ENT_PLATFORM) out->refuse = 1;
    /* Developer ID with restricted or soft-restricted keys: what the bundle's profile allows (spec 15, 5) */
    if (out->kind == ANX_DEVID_DEVELOPER_ID && s == ANX_DV_ENT_PROFILE) {
        int hard, soft;
        out->want_profile = 1;
        if (pf) {
            out->profile = profile_eval(pf, roots, w, &w->certs[leaf], sb, len, &hard, &soft, &ents.key, &ents.key_len);
            if (!ents.hard || hard) {
                /* restricted keys allowed (or none): it runs with its entitlements; validated only if all are allowed.
                 * CS_KILL and CS_RESTRICT as for any restricted key (spec 13, 3.1); shouldUnrestrict is never given */
                out->cs_add = ANX_DV_CS_SIGNED | ents.cs_mas |
                              (hard && soft ? ANX_DV_CS_ENTITLEMENTS_VALIDATED | ANX_DV_CS_KILL : 0);
                out->category = ANX_DV_CATEGORY_DEVELOPER_ID;
                if (out->profile == ANX_PF_ENTITLEMENT && ents.key) {
                    size_t kn = ents.key_len < sizeof out->key - 1 ? ents.key_len : sizeof out->key - 1;
                    cpy((u8 *)out->key, ents.key, kn);
                    out->key[kn] = 0;
                }
                return fin(out, ANX_DV_OK);
            }
            out->refuse = 1;
        }
    }
    if (s != ANX_DV_OK) {
        size_t kn = ents.key_len < sizeof out->key - 1 ? ents.key_len : sizeof out->key - 1;
        if (ents.key) cpy((u8 *)out->key, ents.key, kn);
        out->key[kn] = 0;
        return fin(out, s);
    }
    out->cs_add = ANX_DV_CS_SIGNED | (out->kind == ANX_DEVID_APP_STORE ? ents.cs_mas : ents.cs_dev);
    out->category = out->kind == ANX_DEVID_APP_STORE ? ANX_DV_CATEGORY_APP_STORE : ANX_DV_CATEGORY_DEVELOPER_ID;
    out->signer_type = out->kind == ANX_DEVID_APP_STORE ? ANX_DV_SIGNER_TYPE_MAC_APP_STORE : 0;
    return fin(out, ANX_DV_OK);
}

/* ------------------------------------------------------------------------------------------------ platform-only keys */

int anx_devid_has_ents(const u8 *sb, size_t len) {
    u32 count, i;
    if (!sb || len < 12 || be32(sb) != CSMAGIC_EMBEDDED_SIGNATURE || be32(sb + 4) > len || be32(sb + 4) < 12) return 0;
    len = be32(sb + 4);
    count = be32(sb + 8);
    if (count > (len - 12) / 8) return 0;
    for (i = 0; i < count; i++) {
        u32 t = be32(sb + 12 + (size_t)i * 8);
        if (t == CSSLOT_ENTITLEMENTS || t == CSSLOT_DER_ENTITLEMENTS) return 1;
    }
    return 0;
}

/* Every entitlement blob of the superblob is read, not just the first of each kind: sb_slot stops at the first entry of
 * a slot, so a signature with two (the first of the wrong kind) could show the kernel one blob and this check another.
 * Whatever the kernel would take as an entitlements blob (its slot and magic) is judged; a blob that does not parse is
 * refused as it is on a Mac ("failed parsing DER entitlements"). The XML and the DER copy are both judged because both
 * have readers here: the kernel's own queries take the XML one, csops hands programs the DER one. codesign writes both
 * alike, or, before mid-2020, the XML one alone. */
int anx_ents_check(const u8 *sb, size_t len, void *work, char key[64]) {
    struct work *w = work;
    struct ents ents;
    u32 count, i;
    if (key) key[0] = 0;
    if (!sb || !work || !key || len < 12 || be32(sb) != CSMAGIC_EMBEDDED_SIGNATURE || be32(sb + 4) > len ||
        be32(sb + 4) < 12)
        return ANX_DV_SUPERBLOB;
    len = be32(sb + 4);
    count = be32(sb + 8);
    if (count > (len - 12) / 8) return ANX_DV_SUPERBLOB;
    zero(&ents, sizeof ents);
    for (i = 0; i < count; i++) {
        const u8 *e = sb + 12 + (size_t)i * 8;
        u32 t = be32(e), off = be32(e + 4), m, bl;
        if (t != CSSLOT_ENTITLEMENTS && t != CSSLOT_DER_ENTITLEMENTS) continue;
        if (off > len - 8) return ANX_DV_SUPERBLOB;
        m = be32(sb + off), bl = be32(sb + off + 4);
        if (m != (t == CSSLOT_ENTITLEMENTS ? CSMAGIC_EMBEDDED_ENTITLEMENTS : CSMAGIC_EMBEDDED_DER_ENTITLEMENTS)) continue;
        if (bl < 8 || bl > len - off) return ANX_DV_SUPERBLOB;
        if (bl == 8 && t == CSSLOT_ENTITLEMENTS) continue; /* an empty XML blob declares nothing; a Mac refuses an empty DER one */
        if (t == CSSLOT_DER_ENTITLEMENTS ? ents_der(&ents, sb + off + 8, bl - 8)
                                         : ents_xml(&ents, &w->cxml, sb + off + 8, bl - 8))
            return ANX_DV_ENT_FORMAT;
    }
    if (!ents.platform && !ents.hard) return ANX_DV_OK; /* only keys a Mac lets any program claim */
    /* ent_key names a platform-only key in preference to any other, and a restricted one before a soft-restricted one */
    if (ents.key) {
        size_t kn = ents.key_len < 63 ? ents.key_len : 63;
        cpy((u8 *)key, ents.key, kn);
        key[kn] = 0;
    }
    return ents.platform ? ANX_DV_ENT_PLATFORM : ANX_DV_ENT_PROFILE;
}
