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
 * Regexes run as appendix R says (AppleMatch v3 blobs, every branch in parallel, anchored at the start only), pattern
 * programs as R.7 a. A filter about a subject the question does not carry is false; a filter whose data cannot be
 * fetched denies with that errno (F.0). What this evaluator does not know is never guessed silently: such a filter
 * takes the no-match branch and sets a bit in the result's `unsure`, so a caller can log it. Points where spec/14
 * leaves the meaning open and a choice was made are marked "choice:" and are in clean/QUESTIONS.md. */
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
    ANX_OP_FILE_MAP_EXECUTABLE = 21,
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
    ANX_F_GLOBAL_NAME = 0x06,
    ANX_F_LOCAL_NAME = 0x07,
    ANX_F_XPC_SERVICE_NAME = 0x32,
    ANX_F_EXTENSION = 0x17,
    ANX_F_VNODE_TYPE = 0x1d,
    ANX_F_TARGET = 0x0e,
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
#define ANX_UNSURE_REGEX 0x01   /* (unused since appendix R: regexes are matched) */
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
    uint32_t re_ws;              /* the u32 workspace its largest regex needs (anx_re_exec) */
    const struct anx_sbp *base;  /* header bit2: the named base profile, set by whoever resolves the name */
};

/* What one question may cost, in steps (a regex thread moved on by one byte, a byte sought, a node walked): any process
 * can load a profile of 65535 filters that each run a long regex, and the kernel answers on the caller's thread. About
 * a tenth of a second at most; 27.3's own profiles stay far below. When it is used up the answer is deny with ENOMEM
 * (as for a matcher out of memory, R.3) and ANX_UNSURE_WORK. */
#define ANX_SB_WORK (1u << 25)
#define ANX_UNSURE_WORK 0x100
#define ANX_SB_ASK_COST 128 /* a filter the kext answers: it may look up a path, a mount or an entitlement */

/* takes n steps from *work (NULL: not counted). 0 when there are not that many left */
static inline int anx_sb_spend(uint32_t *work, uint32_t n) {
    if (!work) return 1;
    if (*work < n) {
        *work = 0;
        return 0;
    }
    *work -= n;
    return 1;
}

/* one question's regex workspace (rews.h) */
struct anx_rews {
    uint32_t *p, n; /* its own buffer */
    uint32_t big;   /* the shared one it holds, + 1 */
};

/* one question */
struct anx_sbq {
    int op;
    const char *path; /* file subject: the normalized path (NULL: none) */
    uint32_t plen;
    int vtype;        /* vnode type 1..7 as §1.7's constants (= xnu's enum vtype), 0: not known */
    int file;         /* the question is about a file (a path alone implies it) */
    int path_err;     /* a file whose path could not be derived: path filters deny with this errno (F.0) */
    int name_id;      /* name subject: the filter id it answers (global-name 6, preference-domain 0x1c, ...) */
    const char *name;
    uint32_t nlen;
    int num_id;       /* number subject: its filter id, 0: none */
    uint64_t num;
    /* the target process (filter target 0x0e): bit v set when it relates to the acting process as target value v
     * (self 1, pgrp 2, others 3, children 4, same-sandbox 5, initproc 6); 0: the question names no target */
    uint8_t target_rel;
    /* anything else about the subject or the process: 1 match, 0 no match, -1 not known (then: no match, logged) */
    int (*filter)(void *cx, const struct anx_sbp *p, int id, int rx, uint16_t arg, uint32_t *unsure);
    /* the regex matcher's workspace: from ws_get(ws, words) for each match, given back with ws_put (rews.h), or, with no
     * ws, re_ws of re_wsn u32s. None or too small: deny with ENOMEM, as R.3 */
    struct anx_rews *ws;
    uint32_t *(*ws_get)(struct anx_rews *ws, uint32_t need);
    void (*ws_put)(struct anx_rews *ws);
    uint32_t *re_ws;
    uint32_t re_wsn;
    uint32_t *work; /* the steps left for this question; anx_sb_check brings its own when NULL */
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
    uint8_t ferr_filter;  /* the filter whose data could not be fetched (err is its errno), 0 none */
};

/* A filter answer that is neither match nor no match: fetching the subject data failed with errno e. The walk then
 * stops with deny (flags 5) and that errno, taking neither branch (spec/14 F.0). */
#define ANX_FERR(e) (-1 - (int)(e))
#define ANX_FERR_OF(m) (-1 - (m))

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

