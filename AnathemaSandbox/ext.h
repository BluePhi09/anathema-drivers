/* AnathemaSandbox: sandbox extensions (sec-cleanroom spec/14 §3): the token a process is issued (call 5), its HMAC-SHA256
 * signature under a key made fresh at every boot, consuming it into the process's extension set (call 6), releasing it
 * (call 7), and the extension filters that test the set (§3.4). Written from the spec and FIPS 180-4 / RFC 2104; no
 * Apple code. No kernel calls except the includer's anx_mem_alloc(size) (zeroed, may be NULL) / anx_mem_free(p, size),
 * so tests/ext_test.c runs it on the host. The caller holds the process table's lock around the set functions. */
#ifndef ANX_EXT_H
#define ANX_EXT_H
#include <stdint.h>
#include <stddef.h>

/* ---- SHA-256 (FIPS 180-4) and HMAC (RFC 2104) ---- */
struct anx_sha {
    uint32_t h[8];
    uint64_t n; /* bytes so far */
    uint8_t buf[64];
};
static inline uint32_t anx_ror(uint32_t x, int r) { return x >> r | x << (32 - r); }
static inline void anx_sha_block(struct anx_sha *s, const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2 };
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = anx_ror(w[i - 15], 7) ^ anx_ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = anx_ror(w[i - 2], 17) ^ anx_ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (int i = 0; i < 8; i++) v[i] = s->h[i];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (anx_ror(v[4], 6) ^ anx_ror(v[4], 11) ^ anx_ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        uint32_t t2 = (anx_ror(v[0], 2) ^ anx_ror(v[0], 13) ^ anx_ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        for (int j = 7; j > 0; j--) v[j] = v[j - 1];
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) s->h[i] += v[i];
}
static inline void anx_sha_init(struct anx_sha *s) {
    static const uint32_t h0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    for (int i = 0; i < 8; i++) s->h[i] = h0[i];
    s->n = 0;
}
static inline void anx_sha_update(struct anx_sha *s, const void *d, size_t len) {
    const uint8_t *p = d;
    while (len--) {
        s->buf[s->n++ % 64] = *p++;
        if (!(s->n % 64)) anx_sha_block(s, s->buf);
    }
}
static inline void anx_sha_final(struct anx_sha *s, uint8_t out[32]) {
    uint64_t bits = s->n * 8;
    uint8_t one = 0x80, zero = 0, l[8];
    anx_sha_update(s, &one, 1);
    while (s->n % 64 != 56) anx_sha_update(s, &zero, 1);
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    anx_sha_update(s, l, 8);
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}
#define ANX_EXT_KEY 64 /* the per-boot secret: 64 bytes, one SHA-256 block, so it is used as is (RFC 2104) */
static inline void anx_hmac(const uint8_t key[ANX_EXT_KEY], const void *m, size_t ml, uint8_t out[32]) {
    uint8_t pad[64], in[32];
    struct anx_sha s;
    for (int i = 0; i < 64; i++) pad[i] = key[i] ^ 0x36;
    anx_sha_init(&s);
    anx_sha_update(&s, pad, 64);
    anx_sha_update(&s, m, ml);
    anx_sha_final(&s, in);
    for (int i = 0; i < 64; i++) pad[i] = key[i] ^ 0x5c;
    anx_sha_init(&s);
    anx_sha_update(&s, pad, 64);
    anx_sha_update(&s, in, 32);
    anx_sha_final(&s, out);
}

/* ---- issue (call 5) ---- */
#define ANX_EXT_FILE 0
#define ANX_EXT_MACH 1
#define ANX_EXT_IOKIT 2
#define ANX_EXT_GENERIC 3
#define ANX_XI_RW 0x2         /* the access the issuer's own check is asked for: read-write, else read */
#define ANX_XI_PREFIX 0x4     /* non-file classes only (correction in spec/14 §3.1) */
#define ANX_XI_LITERAL 0x8    /* file only */
#define ANX_XI_NOSC 0x40      /* no storage class */
#define ANX_XI_INTENT 0x4000  /* user intent: needs binding and com.apple.private.security.storage-exempt */
#define ANX_XI_LEARN 0x8000   /* access learning: needs com.apple.private.security.access-learning */
#define ANX_XI_PID 0x10000    /* bind to the pid at +0x28 */
#define ANX_XI_PIDVER 0x20000 /* also to its pid version at +0x30 */
/* the bits spec/14 §3.1 and spec/03 name (0-6, 14-17); anything else is EINVAL */
#define ANX_XI_KNOWN 0x3c07fu
#define ANX_XT_PID 0x1000     /* in the token: pid-bound */
#define ANX_XT_PIDVER 0x2000  /* pidversion-bound */
#define ANX_TOKEN_MAX 0x3ff0
#define ANX_EXT_CLASS_MAX 0xff

