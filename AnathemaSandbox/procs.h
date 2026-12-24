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

/* the kind of extension that can name a subject of filter id name_id */
static inline int anx_ext_kind_of(int name_id) {
    switch (name_id) {
    case ANX_F_GLOBAL_NAME: case ANX_F_LOCAL_NAME: case ANX_F_XPC_SERVICE_NAME: return ANX_EXT_MACH;
    case 0x11: case 0x13: return ANX_EXT_IOKIT;
    default: return anx_sb_type(name_id) == 6 ? ANX_EXT_GENERIC | ANX_EXT_ANYCASE : ANX_EXT_GENERIC; /* 6: asked in lower case */
    }
}

/* what the issuer's own sandbox is asked before a token is made (spec/14 §3.1, spec/19 §3): file-, mach-, iokit- or
 * generic-issue-extension for that path or name. The request's flags and the issuer's entitlements are no part of it. */
static inline void anx_ext_issue_question(struct anx_sbq *q, int type, const char *path, uint32_t plen, int vtype, const char *name) {
    static const int ops[4] = { 18, 99, 66, 62 };
    q->op = ops[type & 3];
    if (type == ANX_EXT_FILE) q->file = 1, q->path = path, q->plen = plen, q->vtype = vtype;
    else if (name) q->name = name, q->nlen = (uint32_t)strlen(name), q->name_id = type == ANX_EXT_MACH ? 6 : type == ANX_EXT_IOKIT ? 0x11 : 0;
}

/* A parsed profile and its bytes. Byte-identical profiles share one (spec/14 §1.8); it lives while a process uses it. */
struct anx_prof {
    struct anx_prof *next;
    int refs;
    uint32_t len;
    uint64_t hash;   /* its name in the log */
    uint8_t sha[32]; /* tells it from every other one */
    int acct;        /* who pays for it: the user of the first program that loaded it (ext.h) */
    struct anx_sbp sbp;
    uint8_t blob[];
};

/* a string and its length */
struct anx_str {
    char *s; /* NUL-terminated; NULL: none */
    uint32_t n; /* without the NUL */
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
    uint8_t own;           /* its profile is one a program that is not the system's put on itself (or a parent did): enforced (sandbox.c, anx_own_rule) */
    struct anx_exts ext;   /* the extensions it consumed (spec/14 §3.3): shared after a fork until one changes, kept over exec */
    /* the exec's "Sandbox" attribute for an app-sandboxed process (spec/17 §1.3 c): the profile name and container id
     * secinitd reads with call 51. NULL: none. Not inherited by a fork child; the next exec with an attribute replaces it. */
    struct anx_str sa_name, sa_ctr;
    /* the length of its XML entitlements, what one entitlement filter has to read (sandbox.c), for pid version ents_ver - 1 */
    uint32_t ents_len, ents_ver;
};
#define ANX_PROC_BUCKETS 64
struct anx_procs {
    struct anx_proc *b[ANX_PROC_BUCKETS];
    int count;
    struct anx_prof *profs; /* every profile some process runs */
    int with_prof;          /* processes that run one: 0 = no hook has anything to evaluate */
    struct anx_proc *spare; /* empty entries for fork children (anx_proc_reserve) */
    int nspare;
};
#define ANX_SPARE_MAX 1024 /* forks under way at once; one that fails leaves its entry to the next */

