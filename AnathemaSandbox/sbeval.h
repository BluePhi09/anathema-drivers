/* AnathemaSandbox: the compiled sandbox profile and its evaluator, written from sec-cleanroom spec/14 §1-2 (and the
 * AppleMatch blob layout of spec/03). Freestanding C, no allocation, no kernel calls: the kext and the host test
 * (tests/sbeval_test.c) include the same file.
 *
 * A profile is the byte blob call 0 hands the kernel. anx_sbp_parse checks it the way spec/14 §1.2-1.5 says the
 * kernel does (header, operation count 0xCC, forward-only and in-range addresses, NUL-terminated strings, AppleMatch
 * blob layout) and keeps offsets into it; the blob must outlive the profile. anx_sb_check answers one question
 * (operation number + subject) for a process: the platform profile first, then the process's own, then its base chain
 * while the answer is "delegate" (§2.1).
 *
 * What this evaluator does not know is never guessed silently: every filter it cannot compute takes the no-match
 * branch (§6.3) and sets a bit in the result's `unsure`, so a caller can log it. Points where spec/14 leaves the
 * meaning open and a choice was made are marked "choice:" and are in clean/QUESTIONS.md (Q22). */
#ifndef ANX_SBEVAL_H
#define ANX_SBEVAL_H
#include <stdint.h>
#include <stddef.h>

#define ANX_SB_OPS 204
#define ANX_SB_EINVAL 22
#define ANX_SB_HDR 16
#define ANX_SB_FILTER_MAX 0x70

/* operation numbers this kext asks (spec/14 §2.6) */
enum {
    ANX_OP_DEFAULT = 0,
    ANX_OP_FILE_READ_DATA = 26,
    ANX_OP_FILE_READ_METADATA = 27,
    ANX_OP_FILE_WRITE_CREATE = 36,
    ANX_OP_FILE_WRITE_DATA = 37,
    ANX_OP_FILE_WRITE_UNLINK = 44,
    ANX_OP_MACH_LOOKUP = 100,
    ANX_OP_PROCESS_EXEC = 125,
    ANX_OP_USER_PREF_READ = 198,
    ANX_OP_USER_PREF_WRITE = 200,
};

/* filter ids the evaluator itself computes (§1.6) */
enum {
    ANX_F_PATH = 0x01,
    ANX_F_EXTENSION = 0x17,
    ANX_F_VNODE_TYPE = 0x1d,
    ANX_F_PROFILE_FLAG = 0x5d,
    ANX_F_STATE_FLAG = 0x55,
};

/* action flags (§2.3) */
#define ANX_A_DENY 0x1u
#define ANX_A_REPORT 0x4u
#define ANX_A_AUTHORITY 0x40u
#define ANX_A_DELEGATE 0x400u
#define ANX_A_AUTOBOX 0x1000u
#define ANX_A_INLINE_MOD 0x800000u
#define ANX_A_NOT_ALLOWED (ANX_A_DENY | ANX_A_DELEGATE | ANX_A_AUTOBOX) /* 0x1401 */
#define ANX_A_USER_MASK 0xfff7adu /* every profile but the platform one: grant, sip-override, authority, no-storage-class off */

/* why a result may not be what Apple's kernel answers */
#define ANX_UNSURE_REGEX 0x01   /* a regex filter: AppleMatch's matching is not known (Q22) */
#define ANX_UNSURE_EXT 0x02     /* an extension filter this kext cannot answer yet */
#define ANX_UNSURE_FILTER 0x04  /* a filter the evaluator does not compute (first one in unknown_filter) */
#define ANX_UNSURE_CTX 0x08     /* a filter about a subject this question does not carry */
#define ANX_UNSURE_VAR 0x10     /* a pattern variable name the kernel kinds do not cover */
#define ANX_UNSURE_BASE 0x20    /* "delegate" with no base profile to delegate to */
#define ANX_UNSURE_PATTERN 0x40 /* a pattern program byte outside spec/14's table, or the step limit */
#define ANX_UNSURE_INVALID 0x80 /* an invalid node on the walk (deny, errno 1, as spec/14 §2.3) */

