/* Reads an XML property list as strictly as code signing needs: comments, white space inside tags, character references,
 * no key twice (but see xml_plist), nothing that two parsers could read in two ways. For the kexts that decide by a signature's entitlements:
 * a search for "<key>name</key>" misses legal spellings the kernel's own parser accepts, and a missed key means "not held".
 * This is the reader of AnathemaAMFI's devid.c (names, limits and all), moved to where AnathemaSandbox can use it too, plus
 * the rule about attributes. Give both the one copy when they are in one tree. The includer may set PV_MAX (values in one
 * plist), PV_KEY_MAX and PV_ARENA (bytes of text with references in it). No kernel calls, recursion at most PV_DEPTH. */
#ifndef ANX_SHARED_PLIST_H
#define ANX_SHARED_PLIST_H
#include <stddef.h>
#include <stdint.h>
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
static void zero(void *p, size_t n) {
    u8 *d = p;
    while (n--) *d++ = 0;
}
static int is(const u8 *k, size_t n, const char *s) {
    size_t i;
    for (i = 0; s[i]; i++)
        if (i >= n || k[i] != (u8)s[i]) return 0;
    return i == n;
}

enum { PV_DICT = 1, PV_ARRAY, PV_STRING, PV_TRUE, PV_FALSE, PV_INT, PV_DATA, PV_DATE, PV_REAL };
#ifndef PV_MAX
#define PV_MAX 1024
#endif
#ifndef PV_ARENA
#define PV_ARENA 8192
#endif
#define PV_DEPTH 16
#ifndef PV_KEY_MAX
#define PV_KEY_MAX 1024 /* bytes of a dict key: each is compared with every key before it */
#endif
struct pv {
    const u8 *s;
    size_t n;
    int64_t i;
    int child, next, count; /* first child, next sibling (-1: none), number of children (a dict counts keys and values) */
    u8 type, b64;
};
/* A dict's children alternate key (a string) and value. Strings point into the input, or into the arena when a reference
 * had to be decoded; <data> keeps its base64 text (b64 = 1). */
struct ptree {
    struct pv v[PV_MAX];
    int nv;
    size_t na;
    u8 arena[PV_ARENA];
};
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
/* the same value: type and contents, entries in the same order */
static int pv_same(const struct ptree *t, int a, int b) {
    int i, j;
    if (t->v[a].type != t->v[b].type || t->v[a].count != t->v[b].count || t->v[a].i != t->v[b].i ||
        !eq(t->v[a].s, t->v[a].n, t->v[b].s, t->v[b].n))
        return 0;
    for (i = t->v[a].child, j = t->v[b].child; i >= 0 && j >= 0; i = t->v[i].next, j = t->v[j].next)
        if (!pv_same(t, i, j)) return 0;
    return i < 0 && j < 0;
}
/* XML plist (what Apple's writer emits: no CDATA, no comments inside values, no internal DTD subset) */
struct xp {
    const u8 *p, *end;
    struct ptree *t;
};
static int xws(u8 c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static const u8 *xfind(const u8 *p, const u8 *end, const char *s, size_t n) {
    for (; (size_t)(end - p) >= n; p++)
        if (eq(p, n, (const u8 *)s, n)) return p;
    return 0;
}
/* white space, comments, the XML declaration and the DOCTYPE */
static int xskip(struct xp *x) {
    for (;;) {
        const u8 *e;
        while (x->p < x->end && xws(*x->p)) x->p++;
        if (x->end - x->p >= 4 && eq(x->p, 4, (const u8 *)"<!--", 4)) {
            if (!(e = xfind(x->p + 4, x->end, "-->", 3))) return -1;
            x->p = e + 3;
        } else if (x->end - x->p >= 2 && x->p[0] == '<' && (x->p[1] == '?' || x->p[1] == '!')) {
            for (e = x->p; e < x->end && *e != '>'; e++)
                if (*e == '[') return -1;
            if (e == x->end) return -1;
            x->p = e + 1;
        } else
            return 0;
    }
}
/* the next tag: kind 0 <name ...>, 1 </name>, 2 <name/> */
static int xtag(struct xp *x, const u8 **name, size_t *nl, int *kind) {
    const u8 *q;
    if (xskip(x)) return -1;
    q = x->p;
    if (q == x->end || *q++ != '<') return -1;
    *kind = 0;
    if (q < x->end && *q == '/') *kind = 1, q++;
    *name = q;
    while (q < x->end && *q != '>' && *q != '/' && !xws(*q)) q++;
    *nl = (size_t)(q - *name);
    /* attributes: only <plist version="1.0"> has any. The kernel's own parser knows ID and IDREF ("the value given
     * there"), others leave them out: a value two readers see differently is refused */
    while (q < x->end && *q != '>') {
        if (!xws(*q) && !(*q == '/' && q + 1 < x->end && q[1] == '>') && !is(*name, *nl, "plist")) return -1;
        q++;
    }
    if (q == x->end || !*nl) return -1;
    if (q[-1] == '/') {
        if (*kind) return -1;
        *kind = 2;
    }
    x->p = q + 1;
    return 0;
}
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
            int c, again = -1;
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
                if (n > PV_KEY_MAX) return -1;
                again = depth ? -1 : pv_get_n(x->t, v, s, n);
                if (again < 0 && pv_add(x->t, v, &last, c, 1)) return -1;
            }
            if ((c = xval(x, depth + 1)) < 0) return -1;
            if (again >= 0) {
                if (!pv_same(x->t, again, c)) return -1; /* says two things */
            } else if (pv_add(x->t, v, &last, c, 0))
                return -1;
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
/* the root value of an XML plist, or -1; trailing white space and NULs (a signature's padding) are allowed. The outermost
 * dict may name a key again with the same value (KeePassXC 2.5's entitlements do, and it runs on 27.3 and past
 * AnathemaAMFI): all readers see the same then. With another value it is refused. */
static int xml_plist(struct ptree *t, const u8 *d, size_t n) {
    struct xp x = {d, d + n, t}, root;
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
#endif
