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
#define ANX_XI_INTENT 0x4000  /* user intent: needs binding and com.apple.private.security.user-intent-authority */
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
/* a whole issue request, checked (spec/19): e / why (1 user intent without a process, 2 access learning), the flags it is
 * issued with and the process the token names. pid and pidver are the ones asked for also when the request is refused:
 * report mode issues a token all the same, and one that named pid 0 was refused by the process it was for (a file picked
 * in the Open panel: the panel's service asks with the user-intent flag).
 * `authority`: the issuer holds com.apple.private.security.user-intent-authority. Without it the extension is issued
 * without the user-intent mark (`unmarked`), which is no error. A Mac has one more way to the mark, a profile question
 * for issuers that are no platform programs; which question is not known, so those never get it here.
 * `learning`: it holds com.apple.private.security.access-learning.
 * None of this says what may be issued: that is the issuer's own sandbox (anx_ext_issue_question). */
struct anx_xreq { int e, why, unmarked; uint64_t flags; uint32_t pid, pidver; };
static inline struct anx_xreq anx_ext_issue_request(uint64_t type, uint64_t flags, uint64_t pid, uint64_t pidver, int authority, int learning) {
    struct anx_xreq r = { anx_ext_issue_check(type, flags), 0, 0, flags, 0, 0 };
    if (flags & ANX_XI_PID) {
        r.pid = (uint32_t)pid;
        if (flags & ANX_XI_PIDVER) r.pidver = (uint32_t)pidver;
    }
    if (!r.e && (flags & ANX_XI_INTENT) && !(flags & ANX_XI_PID)) r.e = 22, r.why = 1; /* EINVAL */
    if (!r.e && (flags & ANX_XI_LEARN) && !learning) r.e = 1, r.why = 2; /* EPERM */
    if ((flags & ANX_XI_INTENT) && !authority) r.unmarked = 1, r.flags &= ~(uint64_t)ANX_XI_INTENT;
    return r;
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

/* ---- a process's extension set (§3.3) ----
 * Any process may consume extensions without end, a fork child gets its parent's, and the filters below run at every
 * file operation, all under the process table's lock. So the set has a size limit (as on a Mac, where Apple documents
 * that a process that keeps too many can add no more), fork children share it until one of them changes it, and every
 * lookup goes through an index: a table by hash of (type, class, target), handle and signature, and the file
 * extensions in path order for the questions that name no class. */
#define ANX_EXT_MAX 4096u            /* per process */
#define ANX_EXT_BYTES_MAX 0x200000u  /* per process, with the index */

/* ---- wired memory by user ----
 * What programs make this kext keep, their extensions (above) and their profiles (procs.h), is counted for the user who
 * runs them. A user has a limit, all users together have one, and root (the system's daemons) has neither. In use on a
 * desktop: about 1 MB. Past a limit extensions and profiles are refused with ENOMEM; what is there stays. */
#define ANX_USER_MAX 0x4000000u   /* one user */
#define ANX_USERS_MAX 0x8000000u  /* all but root */
#define ANX_ACCTS 64              /* users at a time; the last account is for all that have no other */
struct anx_acct {
    uint32_t uid, refs;
    size_t n;
};
static struct anx_acct anx_accts[ANX_ACCTS];
static size_t anx_users_total;
/* the user's account, with a reference; -1: root, not counted */
static inline int anx_acct_open(uint32_t uid) {
    int at = ANX_ACCTS - 1;
    if (!uid) return -1;
    for (int i = ANX_ACCTS - 2; i >= 0; i--) {
        if (anx_accts[i].refs && anx_accts[i].uid == uid) {
            at = i;
            break;
        }
        if (!anx_accts[i].refs) at = i;
    }
    anx_accts[at].uid = uid;
    anx_accts[at].refs++;
    return at;
}
static inline void anx_acct_close(int a) {
    if (a >= 0) anx_accts[a].refs--;
}
/* n bytes more: 0, or -1 past a limit */
static inline int anx_acct_take(int a, size_t n) {
    if (a < 0) return 0;
    if (n > ANX_USER_MAX || anx_accts[a].n + n > ANX_USER_MAX || anx_users_total + n > ANX_USERS_MAX) return -1;
    anx_accts[a].n += n, anx_users_total += n;
    return 0;
}
static inline void anx_acct_give(int a, size_t n) {
    if (a >= 0) anx_accts[a].n -= n, anx_users_total -= n;
}

enum { ANX_EL_TARGET = 0, ANX_EL_HANDLE, ANX_EL_SIG, ANX_EL_N };
struct anx_ext;
struct anx_elink {
    struct anx_elink *next;
    struct anx_ext *e;
    uint64_t h;
    int kind;
};
struct anx_ext {
    struct anx_elink ln[ANX_EL_N];
    uint64_t handle;
    uint32_t refs;
    int type;
    uint32_t flags; /* the token's */
    uint8_t sig[32];
    uint32_t cl, dl; /* s = class, NUL, data (a file's path folded as subject paths are), NUL */
    char s[];
};
struct anx_eset {
    uint32_t refs;        /* the processes that share it */
    uint32_t n, nprefix;  /* extensions; those issued with the prefix flag */
    uint32_t nfile, nintent; /* file extensions; those with the user intent flag */
    uint32_t nb, npath;   /* the table's size (a power of two), room in byhandle and bypath */
    uint64_t last_handle; /* handles count up per set; 0 is never one */
    size_t bytes;
    int acct;             /* who pays for them */
    struct anx_elink **b;
    struct anx_ext **byhandle; /* n, oldest first */
    struct anx_ext **bypath;   /* nfile, in anx_path_cmp order, equal paths oldest first */
};
struct anx_exts {
    struct anx_eset *s; /* NULL: none */
    uint32_t uid;       /* the process's user: whose account a set made for it goes to */
};
static size_t anx_ext_total;                            /* the bytes of all sets */
static uint64_t anx_ext_seed = 0x9e3779b97f4a7c1ull;    /* the kext draws one per boot (anx_ext_seed_set) */

static inline const char *anx_ext_data(const struct anx_ext *e) { return e->s + e->cl + 1; }
static inline size_t anx_ext_size(uint32_t cl, uint32_t dl) { return sizeof(struct anx_ext) + cl + dl + 2; }

static inline int anx_ext_eq(const char *a, uint32_t al, const char *b, uint32_t bl) {
    if (al != bl) return 0;
    for (uint32_t i = 0; i < al; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* The table's hash: a polynomial over the bytes modulo 2^61 - 1 at a point nobody outside the kernel knows, so that a
 * process cannot choose paths that land in one chain; it grows byte by byte, so one pass over a subject path has the
 * hash of each of its ancestors. */
#define ANX_EH_P ((1ull << 61) - 1)
static inline void anx_ext_seed_set(uint64_t r) { anx_ext_seed = r % (ANX_EH_P - 512) + 256; }
static inline uint64_t anx_eh_add(uint64_t h, uint8_t c) {
    unsigned __int128 v = (unsigned __int128)h * anx_ext_seed + c + 1;
    uint64_t r = (uint64_t)(v & ANX_EH_P) + (uint64_t)(v >> 61);
    return r >= ANX_EH_P ? r - ANX_EH_P : r;
}
static inline uint64_t anx_eh_class(int type, const char *cls, uint32_t cl) {
    uint64_t h = anx_eh_add(1, (uint8_t)type);
    for (uint32_t i = 0; i < cl; i++) h = anx_eh_add(h, (uint8_t)cls[i]);
    return anx_eh_add(h, 0);
}
static inline uint64_t anx_eh_u64(uint64_t v) {
    uint64_t h = 2;
    for (int i = 0; i < 8; i++) h = anx_eh_add(h, (uint8_t)(v >> 8 * i));
    return h;
}
/* A generic extension's target is indexed in lower case: some of the names it is asked about come in lower case (preference
 * domains and the like, anx_sb_fold_name) and match whatever the case, the others have to be the same. */
static inline uint8_t anx_eh_low(int type, char c) { return (uint8_t)(type == ANX_EXT_GENERIC && c >= 'A' && c <= 'Z' ? c + 32 : c); }
static inline int anx_ext_eq_fold(const char *a, uint32_t al, const char *low, uint32_t bl) {
    if (al != bl) return 0;
    for (uint32_t i = 0; i < al; i++)
        if (anx_eh_low(ANX_EXT_GENERIC, a[i]) != (uint8_t)low[i]) return 0;
    return 1;
}
/* a file extension covers what is below its path with or without '/' at the end: indexed without */
static inline uint32_t anx_ext_trim(const char *p, uint32_t n) {
    while (n > 1 && p[n - 1] == '/') n--;
    return n;
}
static inline uint32_t anx_ext_keylen(const struct anx_ext *e) {
    return e->type == ANX_EXT_FILE ? anx_ext_trim(anx_ext_data(e), e->dl) : e->dl;
}
/* path order: '/' before every other byte, so that a directory is directly followed by what is below it */
static inline int anx_path_cmp(const char *a, uint32_t al, const char *b, uint32_t bl) {
    for (uint32_t i = 0; i < al && i < bl; i++)
        if (a[i] != b[i]) {
            int x = a[i] == '/' ? 0 : 1 + (uint8_t)a[i], y = b[i] == '/' ? 0 : 1 + (uint8_t)b[i];
            return x < y ? -1 : 1;
        }
    return al < bl ? -1 : al > bl;
}
/* the first file extension whose path is not before p (after: and not p either) */
static inline uint32_t anx_ext_path_at(const struct anx_eset *s, const char *p, uint32_t pl, int after) {
    uint32_t lo = 0, hi = s->nfile;
    while (lo < hi) {
        uint32_t m = lo + (hi - lo) / 2;
        int c = anx_path_cmp(anx_ext_data(s->bypath[m]), s->bypath[m]->dl, p, pl);
        if (c < 0 || (after && !c)) lo = m + 1;
        else hi = m;
    }
    return lo;
}

/* all memory of a set goes through these two: NULL past the limits as well */
static inline void *anx_eset_alloc(struct anx_eset *s, size_t n) {
    if (n > ANX_EXT_BYTES_MAX || s->bytes + n > ANX_EXT_BYTES_MAX) return 0;
    if (anx_acct_take(s->acct, n)) return 0;
    void *p = anx_mem_alloc(n);
    if (p) s->bytes += n, anx_ext_total += n;
    else anx_acct_give(s->acct, n);
    return p;
}
static inline void anx_eset_free(struct anx_eset *s, void *p, size_t n) {
    if (!p) return;
    s->bytes -= n, anx_ext_total -= n;
    anx_acct_give(s->acct, n);
    anx_mem_free(p, n);
}

static inline void anx_eset_link(struct anx_eset *s, struct anx_elink *l) {
    struct anx_elink **at = &s->b[l->h & (s->nb - 1)];
    l->next = *at;
    *at = l;
}
static inline void anx_eset_unlink(struct anx_eset *s, struct anx_elink *l) {
    for (struct anx_elink **at = &s->b[l->h & (s->nb - 1)]; *at; at = &(*at)->next)
        if (*at == l) {
            *at = l->next;
            return;
        }
}
/* room for n extensions: 0, -1 */
static inline int anx_eset_room(struct anx_eset *s, uint32_t n) {
    uint32_t nb = s->nb ? s->nb : 16, np = s->npath ? s->npath : 4;
    while (nb < 2 * n) nb *= 2;
    while (np < n) np *= 2;
    if (np != s->npath) {
        struct anx_ext **h = anx_eset_alloc(s, 2 * np * sizeof *h);
        if (!h) return -1;
        for (uint32_t i = 0; i < s->n; i++) h[i] = s->byhandle[i];
        for (uint32_t i = 0; i < s->nfile; i++) h[np + i] = s->bypath[i];
        anx_eset_free(s, s->byhandle, 2 * s->npath * sizeof *h);
        s->byhandle = h, s->bypath = h + np, s->npath = np;
    }
    if (nb != s->nb) {
        struct anx_elink **b = anx_eset_alloc(s, nb * sizeof *b), **old = s->b;
        uint32_t onb = s->nb;
        if (!b) return -1;
        s->b = b, s->nb = nb;
        for (uint32_t i = 0; i < s->n; i++)
            for (int k = 0; k < ANX_EL_N; k++) anx_eset_link(s, &s->byhandle[i]->ln[k]);
        anx_eset_free(s, old, onb * sizeof *b);
    }
    return 0;
}
/* a filled-in extension joins the set (anx_eset_room was called); its handle is above every other */
static inline void anx_eset_put(struct anx_eset *s, struct anx_ext *e) {
    const char *d = anx_ext_data(e);
    uint64_t h = anx_eh_class(e->type, e->s, e->cl);
    for (uint32_t i = 0, l = anx_ext_keylen(e); i < l; i++) h = anx_eh_add(h, anx_eh_low(e->type, d[i]));
    e->ln[ANX_EL_TARGET].h = h;
    e->ln[ANX_EL_HANDLE].h = anx_eh_u64(e->handle);
    h = 0;
    for (int i = 0; i < 8; i++) h = h << 8 | e->sig[i]; /* an HMAC: as good as random */
    e->ln[ANX_EL_SIG].h = h;
    for (int k = 0; k < ANX_EL_N; k++) {
        e->ln[k].e = e, e->ln[k].kind = k;
        anx_eset_link(s, &e->ln[k]);
    }
    if (e->type == ANX_EXT_FILE) {
        uint32_t at = anx_ext_path_at(s, d, e->dl, 1);
        for (uint32_t i = s->nfile; i > at; i--) s->bypath[i] = s->bypath[i - 1];
        s->bypath[at] = e;
        s->nfile++;
        s->nintent += !!(e->flags & ANX_XI_INTENT);
    }
    s->nprefix += !!(e->flags & ANX_XI_PREFIX);
    s->byhandle[s->n++] = e;
}
static inline void anx_eset_del(struct anx_eset *s, struct anx_ext *e) {
    for (int k = 0; k < ANX_EL_N; k++) anx_eset_unlink(s, &e->ln[k]);
    if (e->type == ANX_EXT_FILE) {
        uint32_t at = anx_ext_path_at(s, anx_ext_data(e), e->dl, 0);
        while (s->bypath[at] != e) at++;
        for (s->nfile--; at < s->nfile; at++) s->bypath[at] = s->bypath[at + 1];
        s->nintent -= !!(e->flags & ANX_XI_INTENT);
    }
    s->nprefix -= !!(e->flags & ANX_XI_PREFIX);
    uint32_t lo = 0, hi = s->n;
    while (lo < hi) {
        uint32_t m = lo + (hi - lo) / 2;
        if (s->byhandle[m]->handle < e->handle) lo = m + 1;
        else hi = m;
    }
    for (s->n--; lo < s->n; lo++) s->byhandle[lo] = s->byhandle[lo + 1];
    anx_eset_free(s, e, anx_ext_size(e->cl, e->dl));
}
static inline void anx_eset_drop(struct anx_eset *s) {
    if (!s || --s->refs) return;
    for (uint32_t i = 0; i < s->n; i++) anx_eset_free(s, s->byhandle[i], anx_ext_size(s->byhandle[i]->cl, s->byhandle[i]->dl));
    anx_eset_free(s, s->byhandle, 2 * s->npath * sizeof *s->byhandle);
    anx_eset_free(s, s->b, s->nb * sizeof *s->b);
    anx_ext_total -= s->bytes;
    anx_acct_give(s->acct, s->bytes);
    anx_acct_close(s->acct);
    anx_mem_free(s, sizeof *s);
}
/* the process's set to change: a new one when it has none, its own copy when it shares one (same handles, same
 * references). NULL: no memory, or past the limits (the process then keeps what it had) */
static inline struct anx_eset *anx_ext_own(struct anx_exts *x) {
    struct anx_eset *o = x->s, *s = 0;
    if (o && o->refs == 1) return o;
    const int acct = anx_acct_open(x->uid);
    if (anx_acct_take(acct, sizeof *s) || !(s = anx_mem_alloc(sizeof *s))) {
        if (s) anx_acct_give(acct, sizeof *s);
        anx_acct_close(acct);
        return 0;
    }
    s->refs = 1, s->bytes = sizeof *s, s->acct = acct;
    anx_ext_total += s->bytes;
    if (o) {
        s->last_handle = o->last_handle;
        if (o->n && anx_eset_room(s, o->n)) goto fail;
        for (uint32_t i = 0; i < o->n; i++) {
            const struct anx_ext *e = o->byhandle[i];
            size_t sz = anx_ext_size(e->cl, e->dl);
            struct anx_ext *c = anx_eset_alloc(s, sz);
            if (!c) goto fail;
            for (size_t k = 0; k < sz; k++) ((uint8_t *)c)[k] = ((const uint8_t *)e)[k];
            anx_eset_put(s, c);
        }
        anx_eset_drop(o);
    }
    return x->s = s;
fail:
    anx_eset_drop(s);
    return 0;
}
static inline int anx_ext_none(const struct anx_exts *x) { return !x->s || !x->s->n; }

/* installs an extension; one of the same type, class, target and match kind gains a reference and keeps its handle and its
 * signature: the second token's signature names nothing, as on 27.3 (tried there: a release by it is an error, the first
 * one's releases all). The user intent mark is kept when either has it.
 * The handle, 0 when out of memory or past the limits. */
static inline uint64_t anx_ext_add(struct anx_exts *x, int type, uint32_t flags, const uint8_t sig[32], const char *cls,
                            uint32_t cl, const char *data, uint32_t dl) {
    const uint32_t kind = ANX_XI_PREFIX | ANX_XI_LITERAL;
    struct anx_eset *s = anx_ext_own(x);
    if (!s) return 0;
    if (s->n) {
        uint64_t h = anx_eh_class(type, cls, cl);
        for (uint32_t i = 0, l = type == ANX_EXT_FILE ? anx_ext_trim(data, dl) : dl; i < l; i++) h = anx_eh_add(h, anx_eh_low(type, data[i]));
        for (struct anx_elink *l = s->b[h & (s->nb - 1)]; l; l = l->next) {
            struct anx_ext *e = l->e;
            if (l->h == h && l->kind == ANX_EL_TARGET && e->type == type && (e->flags & kind) == (flags & kind) &&
                anx_ext_eq(e->s, e->cl, cls, cl) && anx_ext_eq(anx_ext_data(e), e->dl, data, dl)) {
                if (e->refs == ~0u) return 0;
                e->refs++;
                if (type == ANX_EXT_FILE && (flags & ~e->flags & ANX_XI_INTENT)) e->flags |= ANX_XI_INTENT, s->nintent++;
                return e->handle;
            }
        }
    }
    if (s->n >= ANX_EXT_MAX || anx_eset_room(s, s->n + 1)) return 0;
    struct anx_ext *e = anx_eset_alloc(s, anx_ext_size(cl, dl));
    if (!e) return 0;
    e->handle = ++s->last_handle;
    e->refs = 1, e->type = type, e->flags = flags, e->cl = cl, e->dl = dl;
    for (int i = 0; i < 32; i++) e->sig[i] = sig[i];
    for (uint32_t i = 0; i < cl; i++) e->s[i] = cls[i];
    for (uint32_t i = 0; i < dl; i++) e->s[cl + 1 + i] = data[i];
    anx_eset_put(s, e);
    return e->handle;
}

/* the extension named by handle (non-zero), else by signature, else by (folded) file path, the newest of several */
static inline struct anx_ext *anx_ext_find(const struct anx_eset *s, uint64_t handle, const uint8_t *sig, const char *path, uint32_t pl) {
    if (!s || !s->n) return 0;
    if (!handle && !sig) {
        uint32_t at = anx_ext_path_at(s, path, pl, 1);
        struct anx_ext *e = at ? s->bypath[at - 1] : 0;
        return e && anx_ext_eq(anx_ext_data(e), e->dl, path, pl) ? e : 0;
    }
    uint64_t h = 0;
    if (handle) h = anx_eh_u64(handle);
    else
        for (int i = 0; i < 8; i++) h = h << 8 | sig[i];
    struct anx_ext *f = 0;
    for (struct anx_elink *l = s->b[h & (s->nb - 1)]; l; l = l->next) {
        if (l->h != h || l->kind != (handle ? ANX_EL_HANDLE : ANX_EL_SIG)) continue;
        int hit = 1;
        if (handle) hit = l->e->handle == handle;
        else
            for (int i = 0; i < 32; i++) hit &= l->e->sig[i] == sig[i];
        if (hit && (!f || l->e->handle > f->handle)) f = l->e;
    }
    return f;
}

/* §3.5: drops one reference of the extension anx_ext_find names; *last = 1 when that was the last. 0, EINVAL (none
 * named), ENOENT (no such extension) or ENOMEM (a shared set could not be copied). */
static inline int anx_ext_release(struct anx_exts *x, uint64_t handle, const uint8_t *sig, const char *path, uint32_t pl,
                           int *last) {
    if (last) *last = 0;
    if (!handle && !sig && !path) return 22;
    if (!anx_ext_find(x->s, handle, sig, path, pl)) return 2;
    struct anx_eset *s = anx_ext_own(x);
    if (!s) return 12;
    struct anx_ext *e = anx_ext_find(s, handle, sig, path, pl);
    if (--e->refs) return 0;
    anx_eset_del(s, e);
    if (last) *last = 1;
    return 0;
}

static inline void anx_ext_free_all(struct anx_exts *x) {
    anx_eset_drop(x->s);
    x->s = 0;
}

/* a fork child has the parent's set (same handles); the first of the two that changes it gets its own copy */
static inline void anx_ext_share(struct anx_exts *dst, const struct anx_exts *src) {
    if (!src->s) return;
    src->s->refs++;
    anx_eset_drop(dst->s);
    dst->s = src->s;
}

/* is an extension with target hash h and target t (n bytes) there that has all of `with` and none of `without`? With
 * ANX_EXT_ANYCASE in type t is in lower case and the target's case doesn't matter. */
#define ANX_EXT_ANYCASE 0x100
static inline int anx_ext_has(const struct anx_eset *s, uint64_t h, int type, const char *cls, uint32_t cl, const char *t,
                              uint32_t n, uint32_t with, uint32_t without) {
    const int any = type & ANX_EXT_ANYCASE;
    type &= ~ANX_EXT_ANYCASE;
    for (const struct anx_elink *l = s->b[h & (s->nb - 1)]; l; l = l->next) {
        const struct anx_ext *e = l->e;
        if (l->h == h && l->kind == ANX_EL_TARGET && e->type == type && (e->flags & with) == with && !(e->flags & without) &&
            anx_ext_eq(e->s, e->cl, cls, cl) && (any ? anx_ext_eq_fold : anx_ext_eq)(anx_ext_data(e), anx_ext_keylen(e), t, n))
            return 1;
    }
    return 0;
}

/* §3.4: does a file extension of class cls cover subject path s? One covers its subtree ('/' after its path), itself,
 * and the atomic-save temp files beside it, whose names go on with this boot's sentinel; "/" covers everything. A literal
 * one only itself. Tried on 27.3: with sentinel .sb-2a7b9288 an extension for f covers f.sb-2a7b9288 with any end, a
 * directory of that name with what is in it too (saving a document that is a folder), and not f.sb-00000000-ABCDEF. */
#define ANX_SENTINEL_LEN 12 /* ".sb-" and 8 lower-case hex digits; the subject path is folded, that changes nothing here */
static char anx_ext_sentinel[ANX_SENTINEL_LEN + 1]; /* the kext draws one per boot; empty: no temp files are covered */
static inline int anx_ext_temp(const char *s, uint32_t n) {
    if (!anx_ext_sentinel[0] || n < ANX_SENTINEL_LEN) return 0;
    for (int i = 0; i < ANX_SENTINEL_LEN; i++)
        if (s[i] != anx_ext_sentinel[i]) return 0;
    return 1;
}
static inline int anx_ext_match_file(const struct anx_eset *x, const char *cls, uint32_t cl, const char *s, uint32_t sl) {
    uint64_t h = anx_eh_class(ANX_EXT_FILE, cls, cl);
    if (!x->nfile) return 0;
    for (uint32_t i = 0; i < sl; i++) {
        h = anx_eh_add(h, (uint8_t)s[i]);
        uint32_t n = i + 1; /* the ancestor s[0..n) */
        if (n == sl) return anx_ext_has(x, h, ANX_EXT_FILE, cls, cl, s, n, 0, 0);
        if (s[n] == '/' || (n == 1 && s[0] == '/') || (s[n] == '.' && anx_ext_temp(s + n, sl - n)))
            if (anx_ext_has(x, h, ANX_EXT_FILE, cls, cl, s, n, 0, ANX_XI_LITERAL)) return 1;
    }
    return 0;
}

/* filter 0x17 (extension, class cls): a file subject (path s) is tested against the class's file extensions; a name
 * subject against extensions of type `type`: exactly, or by prefix when issued with the prefix flag. No subject at all
 * (s NULL): an extension of the class that carries no target. A generic extension without a target stands for its class
 * whatever the question is about, a service name or a file too (27.3; tccd gives an app allowed to read the contacts such
 * a one, and rules let its holder look up the contacts services). type may have ANX_EXT_ANYCASE (anx_ext_has). */
static inline int anx_ext_match(const struct anx_exts *xs, const char *cls, uint32_t cl, int type, const char *s, uint32_t sl) {
    const struct anx_eset *x = xs->s;
    if (!x || !x->n) return 0;
    if (!s) {
        for (int t = 0; t <= ANX_EXT_GENERIC; t++)
            if (anx_ext_has(x, anx_eh_class(t, cls, cl), t, cls, cl, "", 0, 0, 0)) return 1;
        return 0;
    }
    if (anx_ext_has(x, anx_eh_class(ANX_EXT_GENERIC, cls, cl), ANX_EXT_GENERIC, cls, cl, "", 0, 0, 0)) return 1;
    if (type == ANX_EXT_FILE) return anx_ext_match_file(x, cls, cl, s, sl);
    const int kind = type & ~ANX_EXT_ANYCASE;
    uint64_t h = anx_eh_class(kind, cls, cl);
    for (uint32_t i = 0;; i++) { /* s[0..i) */
        if (x->nprefix && anx_ext_has(x, h, type, cls, cl, s, i, ANX_XI_PREFIX, 0)) return 1;
        if (i == sl) return anx_ext_has(x, h, type, cls, cl, s, i, 0, ANX_XI_PREFIX);
        h = anx_eh_add(h, anx_eh_low(kind, s[i]));
    }
}

/* filter 0x38 (extension-path-ancestor, spec/14 F.8): the subject path is a file extension's path or one of its
 * ancestor directories (any class) */
static inline int anx_ext_ancestor(const struct anx_exts *x, const char *s, uint32_t sl) {
    if (!x->s || !x->s->nfile) return 0;
    sl = anx_ext_trim(s, sl);
    uint32_t at = anx_ext_path_at(x->s, s, sl, 0);
    if (at == x->s->nfile) return 0;
    const struct anx_ext *e = x->s->bypath[at]; /* s itself, else the first one below it, if there is any */
    const char *d = anx_ext_data(e);
    return sl <= e->dl && anx_ext_eq(d, sl, s, sl) && (sl == e->dl || d[sl] == '/' || (sl == 1 && s[0] == '/'));
}

/* any file extension (intent: with the user intent flag) */
static inline int anx_ext_any_file(const struct anx_exts *x, int intent) {
    return x->s && (intent ? x->s->nintent : x->s->nfile);
}
#endif