struct anx_sbp {
    const uint8_t *b;
    uint32_t len;
    uint32_t t_regex, t_vars, t_state, t_en, t_test, t_idx, t_ops; /* byte offsets of the tables */
    uint32_t node0, data0;                                       /* node area, data area */
    uint16_t flags, nodes, nregex, nidx;
    uint8_t nvars, nstate, nen, ntest;
    uint8_t platform;            /* 1: the platform profile, whose flags are not masked */
    uint16_t odd_regex;          /* regex objects that do not look like spec/03's AppleMatch blob (Q22 f) */
    uint32_t odd_regex_at;       /* the first one's byte offset */
    const struct anx_sbp *base;  /* header bit2: the named base profile, set by whoever resolves the name */
};

/* one question */
struct anx_sbq {
    int op;
    const char *path; /* file subject: the normalized path (NULL: none) */
    uint32_t plen;
    int vtype;        /* vnode type 1..7 as §1.7's constants (= xnu's enum vtype), 0: not known */
    int name_id;      /* name subject: the filter id it answers (global-name 6, preference-domain 0x1c, ...) */
    const char *name;
    uint32_t nlen;
    int num_id;       /* number subject: its filter id, 0: none */
    uint64_t num;
    /* anything else about the subject or the process: 1 match, 0 no match, -1 not known (then: no match, logged) */
    int (*filter)(void *cx, const struct anx_sbp *p, int id, int rx, uint16_t arg, uint32_t *unsure);
    /* a regex (AppleMatch blob re, n bytes) over the whole subject: 1, 0, or -1 not known */
    int (*regex)(void *cx, const uint8_t *re, uint32_t n, const char *s, uint32_t slen);
    void *cx;
};

struct anx_sbr {
    uint32_t flags;       /* the deciding return node's action flags */
    int err;              /* 0 allow, else the errno */
    int node;             /* the deciding return node, -1 none */
    int which;            /* 0 platform, 1 the process's own, 2.. its base chain */
    uint32_t unsure;      /* ANX_UNSURE_* seen on the walks that decided */
    uint8_t unknown_filter;
    uint16_t unknown_arg; /* its argument */
};

static inline uint16_t anx_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* argument type per filter id (§1.6): 1 boolean, 2 bitfield, 3 integer, 4 string, 5/6 string pattern, 7 path,
 * 8 network address; index 0 is no filter */
static inline int anx_sb_type(int id) {
    static const char t[ANX_SB_FILTER_MAX + 2] =
        "0"
        "7752555885333333"  /* 0x01-0x10 */
        "5553344563563415"  /* 0x11-0x20 */
        "5551357113336335"  /* 0x21-0x30 */
        "5553521134133543"  /* 0x31-0x40 */
        "3434553533333333"  /* 0x41-0x50 */
        "5333444437734333"  /* 0x51-0x60 */
        "5333333453322363"; /* 0x61-0x70 */
    return id >= 1 && id <= ANX_SB_FILTER_MAX ? t[id] - '0' : 0;
}

/* the byte offset of the data object at data address a when `need` bytes fit there, else 0 (never a valid offset) */
static inline uint32_t anx_sbp_data(const struct anx_sbp *p, uint16_t a, uint32_t need) {
    uint64_t o = (uint64_t)p->data0 + (uint64_t)a * 8;
    return o + need <= p->len ? (uint32_t)o : 0;
}

/* {u16 count, bytes}: the bytes and count, or NULL */
static inline const uint8_t *anx_sbp_obj(const struct anx_sbp *p, uint16_t a, uint32_t *n) {
    uint32_t o = anx_sbp_data(p, a, 2);
    if (!o) return 0;
    uint32_t c = anx_le16(p->b + o);
    if (!c || (uint64_t)o + 2 + c > p->len) return 0;
    *n = c;
    return p->b + o + 2;
}

/* a string object: NUL-terminated, the count includes the NUL (§1.4); its length without the NUL in *n */
static inline const char *anx_sbp_str(const struct anx_sbp *p, uint16_t a, uint32_t *n) {
    uint32_t c;
    const uint8_t *s = anx_sbp_obj(p, a, &c);
    if (!s || s[c - 1]) return 0;
    *n = c - 1;
    return (const char *)s;
}