/* ---- regexes: AppleMatch's packed program, version 3 (spec/14 appendix R.2, R.3) ----
 * blob = u32 0x03000000 | u16 N | N bytes of instructions | literal text. An instruction's kind is its first byte's
 * low nibble. The kernel never compiles regex text; it only runs these blobs. */
#define ANX_RE_NOMEM (-4)
#define ANX_RE_WORK (-5)

/* the length of the instruction starting with byte b, 0 when the kind is rejected */
static inline uint32_t anx_re_ilen(uint8_t b) {
    unsigned hi = b >> 4;
    switch (b & 0xf) {
    case 0: case 4: case 8: case 0xc: return 3;                /* string */
    case 2: case 5: case 6: case 7: return 2;                  /* byte, accept, capture start/end */
    case 3: return hi >= 2 ? 1 + 3 * hi : 0;                   /* switch */
    case 9: return (hi & 7) <= 4 ? 1 : 0;                      /* assertion */
    case 0xa: return 3;                                        /* jump */
    case 0xb: case 0xd: return hi >= 1 ? 1 + 2 * hi : 0;       /* class, class-star */
    case 0xf: return hi >= 1 ? 2 * hi - 1 : 0;                 /* fork */
    default: return 0;
    }
}

/* The first instruction at or after every 128th byte of a stream (at most 65535 bytes, so 512 entries), so that a jump
 * target is checked in at most 128 steps wherever it points (from the start, one long program of jumps took a second) */
#define ANX_RE_MARK 128u
#define ANX_RE_MARKS 512u

/* t is the offset of an instruction in stream s (N bytes, lengths already checked, marks filled) */
static inline int anx_re_is_start(const uint8_t *s, uint32_t N, const uint16_t *marks, uint32_t t) {
    if (t >= N) return 0; /* before the walk: past the stream there are no instructions to step over */
    uint32_t at = marks[t / ANX_RE_MARK];
    while (at < t) at += anx_re_ilen(s[at]);
    return at == t;
}

/* matchUnpack's checks, all or nothing (R.2). The number of thread states the matcher may need (instructions plus
 * every string's inner positions) in *states. 1 valid, 0 rejected. */
static inline int anx_re_valid(const uint8_t *r, uint32_t n, uint32_t *states) {
    if (n < 6 || (r[0] | r[1] << 8 | r[2] << 16 | (uint32_t)r[3] << 24) != 0x03000000u) return 0;
    uint32_t N = anx_le16(r + 4), at = 0, last = 0, st = 0, mk = 0;
    uint16_t marks[ANX_RE_MARKS];
    if (!N || 6 + N > n) return 0;
    const uint8_t *s = r + 6;
    uint32_t litn = n - 6 - N;
    while (at < N) {
        uint32_t l = anx_re_ilen(s[at]);
        if (!l || at + l > N) return 0;
        last = at;
        while (mk * ANX_RE_MARK <= at) marks[mk++] = (uint16_t)at;
        st++;
        at += l;
    }
    while (mk < ANX_RE_MARKS) marks[mk++] = (uint16_t)N; /* no instruction starts there */
    uint8_t lk = s[last] & 0xf;
    if (!(lk == 5 || lk == 0xa || lk == 3 || (lk == 9 && ((s[last] >> 4) & 7) == 4))) return 0;
    for (at = 0; at < N; at += anx_re_ilen(s[at])) {
        uint8_t b = s[at];
        unsigned k = b >> 4;
        switch (b & 0xf) {
        case 0: case 4: case 8: case 0xc:
            if ((uint32_t)anx_le16(s + at + 1) + (b >> 2) > litn) return 0;
            st += b >> 2;
            break;
        case 3:
            for (unsigned j = 0; j < k; j++)
                if (!anx_re_is_start(s, N, marks, anx_le16(s + at + 1 + 3 * j))) return 0;
            break;
        case 0xa:
            if (!anx_re_is_start(s, N, marks, anx_le16(s + at + 1))) return 0;
            break;
        case 0xf:
            for (unsigned j = 0; j + 1 < k; j++)
                if (!anx_re_is_start(s, N, marks, anx_le16(s + at + 1 + 2 * j))) return 0;
            break;
        }
    }
    if (states) *states = st;
    return 1;
}

/* the thread states of a blob anx_re_valid accepted (one pass, no checks) */
static inline uint32_t anx_re_states(const uint8_t *r) {
    uint32_t N = anx_le16(r + 4), st = 0;
    for (uint32_t at = 0; at < N; at += anx_re_ilen(r[6 + at])) st += 1 + ((r[6 + at] & 3) ? 0 : r[6 + at] >> 2);
    return st;
}