static inline uint64_t anx_prof_hash(const uint8_t *b, uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < len; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

/* A profile's two hashes, made without the lock. The bytes themselves are never compared: a program can make many long
 * profiles with one FNV hash, and every other process would wait while they are read. */
static inline void anx_prof_name(struct anx_prof *p) {
    struct anx_sha s;
    p->hash = anx_prof_hash(p->blob, p->len);
    anx_sha_init(&s);
    anx_sha_update(&s, p->blob, p->len);
    anx_sha_final(&s, p->sha);
}
/* room for a profile of len bytes in user uid's account, before it is copied in: 0 with *acct, or ENOMEM (12) */
static inline int anx_prof_pay(uint32_t uid, uint32_t len, int *acct) {
    *acct = anx_acct_open(uid);
    if (!anx_acct_take(*acct, sizeof(struct anx_prof) + len)) return 0;
    anx_acct_close(*acct);
    return 12;
}
static inline void anx_prof_unpay(int acct, uint32_t len) {
    anx_acct_give(acct, sizeof(struct anx_prof) + len);
    anx_acct_close(acct);
}

/* the loaded profile with the same bytes as n (anx_prof_name was called), with one more reference, or NULL */
static inline struct anx_prof *anx_prof_find(struct anx_procs *t, const struct anx_prof *n) {
    for (struct anx_prof *p = t->profs; p; p = p->next) {
        if (p->hash != n->hash || p->len != n->len) continue;
        int i = 0;
        while (i < 32 && p->sha[i] == n->sha[i]) i++;
        if (i == 32) {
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
    anx_prof_unpay(p->acct, p->len);
    anx_mem_free(p, sizeof *p + p->len);
}

static struct anx_proc *anx_proc_get(struct anx_procs *t, uint64_t uid) {
    for (struct anx_proc *e = t->b[uid % ANX_PROC_BUCKETS]; e; e = e->next)
        if (e->uid == uid) return e;
    return 0;
}

static struct anx_proc *anx_proc_put(struct anx_procs *t, struct anx_proc *e, uint64_t uid, int pid) {
    e->uid = uid;
    e->pid = pid;
    e->next = t->b[uid % ANX_PROC_BUCKETS];
    t->b[uid % ANX_PROC_BUCKETS] = e;
    t->count++;
    return e;
}
static struct anx_proc *anx_proc_add(struct anx_procs *t, uint64_t uid, int pid) {
    struct anx_proc *e = anx_proc_get(t, uid);
    return e || !(e = anx_mem_alloc(sizeof *e)) ? e : anx_proc_put(t, e, uid, pid);
}

/* does a fork child of e inherit anything? An entry that only holds extensions or a stash: no, the child starts clean */
static inline int anx_proc_inherits(const struct anx_proc *e) { return e && (e->sbx || e->ctr || e->prof); }

/* Before process uid forks: an entry is put by for the child, because the hook that gives the child its sandbox cannot
 * refuse the fork any more. 0, or ENOMEM (12): then the fork has to be refused. */
static inline int anx_proc_reserve(struct anx_procs *t, uint64_t uid) {
    if (!anx_proc_inherits(anx_proc_get(t, uid)) || t->nspare >= ANX_SPARE_MAX) return 0;
    struct anx_proc *e = anx_mem_alloc(sizeof *e);
    if (!e) return 12;
    e->next = t->spare;
    t->spare = e;
    t->nspare++;
    return 0;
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

/* n bytes of s; n 0: none. 0, or ENOMEM (12) */
static inline int anx_str_set(struct anx_str *d, const char *s, uint32_t n) {
    if (!n) return 0;
    if (!(d->s = anx_mem_alloc((size_t)n + 1))) return 12;
    for (uint32_t i = 0; i < n; i++) d->s[i] = s[i];
    d->n = n;
    return 0;
}
static inline void anx_str_free(struct anx_str *d) {
    if (d->s) anx_mem_free(d->s, (size_t)d->n + 1);
    d->s = 0, d->n = 0;
}
static inline void anx_proc_unstash(struct anx_proc *e) {
    anx_str_free(&e->sa_name);
    anx_str_free(&e->sa_ctr);
}
/* keeps an exec's name and container id (either may be empty) for call 51: 0 or ENOMEM (12); the old stash goes */
static inline int anx_proc_stash(struct anx_procs *t, uint64_t uid, int pid, const char *name, uint32_t nlen, const char *ctr, uint32_t clen) {
    struct anx_proc *e = anx_proc_add(t, uid, pid);
    if (!e) return 12;
    anx_proc_unstash(e);
    if (anx_str_set(&e->sa_name, name, nlen) || anx_str_set(&e->sa_ctr, ctr, clen)) {
        anx_proc_unstash(e);
        return 12;
    }
    return 0;
}
/* call 51's string for selector sel: 0 with *s, EINVAL (22) for another selector, ENODATA (96) for none */
static inline int anx_call51_pick(const struct anx_proc *e, uint64_t sel, const char **s) {
    if (sel > 1) return 22;
    *s = !e ? 0 : sel ? e->sa_ctr.s : e->sa_name.s;
    return *s && **s ? 0 : 96;
}

/* The protected app containers (spec/17 §2.3): directories registered with call 75, by normalized path. */
struct anx_pac {
    struct anx_pac *next;
    uint32_t len;
    char path[];
};
#define ANX_PAC_MAX 4096
/* 0, EEXIST (17) when it is there, ENOMEM (12) */
static inline int anx_pac_add(struct anx_pac **head, int *count, const char *path, uint32_t len) {
    for (struct anx_pac *c = *head; c; c = c->next) {
        uint32_t i = 0;
        if (c->len != len) continue;
        while (i < len && c->path[i] == path[i]) i++;
        if (i == len) return 17;
    }
    struct anx_pac *n = *count < ANX_PAC_MAX ? anx_mem_alloc(sizeof *n + len + 1) : 0;
    if (!n) return 12;
    n->len = len;
    for (uint32_t i = 0; i < len; i++) n->path[i] = path[i];
    n->next = *head;
    *head = n;
    (*count)++;
    return 0;
}

static void anx_proc_del(struct anx_procs *t, uint64_t uid) {
    for (struct anx_proc **at = &t->b[uid % ANX_PROC_BUCKETS]; *at; at = &(*at)->next) {
        struct anx_proc *e = *at;
        if (e->uid != uid) continue;
        *at = e->next;
        t->count--;
        anx_ctr_drop(e->ctr);
        anx_proc_unstash(e);
        anx_ext_free_all(&e->ext);
        if (e->prof) t->with_prof--;
        anx_prof_drop(t, e->prof);
        anx_mem_free(e, sizeof *e);
        return;
    }
}

/* the child of a sandboxed process is in the same sandbox and container; -1: no memory (and nothing put by) */
static int anx_proc_fork(struct anx_procs *t, uint64_t parent, uint64_t child, int child_pid) {
    struct anx_proc *p = anx_proc_get(t, parent), *c;
    if (!p || parent == child) return 0;
    if (!anx_proc_inherits(p)) return 0;
    if (!(c = anx_proc_get(t, child))) {
        if ((c = t->spare)) t->spare = c->next, t->nspare--;
        else if (!(c = anx_mem_alloc(sizeof *c))) return -1;
        anx_proc_put(t, c, child, child_pid);
    }
    if (!c->ctr && p->ctr) {
        c->ctr = p->ctr;
        c->ctr->refs++;
    }
    if (!c->prof && p->prof) {
        c->prof = p->prof;
        c->prof->refs++;
        t->with_prof++;
        c->own = p->own;
    }
    c->sbx |= p->sbx;
    if (!c->ext.s) anx_ext_share(&c->ext, &p->ext), c->ext.uid = p->ext.uid;
    return 0;
}

/* Call 0 for process uid with profile prof (spec/14 §1.8): the same profile object again is 0 and changes nothing;
 * a process that already has a sandbox is EPERM (forbidden-sandbox-reinit) when enforcing; otherwise it now runs
 * prof. In report mode a reinit keeps the first profile (or takes this one when it had none we could evaluate).
 * own: the program put prof on itself and is held to it from now on, as are its children.
 * *what: 0 new, 1 same, 2 reinit. 0, EPERM (1) or ENOMEM (12). The caller keeps its own reference to prof. */
#define ANX_APPLY_NEW 0
#define ANX_APPLY_SAME 1
#define ANX_APPLY_REINIT 2
static inline int anx_proc_apply(struct anx_procs *t, uint64_t uid, int pid, struct anx_prof *prof, int enforce, int own, int *what) {
    struct anx_proc *e = anx_proc_add(t, uid, pid);
    if (!e) return 12;
    if (prof && e->prof == prof) {
        *what = ANX_APPLY_SAME;
        return 0;
    }
    *what = e->sbx ? ANX_APPLY_REINIT : ANX_APPLY_NEW;
    if (e->sbx && (enforce || e->own)) return 1;
    e->sbx = 1;
    if (prof && !e->prof) {
        e->own = own && *what == ANX_APPLY_NEW;
        e->prof = prof;
        prof->refs++;
        t->with_prof++;
    }
    return 0;
}
#endif