static inline const char *anx_sbp_tab_str(const struct anx_sbp *p, uint32_t tab, unsigned i, uint32_t *n) {
    return anx_sbp_str(p, anx_le16(p->b + tab + 2 * i), n);
}

/* the base profile's name (header bit2), or NULL */
static inline const char *anx_sbp_base_name(const struct anx_sbp *p) {
    uint32_t n;
    return (p->flags & 4) ? anx_sbp_str(p, anx_le16(p->b + 0x0a), &n) : 0;
}

/* an AppleMatch compiled blob as spec/03 describes matchUnpack's checks: magic 0x03000000, u16 N, N bytes of
 * instructions whose lengths (by the opcode's low nibble) add up to exactly N */
static inline int anx_re_valid(const uint8_t *r, uint32_t n) {
    if (n < 6 || (r[0] | r[1] << 8 | r[2] << 16 | (uint32_t)r[3] << 24) != 0x03000000u) return 0;
    uint32_t N = anx_le16(r + 4), at = 0;
    if (N + 6 > n) return 0;
    const uint8_t *s = r + 6;
    while (at < N) {
        unsigned lo = s[at] & 0xf, hi = s[at] >> 4;
        int l;
        switch (lo) {
        case 0: case 4: case 8: case 0xa: case 0xc: l = 3; break;
        case 2: case 5: case 6: case 7: l = 2; break;
        case 9: l = 1; break;
        case 3: l = (int)hi * 3 + 1; break;
        case 0xb: case 0xd: l = (int)((hi >> 3) | 1); break;
        case 0xf: l = (int)hi * 2 - 1; break;
        default: return 0;
        }
        if (l < 1) return 0;
        at += (uint32_t)l;
    }
    return at == N;
}

struct anx_sbp_why {
    const char *msg;
    uint32_t at;
};

/* the node at index i, or NULL */
static inline const uint8_t *anx_sbp_node(const struct anx_sbp *p, uint32_t i) {
    return i < p->nodes ? p->b + p->node0 + 8 * i : 0;
}

/* Checks one filter argument at load (§1.4, §1.7). 0 or the reason. */
static inline const char *anx_sbp_check_arg(const struct anx_sbp *p, int id, int rx, uint16_t arg) {
    int t = anx_sb_type(id);
    uint32_t n;
    if (rx && (t == 3)) { /* a bitmask object: 0x01, 0, u16 N, N bytes */
        uint32_t o = anx_sbp_data(p, arg, 4);
        if (!o || p->b[o] != 1 || (uint64_t)o + 4 + anx_le16(p->b + o + 2) > p->len) return "bad address (bitmask)";
        return 0;
    }
    if (rx && (t == 4 || t == 5 || t == 6 || t == 7)) return arg < p->nregex ? 0 : "invalid regex index";
    if (rx) return 0; /* 0x80 on a boolean, bitfield or network filter: not described, answered as not known */
    switch (t) {
    case 4:
        if (id == ANX_F_STATE_FLAG) return arg < p->nstate ? 0 : "bad state-flag index";
        if (id == ANX_F_PROFILE_FLAG) return arg < p->ntest ? 0 : "bad profile-flag index";
        return anx_sbp_str(p, arg, &n) ? 0 : "bad string";
    case 5: case 6: case 7: return anx_sbp_obj(p, arg, &n) ? 0 : "bad address (pattern)";
    case 8: return anx_sbp_data(p, arg, 4) ? 0 : "bad address (network)";
    default: return 0;
    }
}

/* Parses and checks blob b (len bytes) as spec/14 §1 says call 0's kernel side does. 0, or EINVAL with the reason
 * in *why. Nodes with an opcode or filter id outside the spec are left for the walk, which answers deny for them
 * (§2.3 "an invalid node anywhere in the walk"). */