/* The u32 workspace anx_re_exec needs for a blob with N instruction bytes and `states` thread states. Strings may share
 * their text, so 64 KB of program could ask for 11 MB: a regex over ANX_RE_WS_MAX (1 MB, about 64K states; the
 * system's profiles stay under a hundredth of it) is refused when the profile is loaded. */
#define ANX_RE_WS_MAX 0x40000u
static inline uint32_t anx_re_ws_need(uint32_t N, uint32_t states) { return 2 * N + 2 * states; }

static inline int anx_re_class(const uint8_t *c, unsigned k, uint8_t b) {
    for (unsigned i = 0; i < k; i++)
        if ((uint8_t)(b - c[2 * i]) <= (uint8_t)(c[2 * i + 1] - c[2 * i])) return 1; /* lo > hi wraps (R.2) */
    return 0;
}

struct anx_re_run {
    const uint8_t *s, *lit;
    const char *subj;
    uint32_t N, n, *mark, *stk;
    uint32_t steps; /* taken since anx_re_exec last counted them */
    int fail_all;
};

/* adds pc's epsilon closure at subject position pos (generation gen) to list l: the states that consume a byte go on
 * it, an ACCEPT reached returns its value + 1 (so 0 = none). FORK order is kept: next instruction first (R.3). */
static inline uint32_t anx_re_add(struct anx_re_run *m, uint32_t *l, uint32_t *ln, uint32_t pc, uint32_t pos, uint32_t gen) {
    uint32_t sp = 0;
#define ANX_RE_PUSH(t) do { uint32_t t_ = (t); if (m->mark[t_] != gen) { m->mark[t_] = gen; m->stk[sp++] = t_; } } while (0)
    ANX_RE_PUSH(pc);
    while (sp) {
        pc = m->stk[--sp];
        uint8_t b = m->s[pc];
        uint32_t len = anx_re_ilen(b);
        m->steps += 1 + (b >> 4);
        switch (b & 0xf) {
        case 0: case 4: case 8: case 0xc:
            if (b >> 2) l[(*ln)++] = pc;
            else ANX_RE_PUSH(pc + 3);
            break;
        case 2: case 3: case 0xb: l[(*ln)++] = pc; break;
        case 5: return (uint32_t)(anx_le16(m->s + pc) >> 4) + 1;
        case 6: case 7: ANX_RE_PUSH(pc + 2); break;
        case 9:
            switch ((b >> 4) & 7) {
            case 0: l[(*ln)++] = pc; break;
            case 1: if (pos == 0) ANX_RE_PUSH(pc + 1); break;
            case 2: if (pos == m->n) ANX_RE_PUSH(pc + 1); break;
            case 3: { /* FIND: the next instruction at this position and at every later one */
                uint8_t nk = m->s[pc + 1] & 0xf;
                if (!(nk == 2 || nk == 3 || nk == 0xb || (nk & 3) == 0)) {
                    m->fail_all = 1;
                    return 0;
                }
                l[(*ln)++] = pc;
                ANX_RE_PUSH(pc + 1);
                break;
            }
            default: break; /* FAIL */
            }
            break;
        case 0xa: ANX_RE_PUSH(anx_le16(m->s + pc + 1)); break;
        case 0xd:
            if (pos < m->n && anx_re_class(m->s + pc + 1, b >> 4, (uint8_t)m->subj[pos])) l[(*ln)++] = pc;
            else ANX_RE_PUSH(pc + len);
            break;
        case 0xf: {
            unsigned k = b >> 4;
            for (unsigned j = k - 1; j-- > 0;) ANX_RE_PUSH(anx_le16(m->s + pc + 1 + 2 * j));
            ANX_RE_PUSH(pc + len);
            break;
        }
        }
    }
#undef ANX_RE_PUSH
    return 0;
}

/* matchExec over subj (n bytes, NUL is an ordinary byte): every branch in parallel, anchored at the start only, a
 * match as soon as any thread reaches ACCEPT. 1 match, 0 no match, ANX_RE_NOMEM when ws (wsn u32s) is too small,
 * ANX_RE_WORK when *work (may be NULL) ran out. The blob must have passed anx_re_valid (at profile load). */
