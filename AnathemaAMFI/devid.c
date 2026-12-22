/* AnathemaAMFI's offline Developer ID / Mac App Store check (see devid.h). No libc, no kernel calls. */
#include "devid.h"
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

struct work {
    u32 n[LIMBS], r2[LIMBS], a[LIMBS], x[LIMBS], y[LIMBS], t[LIMBS + 2];
    u8 em[LIMBS * 4];
    u8 attrs[ATTRS_MAX];
    struct anx_cert certs[8];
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
#define FLAG_MAC_PLATFORM 0x100000ull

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
    if (rd_tag(&r, END(tbs), &t, 0x30)) return bad(c); /* validity: not checked, as CoreTrust does not */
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
                    case 0x0f: /* keyUsage: bit 5 keyCertSign */
                        if (rd_tag(&z, END(val), &in, 0x03)) return bad(c);
                        c->key_cert_sign = in.len >= 2 && (in.v[1] & 0x04);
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
                if (i >= 0) {
                    if (seen[i]++) return bad(c); /* only one copy of each Apple extension */
                    c->flags |= APPLE_EXT[i].flags;
                    c->apple_ext = 1;
                    continue;
                }
                if (i == -1) {
                    c->apple_ext = 1; /* an Apple extension without flags of its own (e.g. 6.2.x of another CA) */
                    if (critical) unknown_critical = 1;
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
    uint32_t cs_dev, cs_mas;
    const u8 *key;
    size_t key_len;
};

static void ent_key(struct ents *s, const u8 *k, size_t n, int value_true) {
    int c = ent_class(k, n);
    if (c == ENT_PLATFORM || c == ENT_RESTRICTED || c == ENT_SOFT || c == ENT_EXEMPT) {
        int st = c == ENT_PLATFORM ? ANX_DV_ENT_PLATFORM : ANX_DV_ENT_PROFILE;
        if (s->worst_dev == ANX_DV_OK || (st == ANX_DV_ENT_PLATFORM && s->worst_dev != ANX_DV_ENT_PLATFORM)) {
            s->worst_dev = st;
            s->key = k, s->key_len = n;
        }
        if (c == ENT_PLATFORM && s->worst_mas == ANX_DV_OK) s->worst_mas = st;
        /* restricted keys kill on invalidation; those outside the exemptions also restrict (spec 13, 3.1). The
         * soft-restricted ones are taken as exempt: spec 13 names no CS_RESTRICT for them */
        s->cs_mas |= ANX_DV_CS_KILL | (c == ENT_RESTRICTED ? ANX_DV_CS_RESTRICT : 0);
    }
    if (c == ENT_SANDBOX) s->cs_dev |= ANX_DV_CS_KILL, s->cs_mas |= ANX_DV_CS_KILL;
    if (value_true && is(k, n, "get-task-allow")) s->cs_dev |= ANX_DV_CS_GET_TASK_ALLOW, s->cs_mas |= ANX_DV_CS_GET_TASK_ALLOW;
}

/* DER entitlements: [APPLICATION 16] { INTEGER 1, [CONTEXT 16] { SEQUENCE { UTF8String key, value } ... } } */
static int ents_der(struct ents *s, const u8 *d, size_t n) {
    const u8 *p = d, *q;
    struct tlv app, ver, dict, kv, k, v;
    if (rd_tag(&p, d + n, &app, 0x70)) return -1;
    p = app.v;
    if (rd_tag(&p, END(app), &ver, 0x02) || rd_tag(&p, END(app), &dict, 0xb0)) return -1;
    for (q = dict.v; q < END(dict);) {
        const u8 *r;
        if (rd_tag(&q, END(dict), &kv, 0x30)) return -1;
        r = kv.v;
        if (rd_tag(&r, END(kv), &k, 0x0c) || rd(&r, END(kv), &v)) return -1;
        ent_key(s, k.v, k.len, v.tag == 0x01 && v.len == 1 && v.v[0] != 0);
    }
    return 0;
}

/* XML entitlements: the keys of the top-level <dict> (nested dicts and arrays are skipped by depth) */
static int ents_xml(struct ents *s, const u8 *x, size_t n) {
    size_t i = 0;
    int depth = 0, seen = 0;
    while (i < n) {
        size_t j;
        if (x[i] != '<') { i++; continue; }
        for (j = i; j < n && x[j] != '>'; j++) {}
        if (j == n) return -1;
        if (is(x + i, j + 1 - i, "<dict>") || is(x + i, j + 1 - i, "<array>")) depth++, seen = 1;
        else if (is(x + i, j + 1 - i, "<dict/>") && depth == 0) seen = 1;
        else if (is(x + i, j + 1 - i, "</dict>") || is(x + i, j + 1 - i, "</array>")) {
            if (--depth < 0) return -1;
        } else if (is(x + i, j + 1 - i, "<key>")) {
            size_t ks = j + 1, ke = ks, m;
            while (ke < n && x[ke] != '<') ke++;
            if (ke + 6 > n || !eq(x + ke, 6, (const u8 *)"</key>", 6)) return -1;
            if (depth == 1) {
                for (m = ke + 6; m < n && (x[m] == ' ' || x[m] == '\n' || x[m] == '\t' || x[m] == '\r'); m++) {}
                ent_key(s, x + ks, ke - ks, m + 7 <= n && eq(x + m, 7, (const u8 *)"<true/>", 7));
            }
            j = ke + 5;
        }
        i = j + 1;
    }
    return depth == 0 && seen ? 0 : -1;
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
    case ANX_DV_ENT_PROFILE: return "restricted entitlement needs a provisioning profile (not checked)";
    }
    return "?";
}

static int fin(struct anx_devid_result *o, int s) {
    o->status = s;
    if (s != ANX_DV_OK) o->kind = ANX_DEVID_NONE, o->cs_add = 0, o->category = 0, o->signer_type = 0;
    return s;
}

int anx_devid_check(const u8 *sb, size_t len, const u8 *cd, const struct anx_roots *roots, void *work,
                    struct anx_devid_result *out) {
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
    for (i = 0; i < ncerts && leaf < 0; i++) {
        const struct anx_cert *c = &w->certs[i];
        if (sid.tag == 0x30) {
            const u8 *r = sid.v;
            struct tlv iss, ser;
            if (rd_tag(&r, END(sid), &iss, 0x30) || rd_tag(&r, END(sid), &ser, 0x02)) return fin(out, ANX_DV_CMS);
            if (eq(iss.start, iss.size, c->issuer, c->issuer_len) && eq(ser.v, ser.len, c->serial, c->serial_len)) leaf = (int)i;
        } else if (sid.tag == 0x80 && c->skid && eq(sid.v, sid.len, c->skid, c->skid_len))
            leaf = (int)i;
    }
    if (leaf < 0) return fin(out, ANX_DV_CHAIN);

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
    if (flags & FLAG_MAC_PLATFORM) return fin(out, ANX_DV_KIND); /* Apple's own: the trust cache's business here */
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
        if (x && ents_xml(&ents, x + 8, n - 8)) return fin(out, ANX_DV_ENT_FORMAT);
    }
    s = out->kind == ANX_DEVID_APP_STORE ? ents.worst_mas : ents.worst_dev;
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