static inline int anx_sbp_parse(struct anx_sbp *p, const uint8_t *b, uint32_t len, struct anx_sbp_why *why) {
#define ANX_BAD(m, a)            \
    do {                         \
        why->msg = (m);          \
        why->at = (uint32_t)(a); \
        return ANX_SB_EINVAL;    \
    } while (0)
    const uint8_t *z = 0;
    *p = (struct anx_sbp){ 0 };
    p->b = b;
    p->len = len;
    if (len < ANX_SB_HDR) ANX_BAD("truncated", len);
    p->flags = anx_le16(b);
    if (p->flags & 0x8000) ANX_BAD("wrong flags", 0);
    p->nodes = anx_le16(b + 2);
    if (b[4] != ANX_SB_OPS) ANX_BAD("operation count mismatch", 4);
    p->nvars = b[5];
    p->nstate = b[6];
    p->nen = b[7];
    p->ntest = b[8];
    p->nregex = anx_le16(b + 0x0c);
    p->nidx = anx_le16(b + 0x0e);
    if (p->nstate > 64 || p->ntest > 64) ANX_BAD("too many state or profile flags", 6);
    uint32_t t = ANX_SB_HDR;
    p->t_regex = t, t += 2u * p->nregex;
    p->t_vars = t, t += 2u * p->nvars;
    p->t_state = t, t += 2u * p->nstate;
    p->t_en = t, t += 2u * p->nen;
    p->t_test = t, t += 2u * p->ntest;
    p->t_idx = t, t += 2u * p->nidx;
    p->t_ops = t, t += 2u * ANX_SB_OPS;
    p->node0 = (t + 7) & ~7u;
    p->data0 = p->node0 + 8u * p->nodes;
    if (p->data0 > len) ANX_BAD("truncated", p->node0 > len ? t : p->node0);
    for (unsigned i = 0; i < p->nregex; i++) {
        uint32_t n;
        uint16_t a = anx_le16(b + p->t_regex + 2 * i);
        uint32_t o = anx_sbp_data(p, a, 6);
        if (!o) ANX_BAD("invalid regex", p->t_regex + 2 * i);
        /* Every profile libsandbox made on 27.3 failed spec/03's blob check as we read it, so a regex that fails
         * it (or whose object is not {u16 count, bytes}) is counted, not refused: no regex is matched yet anyway
         * (every regex filter is "not known"). */
        z = anx_sbp_obj(p, a, &n);
        if ((!z || !anx_re_valid(z, n)) && !p->odd_regex++) p->odd_regex_at = o + 2;
    }
    const uint32_t tabs[4] = { p->t_vars, p->t_state, p->t_en, p->t_test };
    const unsigned counts[4] = { p->nvars, p->nstate, p->nen, p->ntest };
    for (int k = 0; k < 4; k++)
        for (unsigned i = 0; i < counts[k]; i++) {
            uint32_t n;
            if (!anx_sbp_tab_str(p, tabs[k], i, &n)) ANX_BAD("bad string (name table)", tabs[k] + 2 * i);
        }
    for (unsigned i = 0; i < p->nidx; i++)
        if (anx_le16(b + p->t_idx + 2 * i) >= p->nodes) ANX_BAD("out-of-range address (indexed policy)", p->t_idx + 2 * i);
    for (unsigned i = 0; i < ANX_SB_OPS; i++)
        if (anx_le16(b + p->t_ops + 2 * i) >= p->nodes) ANX_BAD("out-of-range address (operation)", p->t_ops + 2 * i);
    for (uint32_t i = 0; i < p->nodes; i++) {
        const uint8_t *n = anx_sbp_node(p, i);
        uint32_t at = p->node0 + 8 * i;
        if (n[0] == 0) {
            int id = n[1] & 0x7f;
            if (!id || id > ANX_SB_FILTER_MAX) continue; /* bad filter type: the walk answers deny */
            uint16_t m = anx_le16(n + 4), u = anx_le16(n + 6);
            if (m <= i || u <= i) ANX_BAD("backward reference", at);
            if (m >= p->nodes || u >= p->nodes) ANX_BAD("out-of-range address", at);
            const char *e = anx_sbp_check_arg(p, id, n[1] & 0x80, anx_le16(n + 2));
            if (e) ANX_BAD(e, at);
        } else if (n[0] == 1) {
            uint32_t fl = n[1] | n[2] << 8 | (uint32_t)n[3] << 16;
            /* choice: the modifier array is read as bare 4-byte descriptors at the data address (Q22) */
            if (!(fl & ANX_A_INLINE_MOD) && n[4] && !anx_sbp_data(p, anx_le16(n + 6), 4u * n[4]))
                ANX_BAD("bad address (modifiers)", at);
        }
    }
    if ((p->flags & 4) && !anx_sbp_base_name(p)) ANX_BAD("bad string (base profile name)", 0x0a);
    return 0;
#undef ANX_BAD
}

