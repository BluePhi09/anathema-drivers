/* AnathemaSandbox: call 21, sandbox_check_bulk: one operation, one target process, many files by (file id, volume id),
 * one answer byte per file. mds asks it about the hits of a program that searches (mdfind, an app; not for the Spotlight
 * window and Finder) and sets the bytes to "refused" first, so a success without answers loses every hit.
 * Written from the clean room's spec/22 and measured on genuine 27.3; where the two differ the
 * measurement counts (the second word is the pid version, not the unique id). This is the call without the kernel, so
 * tests/calls_test.c runs it on the host; what decides about a file is in sandbox.c, anx_check_bulk. */
#ifndef ANX_BULK_H
#define ANX_BULK_H
#include <stdint.h>
#include "calls.h"

struct anx_bulk_req {
    uint64_t pid, pidversion, op /* its name */, flags /* no value changes an answer on genuine 27.3 */, count;
    uint64_t items /* count of struct anx_bulk_item */, reply /* OUT: count bytes */;
};
struct anx_bulk_item {
    uint64_t oid;
    int32_t fsid[2];
};
_Static_assert(sizeof(struct anx_bulk_req) == 0x38 && sizeof(struct anx_bulk_item) == 16, "call 21's layout");
#define ANX_BULK_OP_MAX 53      /* the name with its NUL; longer is ENAMETOOLONG */
/* genuine takes 2^22 files and says EINVAL for more, ENOMEM from 2^27 on */
#define ANX_BULK_MAX (1u << 22)
#define ANX_BULK_NOMEM (1u << 27)
#define ANX_BULK_PART 4096 /* items are copied in in parts, so a full call holds 4 MB here, not 68 */
#define ANX_EPERM 1
#define ANX_ESRCH 3
#define ANX_EINTR 4
#define ANX_ENOMEM 12
#define ANX_ERANGE 34

/* what the flow needs from the kernel; v is the caller's. Every int is 0 or an errno unless said otherwise. */
struct anx_bulk_io {
    int (*in)(uint64_t u, void *k, unsigned long n);
    int (*instr)(uint64_t u, char *k, unsigned long cap);
    int (*out)(const void *k, uint64_t u, unsigned long n);
    void *(*alloc)(unsigned long n);
    void (*free)(void *p, unsigned long n);
    int (*target)(void *v, int pid, uint32_t pidversion); /* finds and holds the target; `done` is called iff this gave 0 */
    int (*still)(void *v);     /* 1: the target is still that process, running that program */
    int (*enforced)(void *v);  /* 1: the target has a sandbox, and it is enforced */
    int (*op)(const char *name); /* the operation's number, -1 unknown */
    int (*may_ask)(void *v);   /* the caller's own sandbox lets it ask */
    int (*item)(void *v, int op, const struct anx_bulk_item *it); /* 0 allowed */
    int (*stop)(void *v);      /* 1: the caller is being killed */
    void (*done)(void *v);
};

/* an item's answer as a byte: an errno whose low byte is 0 must not read as "allowed" */
static inline uint8_t anx_bulk_byte(int e) { return !e ? 0 : (e & 0xff) ? (uint8_t)e : ANX_EPERM; }

/* The call. Request, name and every item are copied in once and never read again; nothing is written unless every item
 * has its answer and the target is still there. The order of the checks is genuine 27.3's, measured. */
static inline int anx_bulk_run(const struct anx_bulk_io *io, void *v, uint64_t arg) {
    struct anx_bulk_req r;
    int e = io->in(arg, &r, sizeof r);
    if (e) return e;
    if (!r.op || !r.items || !r.reply || !r.count) return ANX_EINVAL;
    if (r.count >> 60) return ANX_ERANGE;
    if (r.pid > 0x7fffffff || r.pidversion > 0xffffffffu) return ANX_ESRCH;
    if ((e = io->target(v, (int)r.pid, (uint32_t)r.pidversion))) return e;
    char op[ANX_BULK_OP_MAX];
    struct anx_bulk_item *it = 0;
    uint8_t *ans = 0;
    int n = -1;
    static const char fb[] = "forbidden-";
    uint64_t part = r.count < ANX_BULK_PART ? r.count : ANX_BULK_PART;
    unsigned k = 0;
    if (r.count >= ANX_BULK_NOMEM) {
        e = ANX_ENOMEM;
        goto out;
    }
    if ((e = io->instr(r.op, op, sizeof op))) goto out;
    while (fb[k] && op[k] == fb[k]) k++;
    if ((fb[k] && (n = io->op(op)) < 0) || r.count > ANX_BULK_MAX) {
        e = ANX_EINVAL;
        goto out;
    }
    if (!(it = io->alloc(part * sizeof *it)) || !(ans = io->alloc(r.count))) {
        e = ANX_ENOMEM;
        goto out;
    }
    if (!fb[k]) {
        /* "forbidden-...": refused to a process whose sandbox is enforced, the items are not looked at */
        uint8_t b = io->enforced(v) ? ANX_EPERM : 0;
        for (uint64_t i = 0; i < r.count; i++) ans[i] = b;
    } else {
        for (uint64_t i = 0; i < r.count; i++) {
            uint64_t at = i % ANX_BULK_PART, left = r.count - i;
            if (!at && (e = io->in(r.items + i * sizeof *it, it, (left < part ? left : part) * sizeof *it))) goto out;
            if (!i && (e = io->may_ask(v))) goto out;
            if (!(i & 0xff) && io->stop(v)) {
                e = ANX_EINTR;
                goto out;
            }
            ans[i] = anx_bulk_byte(io->item(v, n, &it[at]));
        }
    }
    /* a target that left (or runs another program now) took its sandbox with it: what was found after that is worthless */
    e = io->still(v) ? io->out(ans, r.reply, r.count) : ANX_ESRCH;
out:
    if (it) io->free(it, part * sizeof *it);
    if (ans) io->free(ans, r.count);
    io->done(v);
    return e;
}
#endif