static inline int anx_re_exec(const uint8_t *r, const char *subj, uint32_t n, uint32_t *ws, uint32_t wsn,
                              uint32_t *work) {
    if (!anx_sb_spend(work, 1 + anx_le16(r + 4) / 4u)) return ANX_RE_WORK; /* the passes over the program below */
    uint32_t states = anx_re_states(r);
    struct anx_re_run m = { 0 };
    m.N = anx_le16(r + 4);
    m.s = r + 6;
    m.lit = m.s + m.N;
    m.subj = subj;
    m.n = n;
    if (wsn < anx_re_ws_need(m.N, states)) return ANX_RE_NOMEM;
    m.mark = ws;
    m.stk = ws + m.N;
    uint32_t *cl = ws + 2 * m.N, *nl = cl + states, ncl = 0, nnl;
    for (uint32_t i = 0; i < m.N; i++) m.mark[i] = 0;
    uint32_t acc = anx_re_add(&m, cl, &ncl, 0, 0, 1);
    for (uint32_t pos = 0; !acc && !m.fail_all && pos < n && ncl; pos++) {
        uint8_t c = (uint8_t)subj[pos];
        uint32_t gen = pos + 2;
        if (!anx_sb_spend(work, m.steps)) return ANX_RE_WORK;
        m.steps = 0;
        nnl = 0;
        for (uint32_t i = 0; i < ncl && !acc && !m.fail_all; i++) {
            uint32_t pc = cl[i] & 0xffff, k = cl[i] >> 16;
            uint8_t b = m.s[pc];
            m.steps += 1 + (b >> 4);
            switch (b & 0xf) {
            case 0: case 4: case 8: case 0xc:
                if (m.lit[anx_le16(m.s + pc + 1) + k] != c) break;
                if (k + 1 < (uint32_t)(b >> 2)) nl[nnl++] = pc | (k + 1) << 16; /* one state per (pc, k): by induction */
                else acc = anx_re_add(&m, nl, &nnl, pc + 3, pos + 1, gen);
                break;
            case 2:
                if (m.s[pc + 1] == c) acc = anx_re_add(&m, nl, &nnl, pc + 2, pos + 1, gen);
                break;
            case 3:
                for (unsigned j = 0; j < (unsigned)(b >> 4) && !acc; j++)
                    if (m.s[pc + 3 + 3 * j] == c) acc = anx_re_add(&m, nl, &nnl, anx_le16(m.s + pc + 1 + 3 * j), pos + 1, gen);
                break;
            case 9: /* ANY, or FIND staying where it is */
                acc = anx_re_add(&m, nl, &nnl, ((b >> 4) & 7) == 3 ? pc : pc + 1, pos + 1, gen);
                break;
            case 0xb:
                if (anx_re_class(m.s + pc + 1, b >> 4, c)) acc = anx_re_add(&m, nl, &nnl, pc + anx_re_ilen(b), pos + 1, gen);
                break;
            case 0xd: acc = anx_re_add(&m, nl, &nnl, pc, pos + 1, gen); break;
            }
        }
        uint32_t *t = cl;
        cl = nl, nl = t, ncl = nnl;
    }
    if (m.fail_all) return 0;
    return acc > 1; /* ACCEPT value != 0 */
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

/* the bytes of regex blobs one profile may have checked: four times the longest profile call 0 takes. Blobs lie side by
 * side, so a compiled profile stays below its own length; 65535 indexes naming one long blob do not. */
#define ANX_SB_REGEX_MAX 0x200000u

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
    uint32_t rework = ANX_SB_REGEX_MAX;
    for (unsigned i = 0; i < p->nregex; i++) {
        uint32_t n;
        uint16_t a = anx_le16(b + p->t_regex + 2 * i);
        uint32_t o = anx_sbp_data(p, a, 6), st;
        /* every blob goes through matchUnpack at load; one it rejects makes the profile invalid (R.1) */
        if (!o || !(z = anx_sbp_obj(p, a, &n))) ANX_BAD("invalid regex", o ? o : p->t_regex + 2 * i);
        if (n > rework) ANX_BAD("too many regex bytes", o); /* only blobs that share bytes get here */
        rework -= n;
        if (!anx_re_valid(z, n, &st)) ANX_BAD("invalid regex", o);
        if (anx_re_ws_need(anx_le16(z + 4), st) > ANX_RE_WS_MAX) ANX_BAD("regex with too many states", o);
        if (anx_re_ws_need(anx_le16(z + 4), st) > p->re_ws) p->re_ws = anx_re_ws_need(anx_le16(z + 4), st);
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

/* ---- pattern programs (§1.7, corrected by appendix R.7 a) ---- */

static inline char anx_lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* name (nl bytes) equals the NUL-terminated b, ASCII case ignored (variable names, R.5) */
static inline int anx_streq_ci(const char *a, uint32_t an, const char *b) {
    uint32_t i = 0;
    for (; i < an && b[i]; i++)
        if (anx_lc(a[i]) != anx_lc(b[i])) return 0;
    return i == an && !b[i];
}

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
    if (anx_streq_ci(name, nl, "ANY_UUID")) {
        if (n - c < 36) return 0;
        for (int i = 0; i < 36; i++) {
            int dash = i == 8 || i == 13 || i == 18 || i == 23;
            if (dash ? s[c + i] != '-' : !anx_hex(s[c + i])) return 0;
        }
        *cur = c + 36;
        return 1;
    }
    if (anx_streq_ci(name, nl, "ANY_PATH_COMPONENT")) {
        while (c < n && s[c] != '/') c++;
    } else if (anx_streq_ci(name, nl, "DIGITS")) {
        while (c < n && s[c] >= '0' && s[c] <= '9') c++;
    } else if (anx_streq_ci(name, nl, "ANY_USER_HOME")) {
        /* R.5: what the sandcastle home-directory pattern (Sandbox call 31) matches. Nobody installs one here, so
         * it matches nothing, as on a Mac with none installed. */
        return 0;
    } else {
        *unsure |= ANX_UNSURE_VAR; /* "unsupported pattern variable": never matches (R.5) */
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

/* Runs pattern program g (gl bytes) over subject s (n bytes). 1 match (ACCEPT reached), 0 no match (R.7 a): a test
 * only sets or clears the flag; RETRY (0x0f) with the flag clear resumes at the one repeat-seek retry point (seeking
 * its byte again from just after the last find) or is no match; conditional jumps jump when the flag is clear,
 * counted from the jump's own first byte; seeks leave the cursor just after the byte found. ANX_RE_WORK when *work
 * (may be NULL) ran out. */
static inline int anx_pat_match(const struct anx_sbp *p, const uint8_t *g, uint32_t gl, const char *s, uint32_t n,
                                uint32_t *unsure, uint32_t *work) {
    uint32_t stk[ANX_PAT_BT];
    int sp = 0, flag = 1, steps = ANX_PAT_STEPS, rs = 0;
    uint32_t pc = 0, cur = 0, rs_pc = 0, rs_at = 0, spent = 0; /* spent: the subject bytes the last instruction read */
    uint8_t rs_x = 0;
    for (;;) {
        if (--steps < 0) {
            *unsure |= ANX_UNSURE_PATTERN;
            return 0;
        }
        if (pc >= gl) return 0; /* off the end */
        uint8_t c = g[pc];
        uint32_t l = anx_pat_len(g, pc, gl);
        if (!l) {
            *unsure |= ANX_UNSURE_PATTERN;
            return 0;
        }
        if (pc + l > gl) return 0;
        if (!anx_sb_spend(work, l + spent)) return ANX_RE_WORK;
        spent = 0;
        if (c >= 0x80 || c == 0x08) {
            pc += flag ? l : c >= 0x80 ? (uint32_t)(c & 0x7f) + 2 : (uint32_t)anx_le16(g + pc + 1) + 0x84;
            continue;
        }
        const uint32_t was = cur;
        if (c >= 0x40 || c == 0x04) {
            uint32_t k = c == 0x04 ? (uint32_t)g[pc + 1] + 0x41 : (uint32_t)(c & 0x3f) + 1;
            const uint8_t *lit = g + pc + (c == 0x04 ? 2 : 1);
            flag = n - cur >= k;
            for (uint32_t i = 0; i < k && flag; i++)
                if ((uint8_t)s[cur + i] != lit[i]) flag = 0;
            if (flag) cur += k;
        } else if (c >= 0x10 && c <= 0x1f) {
            flag = anx_pat_var(p, c & 0xf, s, n, &cur, unsure);
            spent = n - was;
        } else {
            switch (c) {
            case 0x00: flag = cur == n; break;
            case 0x01: flag = anx_pat_var(p, anx_le16(g + pc + 1), s, n, &cur, unsure), spent = n - was; break;
            case 0x02:
            case 0x03: {
                uint32_t k = cur;
                while (k < n && (uint8_t)s[k] != g[pc + 1]) k++;
                flag = k < n;
                spent = k - was;
                if (!flag) break;
                if (c == 0x03) {
                    if (rs || sp >= ANX_PAT_BT) return 0; /* one retry point only (R.7 a) */
                    rs = 1, rs_pc = pc + l, rs_at = k, rs_x = g[pc + 1];
                }
                cur = k + 1;
                break;
            }
            case 0x05:
                if (!sp) return 0;
                cur = stk[sp - 1];
                break;
            case 0x06:
                if (sp + rs >= ANX_PAT_BT) return 0;
                stk[sp++] = cur;
                break;
            case 0x07:
                if (!sp) return 0;
                sp--;
                break;
            case 0x0a: return 1;
            case 0x0b: {
                unsigned r = (g[pc + 1] & 0x7f) + 1u, rep = g[pc + 1] & 0x80, in;
                do {
                    in = 0;
                    if (cur < n)
                        for (unsigned i = 0; i < r && !in; i++)
                            in = (uint8_t)s[cur] >= g[pc + 2 + 2 * i] && (uint8_t)s[cur] <= g[pc + 3 + 2 * i];
                    if (in) cur++;
                } while (rep && in);
                spent = (cur - was) * r;
                flag = rep ? 0 : (int)in; /* the repeating form always leaves the flag clear */
                break;
            }
            case 0x0f:
                if (flag) break;
                if (!rs) return 0;
                {
                    uint32_t k = rs_at + 1;
                    while (k < n && (uint8_t)s[k] != rs_x) k++;
                    if (k >= n) return 0;
                    spent = k - rs_at;
                    rs_at = k, cur = k + 1, flag = 1, pc = rs_pc;
                }
                continue;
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

/* which subject a filter asks about (§2.7, F.8): V the file (vnode), N a name, U a number, S a socket, T a target
 * process, P the acting process, G global state, E the process's extensions, F its state/profile flags */
static inline char anx_sb_subject(int id) {
    static const char t[ANX_SB_FILTER_MAX + 2] =
        "?"
        "VVNVNNNSSNSSSTUU"  /* 0x01-0x10 */
        "NNNVVVEENGNNVPPP"  /* 0x11-0x20 */
        "NNNNUNPVVUPPNGUV"  /* 0x21-0x30 */
        "NNPUTUVVVVVUUPPP"  /* 0x31-0x40 */
        "UTUVNNUNUUUUUUUU"  /* 0x41-0x50 */
        "NUUUFPPPUVVUFUUU"  /* 0x51-0x60 */
        "NEEUUUTNNUVVEUNU"; /* 0x61-0x70 */
    return id >= 1 && id <= ANX_SB_FILTER_MAX ? t[id] : '?';
}

/* the subject of a type 6 filter (preference-domain, appleevent-destination, nvram-variable, asr-parser-name) in lower
 * case: the compiler stores those patterns in lower case and 27.3 matches them whatever the case. The other name filters
 * (global-name, right-name, ...) are exact. */
static inline void anx_sb_fold_name(int id, char *s) {
    if (anx_sb_type(id) != 6) return;
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}

/* string / pattern / regex filter over s: 1, 0, or ANX_FERR */
static inline int anx_sb_string_filter(const struct anx_sbp *p, const struct anx_sbq *q, int rx, uint16_t arg,
                                       const char *s, uint32_t n, int t, uint32_t *unsure) {
    uint32_t l;
    if (rx) {
        const uint8_t *re = arg < p->nregex ? anx_sbp_obj(p, anx_le16(p->b + p->t_regex + 2 * arg), &l) : 0;
        if (!re) return ANX_FERR(1); /* checked at load */
        int m;
        if (q->ws) {
            uint32_t need = anx_sb_spend(q->work, 1 + anx_le16(re + 4) / 4u) ? anx_re_ws_need(anx_le16(re + 4), anx_re_states(re)) : 0;
            uint32_t *ws = need ? q->ws_get(q->ws, need) : 0;
            m = ws ? anx_re_exec(re, s, n, ws, need, q->work) : need ? ANX_RE_NOMEM : ANX_RE_WORK;
            if (ws) q->ws_put(q->ws);
        } else
            m = anx_re_exec(re, s, n, q->re_ws, q->re_wsn, q->work);
        if (m == ANX_RE_WORK) *unsure |= ANX_UNSURE_WORK;
        return m < 0 ? ANX_FERR(12) : m;
    }
    if (t == 4) { /* a plain string: exact, case-sensitive */
        const char *str = anx_sbp_str(p, arg, &l);
        if (!str || l != n) return 0;
        if (!anx_sb_spend(q->work, n)) goto spent;
        for (uint32_t i = 0; i < n; i++)
            if (str[i] != s[i]) return 0;
        return 1;
    }
    const uint8_t *g = anx_sbp_obj(p, arg, &l);
    int m = g ? anx_pat_match(p, g, l, s, n, unsure, q->work) : 0;
    if (m >= 0) return m;
spent:
    *unsure |= ANX_UNSURE_WORK;
    return ANX_FERR(12);
}

/* profile-flag (0x5d, R.7 e): the tested name is in the enabled table of the profile or one of its bases. 1, 0, or
 * ANX_FERR when *work ran out */
static inline int anx_sb_profile_flag(const struct anx_sbp *p, uint16_t arg, uint32_t *work) {
    uint32_t tl, el;
    const char *t = arg < p->ntest ? anx_sbp_tab_str(p, p->t_test, arg, &tl) : 0;
    if (!t) return 0;
    for (const struct anx_sbp *b = p; b; b = b->base)
        for (unsigned i = 0; i < b->nen; i++) {
            const char *e = anx_sbp_tab_str(b, b->t_en, i, &el);
            uint32_t k = 0;
            if (!anx_sb_spend(work, e && el == tl ? 1 + tl : 1)) return ANX_FERR(12);
            if (!e || el != tl) continue;
            while (k < tl && e[k] == t[k]) k++;
            if (k == tl) return 1;
        }
    return 0;
}

/* a name asked about as filter id `asked` is what filter id tests: its own kind, and the name of an XPC service is a
 * global name too, not the other way round (27.3: (global-name "x") decides about XPC service x; launchd asks so for the
 * services inside a framework) */
static inline int anx_sb_names(int asked, int id) { return asked == id || (asked == ANX_F_XPC_SERVICE_NAME && id == ANX_F_GLOBAL_NAME); }

/* one filter node: 1 match, 0 not, or ANX_FERR (deny with that errno) */
static inline int anx_sb_filter(const struct anx_sbp *p, const struct anx_sbq *q, int id, int rx, uint16_t arg,
                                struct anx_sbr *r) {
    int t = anx_sb_type(id);
    char k = anx_sb_subject(id);
    /* a filter about a subject this question does not carry answers false (F.0) */
    if (k == 'V' && !q->path && !q->file) return 0;
    if (k == 'V' && !q->path && (id == 1 || id == 2 || id == 0x38 || id == 0x5b))
        return ANX_FERR(q->path_err ? q->path_err : 2);
    if (id == ANX_F_TARGET && q->target_rel) {
        if (!rx) return arg < 8 && (q->target_rel >> arg & 1);
        for (int v = 1; v < 8; v++)
            if ((q->target_rel >> v & 1) && anx_sbp_bitmask(p, arg, (uint64_t)v)) return 1;
        return 0;
    }
    if (k == 'S' || k == 'T') return 0; /* no socket questions, and no other target-process filter, are asked yet */
    if (id == ANX_F_PATH) return anx_sb_string_filter(p, q, rx, arg, q->path, q->plen, t, &r->unsure);
    if (id == ANX_F_VNODE_TYPE) {
        if (!q->vtype) goto ask;
        return rx ? anx_sbp_bitmask(p, arg, (uint64_t)q->vtype) : arg == q->vtype;
    }
    if (k == 'N') {
        if (!q->name || !anx_sb_names(q->name_id, id)) return 0;
        if (t == 4 || t == 5 || t == 6 || t == 7) return anx_sb_string_filter(p, q, rx, arg, q->name, q->nlen, t, &r->unsure);
        goto ask;
    }
    if (k == 'U') {
        if (!q->num_id || q->num_id != id) return 0;
        return rx ? anx_sbp_bitmask(p, arg, q->num) : arg == q->num;
    }
    if (id == ANX_F_PROFILE_FLAG) {
        int f = anx_sb_profile_flag(p, arg, q->work);
        if (f < 0) r->unsure |= ANX_UNSURE_WORK;
        return f;
    }
    if (id == ANX_F_STATE_FLAG) return 0; /* bits are set only by call 65 or an enable-state-flag modifier: neither here */
ask:
    if (!anx_sb_spend(q->work, ANX_SB_ASK_COST)) {
        r->unsure |= ANX_UNSURE_WORK;
        return ANX_FERR(12);
    }
    int m = q->filter ? q->filter(q->cx, p, id, rx, arg, &r->unsure) : -1;
    if (m == -1) {
        if (!r->unknown_filter) r->unknown_filter = (uint8_t)id, r->unknown_arg = rx ? 0xffff : arg;
        r->unsure |= ANX_UNSURE_FILTER;
        return 0;
    }
    return m;
}

/* a call-2 question that names no second process asks about the target itself: self, its own process group and
 * sandbox; initproc when it is launchd */
#define ANX_TGT_SELF(is_init) (uint8_t)((1u << 1) | (1u << 2) | (1u << 5) | ((is_init) ? 1u << 6 : 0))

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
        int m = anx_sb_filter(p, q, n[1] & 0x7f, n[1] & 0x80, anx_le16(n + 2), r);
        if (m < 0) { /* the subject data could not be fetched: deny with its errno, neither branch (F.0) */
            r->flags = ANX_A_DENY | ANX_A_REPORT;
            r->err = ANX_FERR_OF(m);
            r->node = (int)i;
            r->ferr_filter = (uint8_t)(n[1] & 0x7f);
            return;
        }
        uint32_t next = m ? anx_le16(n + 4) : anx_le16(n + 6);
        if (next <= i) next = p->nodes; /* checked at load; an invalid node if it ever happens */
        i = next;
    }
}

#define ANX_SB_CHAIN_MAX 8

/* One check for a process (§2.1 steps 3-5): platform (may be NULL: allow, as no platform profile of ours exists),
 * then own (NULL: not sandboxed) and its base chain while the answer is delegate. Returns r->err. */
static inline int anx_sb_check(const struct anx_sbp *platform, const struct anx_sbp *own, const struct anx_sbq *question,
                               struct anx_sbr *r) {
    uint32_t work = ANX_SB_WORK;
    struct anx_sbq own_q = *question, *q = &own_q;
    if (!q->work) q->work = &work;
    *r = (struct anx_sbr){ 0, 0, -1, 0, 0, 0, 0, 0 };
    if (platform) {
        anx_sb_walk(platform, q, r);
        if (r->flags & ANX_A_DELEGATE) { /* unresolved delegation in the platform profile: deny + report */
            r->flags = ANX_A_DENY | ANX_A_REPORT;
            r->err = 1;
        }
        if (r->err || (r->flags & ANX_A_AUTHORITY)) return r->err;
    }
    if (!own) return r->err;
    struct anx_sbr o = { 0, 0, -1, 1, r->unsure, 0, 0, 0 };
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
/* ---- the subject path (R.4 steps 2 and 3; step 4, the case fold, is the kernel's utf8 function) ---- */
#define ANX_ENOTSUP 45

/* _path_simplify for a string path: must start with '/', runs of '/' collapsed, "/./" removed, "/x/.." drops x,
 * trailing '/' removed ("/" stays). Writes out (cap bytes, NUL-terminated); its length, or -45 (not absolute) or
 * -63 (too long). *dotdot set when a ".." was traversed. */
static inline int anx_path_simplify(const char *in, uint32_t n, char *out, uint32_t cap, int *dotdot) {
    uint32_t o = 0, i = 0;
    if (!n || in[0] != '/') return -ANX_ENOTSUP;
    if (cap < 2) return -63;
    while (i < n) {
        while (i < n && in[i] == '/') i++;
        uint32_t b = i;
        while (i < n && in[i] != '/') i++;
        uint32_t l = i - b;
        if (!l || (l == 1 && in[b] == '.')) continue;
        if (l == 2 && in[b] == '.' && in[b + 1] == '.') {
            if (dotdot) *dotdot = 1;
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--; /* the '/' before it */
            continue;
        }
        if (o + 1 + l + 1 > cap) return -63;
        out[o++] = '/';
        for (uint32_t k = 0; k < l; k++) out[o++] = in[b + k];
    }
    if (!o) out[o++] = '/';
    out[o] = 0;
    return (int)o;
}

/* root translation: a leading /System/Volumes/Data (any case) is removed, in place; the bare prefix becomes "/".
 * The new length. */
static inline uint32_t anx_path_strip_data(char *s, uint32_t n) {
    static const char pre[] = "/system/volumes/data";
    const uint32_t pl = sizeof pre - 1;
    if (n < pl) return n;
    for (uint32_t i = 0; i < pl; i++)
        if (anx_lc(s[i]) != pre[i]) return n;
    if (n == pl) {
        s[0] = '/', s[1] = 0;
        return 1;
    }
    if (s[pl] != '/') return n;
    for (uint32_t i = pl; i <= n; i++) s[i - pl] = s[i];
    return n - pl;
}
#endif