/* ---- pattern programs (§1.7) ---- */

static inline int anx_streq(const char *a, uint32_t an, const char *b) {
    uint32_t i = 0;
    for (; i < an && b[i]; i++)
        if (a[i] != b[i]) return 0;
    return i == an && !b[i];
}

static inline int anx_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

/* one pattern variable at s[*cur]; consumes what it matched. 1 matched, 0 not. */
static inline int anx_pat_var(const struct anx_sbp *p, unsigned ord, const char *s, uint32_t n, uint32_t *cur,
                              uint32_t *unsure) {
    uint32_t nl, c = *cur;
    const char *name = ord < p->nvars ? anx_sbp_tab_str(p, p->t_vars, ord, &nl) : 0;
    if (!name) return 0;
    if (anx_streq(name, nl, "ANY_UUID")) {
        if (n - c < 36) return 0;
        for (int i = 0; i < 36; i++) {
            int dash = i == 8 || i == 13 || i == 18 || i == 23;
            if (dash ? s[c + i] != '-' : !anx_hex(s[c + i])) return 0;
        }
        *cur = c + 36;
        return 1;
    }
    if (anx_streq(name, nl, "ANY_PATH_COMPONENT")) {
        while (c < n && s[c] != '/') c++;
    } else if (anx_streq(name, nl, "DIGITS")) {
        while (c < n && s[c] >= '0' && s[c] <= '9') c++;
    } else if (anx_streq(name, nl, "ANY_USER_HOME")) {
        /* choice: a home is /Users/<one component>, /var/root or /private/var/root (Q22) */
        static const char *const roots[] = { "/private/var/root", "/var/root" };
        for (int k = 0; k < 2 && c == *cur; k++) {
            uint32_t i = 0;
            while (roots[k][i] && c + i < n && s[c + i] == roots[k][i]) i++;
            if (!roots[k][i] && (c + i == n || s[c + i] == '/')) c += i;
        }
        uint32_t u = 0;
        while (c == *cur && u < 7 && c + u < n && s[c + u] == "/Users/"[u]) u++;
        if (u == 7) {
            uint32_t e = c + 7;
            while (e < n && s[e] != '/') e++;
            if (e > c + 7) c = e;
        }
    } else {
        *unsure |= ANX_UNSURE_VAR;
        return 0;
    }
    if (c == *cur) return 0; /* zero consumed = failed */
    *cur = c;
    return 1;
}

/* the length of the instruction at prog[pc], 0 when it is not one of §1.7's */
static inline uint32_t anx_pat_len(const uint8_t *g, uint32_t pc, uint32_t gl) {
    uint8_t c = g[pc];
    if (c >= 0x80) return 1;
    if (c >= 0x40) return 1 + (uint32_t)(c & 0x3f) + 1;
    if (c >= 0x10 && c <= 0x1f) return 1;
    switch (c) {
    case 0x00: case 0x05: case 0x06: case 0x07: case 0x0a: case 0x0f: return 1;
    case 0x02: case 0x03: return 2;
    case 0x01: case 0x08: return 3;
    case 0x04: return pc + 1 < gl ? 2 + (uint32_t)g[pc + 1] + 0x41 : 0;
    case 0x0b: return pc + 1 < gl ? 2 + 2 * ((uint32_t)(g[pc + 1] & 0x7f) + 1) : 0;
    default: return 0;
    }
}

