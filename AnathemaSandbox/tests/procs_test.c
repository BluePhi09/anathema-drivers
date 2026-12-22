/* host test for procs.h (process table, fork, exit) and call 4's answer (calls.h) */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int live;
static void *anx_mem_alloc(size_t n) { live++; return calloc(1, n); }
static void anx_mem_free(void *p, size_t n) { (void)n; live--; free(p); }
#include "../procs.h"
#include "../calls.h"
static int out(const void *k, uint64_t u, unsigned long n) { memcpy((void *)(uintptr_t)u, k, n); return 0; }

int main(void) {
    static struct anx_procs t;
    const char *path = "/Users/a/Library/Containers/com.example.app";
    struct anx_proc *p = anx_proc_add(&t, 100, 7);
    assert(p && anx_proc_add(&t, 100, 7) == p && t.count == 1 && !p->ctr);
    /* an unsandboxed parent gives nothing; an exec (same id) changes nothing */
    assert(!anx_proc_fork(&t, 5, 6, 8) && t.count == 1);
    assert(!anx_proc_fork(&t, 100, 100, 7) && t.count == 1);
    p->ctr = anx_ctr_new(path, (uint32_t)strlen(path));
    /* same bucket on purpose */
    assert(!anx_proc_fork(&t, 100, 100 + ANX_PROC_BUCKETS, 9) && t.count == 2);
    /* the child keeps the container when the parent is gone */
    anx_proc_del(&t, 100);
    assert(!anx_proc_get(&t, 100));
    p = anx_proc_get(&t, 100 + ANX_PROC_BUCKETS);
    assert(p && p->pid == 9 && p->ctr && !strcmp(p->ctr->path, path) && p->ctr->refs == 1);
    char buf[64];
    struct anx_call4 r = { 9, 0, (uintptr_t)buf, strlen(path) + 1, 0 };
    assert(sizeof r == 0x28 && sizeof(struct anx_call66) == 0x18);
    assert(!anx_call4_answer(&r, p->ctr->path, p->ctr->len, out) && !strcmp(buf, path));
    r.size = strlen(path), buf[0] = 'x';
    assert(anx_call4_answer(&r, p->ctr->path, p->ctr->len, out) == ANX_ENAMETOOLONG && buf[0] == 'x');
    anx_proc_del(&t, 100 + ANX_PROC_BUCKETS);
    anx_proc_del(&t, 100);
    /* the exec stash and call 51 (spec/17 §2.1) */
    {
        const char *s;
        assert(anx_call51_pick(0, 0, &s) == 96 && anx_call51_pick(0, 2, &s) == 22);
        assert(!anx_proc_stash(&t, 300, 30, "plugin", 6, "com.ex.ext", 10));
        struct anx_proc *e = anx_proc_get(&t, 300);
        assert(e && !e->sbx && !e->ctr && !e->prof);
        assert(!anx_call51_pick(e, 0, &s) && !strcmp(s, "plugin") && !anx_call51_pick(e, 1, &s) && !strcmp(s, "com.ex.ext"));
        assert(anx_call51_pick(e, 2, &s) == 22);
        /* a stash is no sandbox: a fork child gets nothing */
        assert(!anx_proc_fork(&t, 300, 301, 31) && !anx_proc_get(&t, 301));
        /* the next exec replaces it; an empty container id is ENODATA */
        assert(!anx_proc_stash(&t, 300, 30, "application", 11, "", 0));
        assert(!anx_call51_pick(e, 0, &s) && !strcmp(s, "application") && anx_call51_pick(e, 1, &s) == 96);
        anx_proc_unstash(e);
        assert(anx_call51_pick(e, 0, &s) == 96);
        assert(!anx_proc_stash(&t, 300, 30, "x", 1, "y", 1));
        anx_proc_del(&t, 300);
        /* the protected app-container index (call 75) */
        struct anx_pac *h = 0;
        int n = 0;
        assert(!anx_pac_add(&h, &n, "/Users/a/Library/Containers/x", 29) && n == 1);
        assert(anx_pac_add(&h, &n, "/Users/a/Library/Containers/x", 29) == 17 && n == 1);
        assert(!anx_pac_add(&h, &n, "/Users/a/Library/Containers/x2", 30) && n == 2);
        while (h) {
            struct anx_pac *c = h;
            h = c->next;
            anx_mem_free(c, sizeof *c + c->len + 1);
        }
    }
    assert(!t.count && !live);
    puts("procs_test: ok");
    return 0;
}