/* type and flags of an issue request: 0, EINVAL (22) or ENOTSUP (45) */
static inline int anx_ext_issue_check(uint64_t type, uint64_t flags) {
    if (type > 6) return 22;
    if (type > ANX_EXT_GENERIC) return 22; /* 4-6 pass the range check but are not issued kinds */
    if (flags & ~(uint64_t)ANX_XI_KNOWN) return 22;
    if ((flags & ANX_XI_PREFIX) && type == ANX_EXT_FILE) return 45;
    if ((flags & ANX_XI_LITERAL) && type != ANX_EXT_FILE) return 45;
    if ((flags & ANX_XI_PIDVER) && !(flags & ANX_XI_PID)) return 22;
    return 0;
}
/* the flags field the token carries: the issue flags without the bind requests, with the bound bits */
static inline uint32_t anx_ext_token_flags(uint64_t flags) {
    uint32_t t = (uint32_t)flags & ~(uint32_t)(ANX_XI_PID | ANX_XI_PIDVER);
    if (flags & ANX_XI_PID) t |= ANX_XT_PID;
    if (flags & ANX_XI_PIDVER) t |= ANX_XT_PIDVER;
    return t;
}

static inline size_t anx_xhex(char *o, uint64_t v, int digits) {
    static const char x[] = "0123456789abcdef";
    for (int i = digits - 1; i >= 0; i--, v >>= 4) o[i] = x[v & 15];
    return (size_t)digits;
}

/* §3.2: <sig:64 hex>;<type:2>;<flags:8>;<pid:8>;<pidversion:8>;<class length:16>;<class>[;<data>] into out (cap
 * bytes, NUL-terminated); data NULL: no data field. Its length, 0 when it does not fit in cap or ANX_TOKEN_MAX. */
static inline size_t anx_token_make(const uint8_t key[ANX_EXT_KEY], char *out, size_t cap, int type, uint32_t tflags,
                             uint32_t pid, uint32_t pidver, const char *cls, size_t cl, const char *data, size_t dl) {
    size_t need = 0x70 + cl + (data ? 1 + dl : 0);
    if (need + 1 > cap || need + 1 > ANX_TOKEN_MAX) return 0;
    char *o = out + 0x40;
    *o++ = ';';
    o += anx_xhex(o, (uint64_t)type, 2), *o++ = ';';
    o += anx_xhex(o, tflags, 8), *o++ = ';';
    o += anx_xhex(o, pid, 8), *o++ = ';';
    o += anx_xhex(o, pidver, 8), *o++ = ';';
    o += anx_xhex(o, cl, 16), *o++ = ';';
    for (size_t i = 0; i < cl; i++) *o++ = cls[i];
    if (data) {
        *o++ = ';';
        for (size_t i = 0; i < dl; i++) *o++ = data[i];
    }
    *o = 0;
    uint8_t sig[32];
    anx_hmac(key, out + 0x40, need - 0x40, sig);
    for (int i = 0; i < 32; i++) anx_xhex(out + 2 * i, sig[i], 2);
    return need;
}

static inline int anx_unhex(const char *s, int digits, uint64_t *v) {
    *v = 0;
    for (int i = 0; i < digits; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        *v = *v << 4 | (uint64_t)d;
    }
    return 0;
}

struct anx_token {
    int type;
    uint32_t flags, pid, pidver;
    const char *cls, *data; /* into the token; data NULL: none */
    uint32_t cl, dl;
    uint8_t sig[32];
};

/* §3.3: a token of n bytes (no NUL needed) checked and split: 0, or EINVAL (22) for any malformed field or a signature
 * that is not this key's over the rest. The comparison does not stop at the first differing byte. */