#define ANX_PAT_BT 32
#define ANX_PAT_STEPS 20000

/* Runs pattern program g (gl bytes) over subject s (n bytes). 1 match (ACCEPT), 0 no match.
 * choice (Q22): a conditional jump looks at the test right before it; a failed test that is not followed by one
 * fails the match, which then resumes at the most recent backtrack point (repeat-seek, at its next X) or is no match.
 * retry (0x0f) does the same on purpose. Jump distances count from the jump's own first byte (the short and long
 * forms then cover every distance with no gap). seek leaves the cursor ON the byte found. */
static inline int anx_pat_match(const struct anx_sbp *p, const uint8_t *g, uint32_t gl, const char *s, uint32_t n,
                                uint32_t *unsure) {
    struct { uint32_t pc, cur; uint8_t x; } bt[ANX_PAT_BT];
    uint32_t alt[ANX_PAT_BT];
    int nbt = 0, nalt = 0, failed = 0, steps = ANX_PAT_STEPS;
    uint32_t pc = 0, cur = 0;
    for (;;) {
        if (--steps < 0) {
            *unsure |= ANX_UNSURE_PATTERN;
            return 0;
        }
        if (pc >= gl ? failed : (failed && !(g[pc] >= 0x80 || g[pc] == 0x08)) || g[pc] == 0x0f) {
            /* retry: the most recent backtrack point, at its next X */
            int found = 0;
            while (nbt && !found) {
                uint32_t c = bt[nbt - 1].cur + 1;
                while (c < n && (uint8_t)s[c] != bt[nbt - 1].x) c++;
                if (c < n) {
                    bt[nbt - 1].cur = cur = c;
                    pc = bt[nbt - 1].pc;
                    failed = 0;
                    found = 1;
                } else {
                    nbt--;
                }
            }
            if (!found) return 0;
            continue;
        }
        if (pc >= gl) return 0;
        uint8_t c = g[pc];
        uint32_t l = anx_pat_len(g, pc, gl);
        if (!l) {
            *unsure |= ANX_UNSURE_PATTERN;
            return 0;
        }
        if (pc + l > gl) return 0;
        if (c >= 0x80 || c == 0x08) {
            if (failed) {
                pc += c >= 0x80 ? (uint32_t)(c & 0x7f) + 2 : (uint32_t)anx_le16(g + pc + 1) + 0x84;
                failed = 0;
            } else {
                pc += l;
            }
            continue;
        }
        if (c >= 0x40 || c == 0x04) {
            uint32_t k = c == 0x04 ? (uint32_t)g[pc + 1] + 0x41 : (uint32_t)(c & 0x3f) + 1;
            const uint8_t *lit = g + pc + (c == 0x04 ? 2 : 1);
            if (n - cur < k) failed = 1;
            else {
                for (uint32_t i = 0; i < k && !failed; i++)
                    if ((uint8_t)s[cur + i] != lit[i]) failed = 1;
                if (!failed) cur += k;
            }
        } else if (c >= 0x10 && c <= 0x1f) {
            failed = !anx_pat_var(p, c & 0xf, s, n, &cur, unsure);
        } else {
            switch (c) {
            case 0x00: failed = cur != n; break;
            case 0x01: failed = !anx_pat_var(p, anx_le16(g + pc + 1), s, n, &cur, unsure); break;
            case 0x02:
            case 0x03: {
                uint32_t k = cur;
                while (k < n && (uint8_t)s[k] != g[pc + 1]) k++;
                if (k >= n) {
                    failed = 1;
                    break;
                }
                if (c == 0x03) {
                    if (nbt == ANX_PAT_BT) return 0; /* more than 32 backtrack points: no match */
                    bt[nbt].pc = pc + l;
                    bt[nbt].cur = k;
                    bt[nbt].x = g[pc + 1];
                    nbt++;
                }
                cur = k;
                break;
            }
            case 0x05:
                if (!nalt) return 0;
                cur = alt[nalt - 1];
                break;
            case 0x06:
                if (nalt == ANX_PAT_BT) return 0;
                alt[nalt++] = cur;
                break;
            case 0x07:
                if (!nalt) return 0;
                nalt--;
                break;
            case 0x0a: return 1;
            case 0x0b: {
                unsigned r = (g[pc + 1] & 0x7f) + 1u, rep = g[pc + 1] & 0x80, hit = 0;
                /* choice: the repeating form needs at least one byte too */
                do {
                    unsigned in = 0;
                    if (cur < n)
                        for (unsigned i = 0; i < r && !in; i++)
                            in = (uint8_t)s[cur] >= g[pc + 2 + 2 * i] && (uint8_t)s[cur] <= g[pc + 3 + 2 * i];
                    if (!in) break;
                    cur++;
                    hit++;
                } while (rep);
                failed = !hit;
                break;
            }
            default: /* 0x0f handled above */ break;
            }
        }
        pc += l;
    }
}

