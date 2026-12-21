/* AnathemaSandbox: which processes are sandboxed and which container each has (sec-cleanroom spec/10). Real Sandbox
 * keeps this in the credential's label; here it is a table by process, with the same life: made when the process gets a
 * profile (call 0/1) or a container (call 66), inherited by a fork child, kept over exec, gone at exit.
 * No kernel calls except the ones the includer defines, so tests/procs_test.c runs it on the host:
 *   anx_mem_alloc(size) (zeroed, may be NULL), anx_mem_free(p, size). The caller holds the lock around every function. */
#ifndef ANX_PROCS_H
#define ANX_PROCS_H
#include <stdint.h>
#include <stddef.h>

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
};
#define ANX_PROC_BUCKETS 64
struct anx_procs {
    struct anx_proc *b[ANX_PROC_BUCKETS];
    int count;
};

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
        anx_mem_free(e, sizeof *e);
        return;
    }
}

/* the child of a sandboxed process is in the same sandbox and container; -1: no memory */
static int anx_proc_fork(struct anx_procs *t, uint64_t parent, uint64_t child, int child_pid) {
    struct anx_proc *p = anx_proc_get(t, parent), *c;
    if (!p || parent == child) return 0;
    if (!(c = anx_proc_add(t, child, child_pid))) return -1;
    if (!c->ctr && p->ctr) {
        c->ctr = p->ctr;
        c->ctr->refs++;
    }
    return 0;
}
#endif