static inline int anx_token_parse(const uint8_t key[ANX_EXT_KEY], const char *t, size_t n, struct anx_token *o) {
    uint64_t v, cl;
    if (n < 0x70 || n >= ANX_TOKEN_MAX) return 22;
    for (int i = 0; i < 32; i++) {
        if (anx_unhex(t + 2 * i, 2, &v)) return 22;
        o->sig[i] = (uint8_t)v;
    }
    if (t[0x40] != ';' || t[0x43] != ';' || t[0x4c] != ';' || t[0x55] != ';' || t[0x5e] != ';' || t[0x6f] != ';') return 22;
    if (anx_unhex(t + 0x41, 2, &v) || v > ANX_EXT_GENERIC) return 22;
    o->type = (int)v;
    if (anx_unhex(t + 0x44, 8, &v)) return 22;
    o->flags = (uint32_t)v;
    if (anx_unhex(t + 0x4d, 8, &v)) return 22;
    o->pid = (uint32_t)v;
    if (anx_unhex(t + 0x56, 8, &v)) return 22;
    o->pidver = (uint32_t)v;
    if (anx_unhex(t + 0x5f, 16, &cl) || !cl || cl > ANX_EXT_CLASS_MAX || 0x70 + cl > n) return 22;
    o->cls = t + 0x70, o->cl = (uint32_t)cl;
    for (uint32_t i = 0; i < o->cl; i++)
        if (!o->cls[i]) return 22;
    size_t at = 0x70 + cl;
    o->data = 0, o->dl = 0;
    if (at < n) {
        if (t[at] != ';') return 22;
        o->data = t + at + 1, o->dl = (uint32_t)(n - at - 1);
        for (uint32_t i = 0; i < o->dl; i++)
            if (!o->data[i]) return 22;
    }
    if (o->type == ANX_EXT_FILE && (!o->data || !o->dl || o->data[0] != '/')) return 22;
    uint8_t sig[32], d = 0;
    anx_hmac(key, t + 0x40, n - 0x40, sig);
    for (int i = 0; i < 32; i++) d |= sig[i] ^ o->sig[i];
    return d ? 22 : 0;
}

/* binding (§3.3): 0, or EPERM (1) when a bound token is consumed by another process */
static inline int anx_token_bound_ok(const struct anx_token *k, uint32_t pid, uint32_t pidver) {
    if ((k->flags & ANX_XT_PID) && k->pid != pid) return 1;
    if ((k->flags & ANX_XT_PIDVER) && k->pidver != pidver) return 1;
    return 0;
}

/* ---- a process's extension set (§3.3) ---- */
struct anx_ext {
    struct anx_ext *next;
    uint64_t handle;
    int refs;
    int type;
    uint32_t flags; /* the token's */
    uint8_t sig[32];
    uint32_t cl, dl; /* s = class, NUL, data (a file's path folded as subject paths are), NUL */
    char s[];
};
struct anx_exts {
    struct anx_ext *head;
    uint64_t last_handle; /* handles count up per set; 0 is never one */
};
static inline const char *anx_ext_data(const struct anx_ext *e) { return e->s + e->cl + 1; }
static inline size_t anx_ext_size(uint32_t cl, uint32_t dl) { return sizeof(struct anx_ext) + cl + dl + 2; }