/* ---- the walk (§2.2, §2.3) ---- */

/* a bitmask object holds value v (§1.7) */
static inline int anx_sbp_bitmask(const struct anx_sbp *p, uint16_t a, uint64_t v) {
    uint32_t o = anx_sbp_data(p, a, 4);
    if (!o) return 0;
    uint32_t nb = anx_le16(p->b + o + 2);
    return v / 8 < nb && (p->b[o + 4 + v / 8] >> (v % 8) & 1);
}

static inline int anx_sb_string_filter(const struct anx_sbp *p, const struct anx_sbq *q, int rx, uint16_t arg,
                                       const char *s, uint32_t n, int t, uint32_t *unsure) {
    uint32_t l;
    if (rx) {
        const uint8_t *re = arg < p->nregex ? anx_sbp_obj(p, anx_le16(p->b + p->t_regex + 2 * arg), &l) : 0;
        int m = re && q->regex ? q->regex(q->cx, re, l, s, n) : -1;
        if (m < 0) *unsure |= ANX_UNSURE_REGEX;
        return m > 0;
    }
    if (t == 4) { /* a plain string: exact, case-sensitive */
        const char *str = anx_sbp_str(p, arg, &l);
        if (!str || l != n) return 0;
        for (uint32_t i = 0; i < n; i++)
            if (str[i] != s[i]) return 0;
        return 1;
    }
    const uint8_t *g = anx_sbp_obj(p, arg, &l);
    return g && anx_pat_match(p, g, l, s, n, unsure);
}

/* one filter node: 1 match, 0 not */
static inline int anx_sb_filter(const struct anx_sbp *p, const struct anx_sbq *q, int id, int rx, uint16_t arg,
                                struct anx_sbr *r) {
    int t = anx_sb_type(id);
    if (id == ANX_F_PATH) {
        if (!q->path) {
            r->unsure |= ANX_UNSURE_CTX;
            return 0;
        }
        return anx_sb_string_filter(p, q, rx, arg, q->path, q->plen, t, &r->unsure);
    }
    if (id == ANX_F_VNODE_TYPE && q->vtype) return rx ? anx_sbp_bitmask(p, arg, (uint64_t)q->vtype) : arg == q->vtype;
    if (q->name && q->name_id == id && (t == 4 || t == 5 || t == 6))
        return anx_sb_string_filter(p, q, rx, arg, q->name, q->nlen, t, &r->unsure);
    if (q->num_id && q->num_id == id && t == 3) return rx ? anx_sbp_bitmask(p, arg, q->num) : arg == q->num;
    int m = q->filter ? q->filter(q->cx, p, id, rx, arg, &r->unsure) : -1;
    if (m < 0) {
        if (!r->unknown_filter) r->unknown_filter = (uint8_t)id, r->unknown_arg = rx ? 0xffff : arg;
        r->unsure |= ANX_UNSURE_FILTER;
        return 0;
    }
    return m;
}

