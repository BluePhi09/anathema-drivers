/* Goes through the tags of the XML in a code signature. One walker for both who read these bytes, so that they always see
 * the same dictionary: devid.c, which judges a program's entitlements at exec, and amfi_rules.c, which answers the kernel's
 * questions about them.
 * It reads what codesign and Apple's plist writer write and refuses the rest: attributes on anything but <plist>, a
 * declaration or processing instruction other than <?xml ...?> and <!DOCTYPE ...> before the first tag, and a '<' inside
 * a tag. White space inside tags and comments between them are fine, as on a Mac. No calls, no allocation. */
#ifndef ANX_XML_WALK_H
#define ANX_XML_WALK_H
#include <stddef.h>
#include <stdint.h>

struct ptree;
struct xp {
    const uint8_t *p, *end;
    struct ptree *t; /* devid.c's */
    int code;        /* devid.c's */
    int in;          /* a tag was read: no declaration may follow */
};

static int xws(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
/* the n bytes at s are the string w / start with it */
static int xstarts(const uint8_t *s, size_t n, const char *w) {
    for (; *w; s++, w++, n--)
        if (!n || *s != (uint8_t)*w) return 0;
    return 1;
}
static int xis(const uint8_t *s, size_t n, const char *w) {
    size_t i = 0;
    while (w[i]) i++;
    return i == n && xstarts(s, n, w);
}
#define XSTARTS(x, w) xstarts((x)->p, (size_t)((x)->end - (x)->p), w)

/* white space and comments; before the first tag also the XML declaration and the DOCTYPE */
static int xskip(struct xp *x) {
    for (;;) {
        while (x->p < x->end && xws(*x->p)) x->p++;
        if (XSTARTS(x, "<!--")) {
            for (x->p += 4; !XSTARTS(x, "-->"); x->p++)
                if (x->p == x->end) return -1;
            x->p += 3;
        } else if (XSTARTS(x, "<?") || XSTARTS(x, "<!")) {
            int decl = x->p[1] == '?';
            if (x->in || !XSTARTS(x, decl ? "<?xml" : "<!DOCTYPE")) return -1;
            for (x->p++; x->p < x->end && *x->p != '>'; x->p++)
                if (*x->p == '<' || *x->p == '[') return -1; /* '[': an internal DTD subset */
            if (x->p == x->end || (decl && x->p[-1] != '?')) return -1;
            x->p++;
        } else
            return 0;
    }
}
/* the next tag: kind 0 <name>, 1 </name>, 2 <name/> */
static int xtag(struct xp *x, const uint8_t **name, size_t *nl, int *kind) {
    const uint8_t *q;
    if (xskip(x)) return -1;
    q = x->p;
    if (q == x->end || *q++ != '<') return -1;
    x->in = 1;
    *kind = 0;
    if (q < x->end && *q == '/') *kind = 1, q++;
    *name = q;
    while (q < x->end && *q != '>' && *q != '/' && !xws(*q)) q++;
    *nl = (size_t)(q - *name);
    for (; q < x->end && *q != '>'; q++) {
        if (xws(*q) || (*q == '/' && q + 1 < x->end && q[1] == '>' && !*kind)) continue;
        /* the kernel's parser knows ID and IDREF ("the value given there"), others leave them out */
        if (*q == '<' || *kind || !xis(*name, *nl, "plist")) return -1;
    }
    if (q == x->end || !*nl) return -1;
    if (q[-1] == '/') *kind = 2;
    x->p = q + 1;
    return 0;
}
#endif
