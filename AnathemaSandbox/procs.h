/* AnathemaSandbox: which processes are sandboxed and which container each has (sec-cleanroom spec/10). Real Sandbox
 * keeps this in the credential's label; here it is a table by process, with the same life: made when the process gets a
 * profile (call 0/1) or a container (call 66), inherited by a fork child, kept over exec, gone at exit.
 * No kernel calls except the ones the includer defines, so tests/procs_test.c runs it on the host:
 *   anx_mem_alloc(size) (zeroed, may be NULL), anx_mem_free(p, size). The caller holds the lock around every function. */
#ifndef ANX_PROCS_H
#define ANX_PROCS_H
#include <stdint.h>
#include <stddef.h>
#include "sbeval.h"
#include "ext.h"

/* A parsed profile and its bytes. Byte-identical profiles share one (spec/14 §1.8); it lives while a process uses it. */
struct anx_prof {
    struct anx_prof *next;
    int refs;
    uint32_t len;
    uint64_t hash;
    struct anx_sbp sbp;
    uint8_t blob[];
};

/* a container path, shared by a process and its fork children */
struct anx_ctr {
    int refs;
    uint32_t len; /* without the NUL */
    char path[];
};

struct anx_proc {
    struct anx_proc *next;
    uint64_t uid; /* the kernel's unique id: never reused, an exec keeps it */
    int pid;
    struct anx_ctr *ctr; /* NULL: no container */
    struct anx_prof *prof; /* the profile it runs (call 0), NULL: none evaluated */
    uint8_t sbx;           /* it has a sandbox: call 0 or 1, or a sandboxed parent */
    struct anx_exts ext;   /* the extensions it consumed (spec/14 §3.3): its own copy after a fork, kept over exec */
};
#define ANX_PROC_BUCKETS 64
struct anx_procs {
    struct anx_proc *b[ANX_PROC_BUCKETS];
    int count;
    struct anx_prof *profs; /* every profile some process runs */
    int with_prof;          /* processes that run one: 0 = no hook has anything to evaluate */
};

static inline uint64_t anx_prof_hash(const uint8_t *b, uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < len; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

/* the loaded profile with exactly these bytes, with one more reference, or NULL */
static inline struct anx_prof *anx_prof_find(struct anx_procs *t, const uint8_t *b, uint32_t len, uint64_t hash) {
    for (struct anx_prof *p = t->profs; p; p = p->next) {
        if (p->hash != hash || p->len != len) continue;
        uint32_t i = 0;
        while (i < len && p->blob[i] == b[i]) i++;
        if (i == len) {
            p->refs++;
            return p;
        }
    }
    return 0;
}

/* a new profile (refs 1, already parsed) joins the list */
static inline void anx_prof_insert(struct anx_procs *t, struct anx_prof *p) {
    p->next = t->profs;
    t->profs = p;
}

static inline void anx_prof_drop(struct anx_procs *t, struct anx_prof *p) {
    if (!p || --p->refs) return;
    for (struct anx_prof **at = &t->profs; *at; at = &(*at)->next)
        if (*at == p) {
            *at = p->next;
            break;
        }
    anx_mem_free(p, sizeof *p + p->len);
}

static struct anx_proc *anx_proc_get(struct anx_procs *t, uint64_t uid) {
    for (struct anx_proc *e = t->b[uid % ANX_PROC_BUCKETS]; e; e = e->next)
        if (e->uid == uid) return e;
    return 0;
}

static struct anx_proc *anx_proc_add(struct anx_procs *t, uint64_t uid, int pid) {
    struct anx_proc *e = anx_proc_get(t, uid);
    if (e || !(e = anx_mem_alloc(sizeof *e))) return e;
    e->uid = uid;
    e->pid = pid;
    e->next = t->b[uid % ANX_PROC_BUCKETS];
    t->b[uid % ANX_PROC_BUCKETS] = e;
    t->count++;
    return e;
}

static struct anx_ctr *anx_ctr_new(const char *path, uint32_t len) {
    struct anx_ctr *c = anx_mem_alloc(sizeof *c + len + 1);
    if (!c) return 0;
    c->refs = 1;
    c->len = len;
    for (uint32_t i = 0; i < len; i++) c->path[i] = path[i];
    return c;
}

static void anx_ctr_drop(struct anx_ctr *c) {
    if (c && !--c->refs) anx_mem_free(c, sizeof *c + c->len + 1);
}

static void anx_proc_del(struct anx_procs *t, uint64_t uid) {
    for (struct anx_proc **at = &t->b[uid % ANX_PROC_BUCKETS]; *at; at = &(*at)->next) {
        struct anx_proc *e = *at;
        if (e->uid != uid) continue;
        *at = e->next;
        t->count--;
        anx_ctr_drop(e->ctr);
        anx_ext_free_all(&e->ext);
        if (e->prof) t->with_prof--;
        anx_prof_drop(t, e->prof);
        anx_mem_free(e, sizeof *e);
        return;
    }
}

/* the child of a sandboxed process is in the same sandbox and container; -1: no memory */
static int anx_proc_fork(struct anx_procs *t, uint64_t parent, uint64_t child, int child_pid) {
    struct anx_proc *p = anx_proc_get(t, parent), *c;
    if (!p || parent == child) return 0;
    if (!p->sbx && !p->ctr && !p->prof) return 0; /* an entry that only holds extensions: the child starts clean */
    if (!(c = anx_proc_add(t, child, child_pid))) return -1;
    if (!c->ctr && p->ctr) {
        c->ctr = p->ctr;
        c->ctr->refs++;
    }
    if (!c->prof && p->prof) {
        c->prof = p->prof;
        c->prof->refs++;
        t->with_prof++;
    }
    c->sbx |= p->sbx;
    if (!c->ext.head && anx_ext_copy(&c->ext, &p->ext)) return -1;
    return 0;
}

/* Call 0 for process uid with profile prof (spec/14 §1.8): the same profile object again is 0 and changes nothing;
 * a process that already has a sandbox is EPERM (forbidden-sandbox-reinit) when enforcing; otherwise it now runs
 * prof. In report mode a reinit keeps the first profile (or takes this one when it had none we could evaluate).
 * *what: 0 new, 1 same, 2 reinit. 0, EPERM (1) or ENOMEM (12). The caller keeps its own reference to prof. */
#define ANX_APPLY_NEW 0
#define ANX_APPLY_SAME 1
#define ANX_APPLY_REINIT 2
static inline int anx_proc_apply(struct anx_procs *t, uint64_t uid, int pid, struct anx_prof *prof, int enforce, int *what) {
    struct anx_proc *e = anx_proc_add(t, uid, pid);
    if (!e) return 12;
    if (prof && e->prof == prof) {
        *what = ANX_APPLY_SAME;
        return 0;
    }
    *what = e->sbx ? ANX_APPLY_REINIT : ANX_APPLY_NEW;
    if (e->sbx && enforce) return 1;
    e->sbx = 1;
    if (prof && !e->prof) {
        e->prof = prof;
        prof->refs++;
        t->with_prof++;
    }
    return 0;
}
#endif
