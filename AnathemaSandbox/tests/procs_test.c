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
static int in(uint64_t u, void *k, unsigned long n) { memcpy(k, (void *)(uintptr_t)u, n); return 0; }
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
    uint64_t size = sizeof buf;
    struct anx_call4 r = { 9, 0, (uintptr_t)buf, (uintptr_t)&size, 0 };
    assert(sizeof r == 0x28 && sizeof(struct anx_call66) == 0x18);
    assert(!anx_call4_answer(&r, p->ctr->path, p->ctr->len, in, out) && !strcmp(buf, path) && size == strlen(path) + 1);
    size = strlen(path), buf[0] = 'x';
    assert(anx_call4_answer(&r, p->ctr->path, p->ctr->len, in, out) == ANX_ENAMETOOLONG && buf[0] == 'x');
    anx_proc_del(&t, 100 + ANX_PROC_BUCKETS);
    anx_proc_del(&t, 100);
    assert(!t.count && !live);
    puts("procs_test: ok");
    return 0;
}