static inline int anx_ext_eq(const char *a, uint32_t al, const char *b, uint32_t bl) {
    if (al != bl) return 0;
    for (uint32_t i = 0; i < al; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* installs an extension; one of the same type, class, target and match kind gains a reference and keeps its handle.
 * The handle, 0 when out of memory. */
static inline uint64_t anx_ext_add(struct anx_exts *x, int type, uint32_t flags, const uint8_t sig[32], const char *cls,
                            uint32_t cl, const char *data, uint32_t dl) {
    const uint32_t kind = ANX_XI_PREFIX | ANX_XI_LITERAL;
    for (struct anx_ext *e = x->head; e; e = e->next)
        if (e->type == type && (e->flags & kind) == (flags & kind) && anx_ext_eq(e->s, e->cl, cls, cl) &&
            anx_ext_eq(anx_ext_data(e), e->dl, data, dl)) {
            e->refs++;
            return e->handle;
        }
    struct anx_ext *e = anx_mem_alloc(anx_ext_size(cl, dl));
    if (!e) return 0;
    e->handle = ++x->last_handle;
    e->refs = 1, e->type = type, e->flags = flags, e->cl = cl, e->dl = dl;
    for (int i = 0; i < 32; i++) e->sig[i] = sig[i];
    for (uint32_t i = 0; i < cl; i++) e->s[i] = cls[i];
    for (uint32_t i = 0; i < dl; i++) e->s[cl + 1 + i] = data[i];
    e->next = x->head;
    x->head = e;
    return e->handle;
}

/* §3.5: drops one reference of the extension named by handle (non-zero), else by signature, else by (folded) file path;
 * *last = 1 when that was the last. 0, EINVAL (none named) or ENOENT (no such extension). */
static inline int anx_ext_release(struct anx_exts *x, uint64_t handle, const uint8_t *sig, const char *path, uint32_t pl,
                           int *last) {
    if (last) *last = 0;
    if (!handle && !sig && !path) return 22;
    for (struct anx_ext **at = &x->head; *at; at = &(*at)->next) {
        struct anx_ext *e = *at;
        int hit;
        if (handle) hit = e->handle == handle;
        else if (sig) {
            hit = 1;
            for (int i = 0; i < 32; i++) hit &= e->sig[i] == sig[i];
        } else hit = e->type == ANX_EXT_FILE && anx_ext_eq(anx_ext_data(e), e->dl, path, pl);
        if (!hit) continue;
        if (--e->refs) return 0;
        *at = e->next;
        anx_mem_free(e, anx_ext_size(e->cl, e->dl));
        if (last) *last = 1;
        return 0;
    }
    return 2;
}

static inline void anx_ext_free_all(struct anx_exts *x) {
    while (x->head) {
        struct anx_ext *e = x->head;
        x->head = e->next;
        anx_mem_free(e, anx_ext_size(e->cl, e->dl));
    }
}

/* a fork child gets its own copy of the parent's set (same handles); -1: no memory (dst then holds what was copied) */
static inline int anx_ext_copy(struct anx_exts *dst, const struct anx_exts *src) {
    struct anx_ext **tail = &dst->head;
    while (*tail) tail = &(*tail)->next;
    for (const struct anx_ext *e = src->head; e; e = e->next) {
        struct anx_ext *c = anx_mem_alloc(anx_ext_size(e->cl, e->dl));
        if (!c) return -1;
        size_t sz = anx_ext_size(e->cl, e->dl);
        for (size_t i = 0; i < sz; i++) ((uint8_t *)c)[i] = ((const uint8_t *)e)[i];
        c->next = 0;
        *tail = c, tail = &c->next;
    }
    if (src->last_handle > dst->last_handle) dst->last_handle = src->last_handle;
    return 0;
}

/* §3.4: does a file extension on path ep (el bytes) cover subject path s? Its subtree ('/' after it), itself, and the
 * atomic-save temp files beside it (".sb-" and 8 more characters after it); "/" covers everything. A literal one only
 * itself. */
static inline int anx_ext_file_covers(const char *ep, uint32_t el, int literal, const char *s, uint32_t sl) {
    while (el > 1 && ep[el - 1] == '/') el--;
    if (literal) return anx_ext_eq(ep, el, s, sl);
    if (el == 1 && ep[0] == '/') return sl > 0 && s[0] == '/';
    if (el > sl) return 0;
    for (uint32_t i = 0; i < el; i++)
        if (ep[i] != s[i]) return 0;
    if (el == sl || s[el] == '/') return 1;
    return sl - el >= 12 && s[el] == '.' && s[el + 1] == 's' && s[el + 2] == 'b' && s[el + 3] == '-';
}

/* filter 0x17 (extension, class cls): a file subject (path s) is tested against the class's file extensions; a name
 * subject against extensions of type `type`: exactly, or by prefix when issued with the prefix flag. No subject at all
 * (s NULL): an extension of the class that carries no target. */
static inline int anx_ext_match(const struct anx_exts *x, const char *cls, uint32_t cl, int type, const char *s, uint32_t sl) {
    for (const struct anx_ext *e = x->head; e; e = e->next) {
        if (!anx_ext_eq(e->s, e->cl, cls, cl)) continue;
        const char *d = anx_ext_data(e);
        if (!s) {
            if (!e->dl) return 1;
            continue;
        }
        if (e->type != type) continue;
        if (type == ANX_EXT_FILE) {
            if (anx_ext_file_covers(d, e->dl, !!(e->flags & ANX_XI_LITERAL), s, sl)) return 1;
        } else if ((e->flags & ANX_XI_PREFIX) ? e->dl <= sl && anx_ext_eq(d, e->dl, s, e->dl) : anx_ext_eq(d, e->dl, s, sl))
            return 1;
    }
    return 0;
}

/* filter 0x38 (extension-path-ancestor, spec/14 F.8): the subject path is a file extension's path or one of its
 * ancestor directories (any class) */
static inline int anx_ext_ancestor(const struct anx_exts *x, const char *s, uint32_t sl) {
    while (sl > 1 && s[sl - 1] == '/') sl--;
    for (const struct anx_ext *e = x->head; e; e = e->next) {
        if (e->type != ANX_EXT_FILE || sl > e->dl) continue;
        const char *d = anx_ext_data(e);
        if (!anx_ext_eq(d, sl, s, sl)) continue;
        if (sl == e->dl || d[sl] == '/' || (sl == 1 && s[0] == '/')) return 1;
    }
    return 0;
}

/* any file extension carrying all of these token flags (0: any file extension) */
static inline int anx_ext_any_file(const struct anx_exts *x, uint32_t flags) {
    for (const struct anx_ext *e = x->head; e; e = e->next)
        if (e->type == ANX_EXT_FILE && (e->flags & flags) == flags) return 1;
    return 0;
}
#endif