/* the errno a return node's modifiers give a plain deny (§2.3), or 0 for none */
static inline int anx_sb_mod_errno(const struct anx_sbp *p, const uint8_t *n, uint32_t fl) {
    static const uint16_t ok[] = { 1, 2, 3, 13, 78, 80, 93, 107 };
    const uint8_t *d;
    unsigned cnt;
    if (fl & ANX_A_INLINE_MOD) {
        d = n + 4;
        cnt = 1;
    } else {
        uint32_t o = n[4] ? anx_sbp_data(p, anx_le16(n + 6), 4u * n[4]) : 0;
        if (!o) return 0;
        d = p->b + o;
        cnt = n[4];
    }
    int e = 0;
    for (unsigned i = 0; i < cnt; i++, d += 4)
        if (d[0] == 2) {
            uint16_t v = anx_le16(d + 2);
            e = 1;
            for (unsigned k = 0; k < sizeof ok / sizeof ok[0]; k++)
                if (ok[k] == v) e = v;
        }
    return e;
}

/* Walks profile p for q (one profile, no chain). */
static inline void anx_sb_walk(const struct anx_sbp *p, const struct anx_sbq *q, struct anx_sbr *r) {
    uint32_t i = q->op >= 0 && q->op < ANX_SB_OPS ? anx_le16(p->b + p->t_ops + 2 * q->op) : p->nodes;
    for (;;) {
        const uint8_t *n = anx_sbp_node(p, i);
        if (!n || n[0] > 1 || (n[0] == 0 && (!(n[1] & 0x7f) || (n[1] & 0x7f) > ANX_SB_FILTER_MAX))) {
            r->flags = ANX_A_DENY | ANX_A_REPORT; /* invalid: deny, errno 1, reported */
            r->err = 1;
            r->node = (int)i;
            r->unsure |= ANX_UNSURE_INVALID;
            return;
        }
        if (n[0] == 1) {
            uint32_t fl = n[1] | n[2] << 8 | (uint32_t)n[3] << 16;
            if (!p->platform) fl &= ANX_A_USER_MASK | ANX_A_INLINE_MOD;
            r->flags = fl & ~ANX_A_INLINE_MOD;
            r->node = (int)i;
            r->err = (fl & ANX_A_NOT_ALLOWED) ? 1 : 0;
            if ((fl & ANX_A_DENY) && !(fl & ANX_A_AUTOBOX)) {
                int e = anx_sb_mod_errno(p, n, fl);
                if (e) r->err = e;
            }
            return;
        }
        uint32_t next = anx_sb_filter(p, q, n[1] & 0x7f, n[1] & 0x80, anx_le16(n + 2), r) ? anx_le16(n + 4) : anx_le16(n + 6);
        if (next <= i) next = p->nodes; /* checked at load; an invalid node if it ever happens */
        i = next;
    }
}

#define ANX_SB_CHAIN_MAX 8

/* One check for a process (§2.1 steps 3-5): platform (may be NULL: allow, as no platform profile of ours exists),
 * then own (NULL: not sandboxed) and its base chain while the answer is delegate. Returns r->err. */
static inline int anx_sb_check(const struct anx_sbp *platform, const struct anx_sbp *own, const struct anx_sbq *q,
                               struct anx_sbr *r) {
    *r = (struct anx_sbr){ 0, 0, -1, 0, 0, 0, 0 };
    if (platform) {
        anx_sb_walk(platform, q, r);
        if (r->flags & ANX_A_DELEGATE) { /* unresolved delegation in the platform profile: deny + report */
            r->flags = ANX_A_DENY | ANX_A_REPORT;
            r->err = 1;
        }
        if (r->err || (r->flags & ANX_A_AUTHORITY)) return r->err;
    }
    if (!own) return r->err;
    struct anx_sbr o = { 0, 0, -1, 1, r->unsure, 0, 0 };
    const struct anx_sbp *at = own;
    anx_sb_walk(at, q, &o);
    for (int d = 2; (o.flags & ANX_A_DELEGATE) && at->base && d < 2 + ANX_SB_CHAIN_MAX; d++) {
        at = at->base;
        o.which = d;
        anx_sb_walk(at, q, &o);
    }
    if (o.flags & ANX_A_DELEGATE) o.unsure |= ANX_UNSURE_BASE; /* deny (0x400 is not allowed), as an invalid answer */
    *r = o;
    return r->err;
}
#endif
