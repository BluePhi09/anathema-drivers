/*
 * gputestcheck.c: the driver's GPU test (src/nvos/gputest.c) on the build machine (build.sh), over accel.c and the model of
 * RM and the GPU in rmmodel.h, as a Turing card and as a Blackwell one. Each run is a process of its own ("a boot"); the file
 * is handed from one to the next. What is tried: everything right; a card that does nothing; wrong data from the copy engine
 * and from the program; a channel that RM kills; every single RM call refused, and every one that never comes back; a file
 * that cannot be written; and a power cut after each write of the file. The first test and the second, with its fault step.
 *
 * It shows that the test asks for what it means to and reports what happens. It does not show that a card agrees.
 *
 * Time is the model's: it passes when the worker sleeps, or, once the worker is stuck in a call, when the watcher does.
 *
 * SPDX-License-Identifier: MIT
 */
#include <sys/mman.h>
#include "rmmodel.h"
#include "../src/nvos/gputest.c"

void *calloc(__SIZE_TYPE__, __SIZE_TYPE__);
void free(void *);
void *aligned_alloc(__SIZE_TYPE__, __SIZE_TYPE__);
int vsnprintf(char *, __SIZE_TYPE__, const char *, va_list);
int pthread_create(unsigned long *, void *, void *(*)(void *), void *);
int usleep(unsigned), fork(void), waitpid(int, int *, int), atoi(const char *), fflush(void *);
void _exit(int) __attribute__((noreturn));

static struct shared { char file[ROWS * COLS], cuts[64][ROWS * COLS]; int ncuts, ops, fails; } *sh;
static int argTest, fileErrAt, hangOp, writes, N;        /* N: the steps of the test asked for */
static volatile int stuck, letGo;
static volatile uint64_t now = 1000000000;
static __thread int isWorker;

void model_enter(void)
{
    if (isWorker && hangOp && model_ops + 1 == hangOp && !stuck) {
        stuck = 1;
        while (!letGo) usleep(100);
        hangOp = 0;
    }
}
void model_leave(void) {}
void model_failed(const char *what, int line) { printf("gputestcheck: FAILED %s (line %d)\n", what, line); sh->fails++; }
void *mk_alloc(size_t n) { return calloc(1, n); }
void mk_free(void *p, size_t n) { free(p); }
int mk_memcmp(const void *a, const void *b, size_t n) { return __builtin_memcmp(a, b, n); }
int mk_vsnprintf(char *b, size_t n, const char *f, va_list ap) { return vsnprintf(b, n, f, ap); }
void mk_log(const char *fmt, ...) {}
void mk_console(const char *fmt, ...) {}
void mk_trace_error(const char *fmt, ...) {}
void mk_trace_pin(const char *fmt, ...) {}
void mk_trace_pin_error(const char *fmt, ...) {}
uint64_t mk_now_ns(void) { return now; }
void mk_delay_us(uint64_t us) { now += us * 1000; model_gpu(); }
void mk_sleep_ms(uint32_t ms)
{
    if (isWorker) { now += ms * 1000000ull; model_gpu(); return; }
    if (stuck) now += ms * 1000000ull;
    usleep(20);
}
uint64_t mk_boot_arg(const char *name, uint64_t def)
{
    return !__builtin_strcmp(name, "nvc_gputest") ? (uint64_t)(argTest & 15) : !__builtin_strcmp(name, "nvc_gputest_fault") ? (uint64_t)(argTest >> 4) : def;
}
struct thr { mk_thread_fn *fn; void *arg; };
static void *threadMain(void *p) { struct thr t = *(struct thr *)p; free(p); isWorker = t.fn == worker; t.fn(t.arg); return NULL; }
int mk_thread_start(mk_thread_fn *fn, void *arg)
{
    unsigned long t;
    struct thr *p = calloc(1, sizeof(*p));
    p->fn = fn; p->arg = arg;
    return pthread_create(&t, NULL, threadMain, p);
}
struct mk_mutex { volatile int taken; };
mk_mutex *mk_mutex_alloc(void) { return calloc(1, sizeof(mk_mutex)); }
void mk_mutex_lock(mk_mutex *x) { while (__atomic_exchange_n(&x->taken, 1, __ATOMIC_ACQUIRE)) usleep(1); }
void mk_mutex_unlock(mk_mutex *x) { __atomic_store_n(&x->taken, 0, __ATOMIC_RELEASE); }
struct mk_dma { uint8_t *va; };
mk_dma *mk_dma_alloc(uint64_t size, int contiguous, int cache, unsigned bits)
{
    mk_dma *d = calloc(1, sizeof(*d));
    d->va = aligned_alloc(4096, size);
    return d;
}
void mk_dma_free(mk_dma *d) { free(d->va); free(d); }
void *mk_dma_va(mk_dma *d) { return d->va; }
uint64_t mk_dma_page(mk_dma *d, uint64_t i) { return (uint64_t)(uintptr_t)d->va + i * 4096; }
int mk_report_write(const char *text, uint32_t size)
{
    CHECK(size == sizeof(sh->file));
    if (++writes == fileErrAt) return 28;
    for (uint32_t i = 0; i < size; i++) CHECK((text[i] == '\n') == (i % COLS == COLS - 1) && (text[i] == '\n' || (text[i] >= ' ' && text[i] < 127)));
    __builtin_memcpy(sh->file, text, size);
    if (sh->ncuts < 64) __builtin_memcpy(sh->cuts[sh->ncuts++], text, size);
    return 0;
}
uint32_t mk_report_read(char *text, uint32_t size) { __builtin_memcpy(text, sh->file, size); return sh->file[0] ? size : 0; }
void mk_date(char *to, size_t size) { __builtin_memcpy(to, "2026-12-21 18:00:00", 20); }
const char *mk_build_id(void) { return "0123456789ab"; }

/* one boot with nvc_gputest=arg, FAULT added for nvc_gputest_fault=1; what goes wrong in it is set by the caller before */
#define FAULT 16
enum { OK, HANG, BADCOPY, BADPROGRAM, REFUSE, FAILOP, HANGOP, FILEERR, OLDDATA };
static uint32_t manyRounds = 3;
static void boot(int turing, int arg, int how, int n)
{
    int st = 0, pid;
    sh->ncuts = 0;
    N = (arg & 15) < 3 ? 9 : arg & FAULT ? 11 : 10;
    fflush(NULL);
    if (!(pid = fork())) {
        model_turing = turing;
        model_init();
        argTest = arg;
        rounds = manyRounds; pieces = 1;
        model_hang = how == HANG; model_bad_copy = how == BADCOPY; model_bad_program = how == BADPROGRAM;
        if (how == REFUSE) model_refuse = n;
        model_old_data = how == OLDDATA;
        if (how == FAILOP) model_fail_op = n;
        if (how == HANGOP) hangOp = n;
        if (how == FILEERR) fileErrAt = n;
        nvc_gputest_start();
        for (int i = 0; nvc_gputest_busy(); i++) { usleep(100); if (i > 100000) { model_failed("the test ends", __LINE__); break; } }
        if (how == HANGOP && stuck) {   /* the call comes back after all: the file stays as it was */
            static char was[sizeof(sh->file)];
            __builtin_memcpy(was, sh->file, sizeof(was));
            letGo = 1;
            for (int i = 0; !finished && i < 20000; i++) usleep(100);
            CHECK(finished && !__builtin_memcmp(was, sh->file, sizeof(was)));
        }
        if (how == OK && arg && !has(sh->file, "SKIPPED")) CHECK(model_clean());
        sh->ops = model_ops;
        fflush(NULL);
        _exit(0);
    }
    waitpid(pid, &st, 0);
    CHECK(st == 0);
}
static int row(int r, const char *what)
{
    char l[COLS];
    __builtin_memcpy(l, sh->file + r * COLS, COLS - 1);
    l[COLS - 1] = 0;
    return has(l, what);
}
static int in(const char *file, const char *what)       /* a file has no end of its own */
{
    char l[COLS];
    for (int r = 0; r < ROWS; r++) { __builtin_memcpy(l, file + r * COLS, COLS - 1); l[COLS - 1] = 0; if (has(l, what)) return 1; }
    return 0;
}
static void want(int ok, const char *what)
{
    if (ok) return;
    printf("gputestcheck: FAILED: %s. The file:\n%.*s", what, ROWS * COLS, sh->file);
    sh->fails++;
}
static void show(const char *what, int say) { if (say) printf("---- %s\n%.*s", what, 19 * COLS, sh->file); }
/* step s (from 1) failed, those before it passed, those after it did not run */
static int failedAt(int s)
{
    int ok = row(1, "RESULT FAIL") && row(3 + s, " FAIL");
    for (int i = 1; i <= N; i++) if (i != s) ok &= i < s ? row(3 + i, " PASS") : row(3 + i, " -   ") && !row(3 + i, "PASS") && !row(3 + i, "FAIL");
    return ok;
}
static int failedStep(void) { for (int i = 1; i <= N; i++) if (row(3 + i, " FAIL")) return i; return 0; }

/* the first test, on a Turing card or a Blackwell one */
static void first(int t, int say)
{
    int n, ops, passes, i, cuts;
    static struct shared keep;
    __builtin_memset(sh->file, 0, sizeof(sh->file));
    boot(t, 0, OK, 0); want(!sh->file[0], "without the boot argument there is no file");
    boot(t, FAULT, OK, 0); want(!sh->file[0], "nor with the fault argument alone");
    boot(t, 1, OK, 0); show("everything right", say); ops = sh->ops;
    want(row(1, "RESULT PASS  9 of 9") && failedStep() == 0 && row(11, "1024 words right") && row(8, "16384 words right"), "all steps pass");
    keep = *sh;
    boot(t, 1 | FAULT, OK, 0); want(row(1, "RESULT PASS  9 of 9") && ops == sh->ops, "the fault argument does nothing in the first test");
    cuts = keep.ncuts;
    /* a power cut after each write: a file that says RUNNING is not run again until asked, and then it is */
    for (i = n = 0; i < cuts; i++) {
        int died = i > 0 && i < cuts - 1;
        __builtin_memcpy(sh->file, keep.cuts[i], sizeof(sh->file));
        died = died && in(keep.cuts[i], "RUNNING");
        n += died;
        boot(t, 1, OK, 0);
        want(died ? row(1, "RESULT SKIPPED") && row(1, "nvc_gputest=2 ") && !row(1, "RUNNING") : row(1, "RESULT PASS"), "after a power cut");
        if (died && i == cuts - 6) show("power cut in a step, next boot", say);
        if (!died) continue;
        boot(t, 1, OK, 0); want(row(1, "RESULT SKIPPED"), "and it stays skipped");
        if (i == cuts - 6) { boot(t, 3, OK, 0); want(row(1, "RESULT SKIPPED") && row(1, "nvc_gputest=4 "), "and the second test is skipped, too"); }
        boot(t, 2, OK, 0); want(row(1, "RESULT PASS") && row(23, "went down in it") && row(23, "build 0123456789ab"), "until nvc_gputest=2");
        boot(t, 1, OK, 0); want(row(1, "RESULT PASS"), "after which it is like any other");
    }
    want(n >= 2 * N - 1, "a cut in every step was tried");
    boot(t, 1, HANG, 0); show("the card does nothing", say);
    want(failedAt(4) && row(7, "timeout") && row(18, "GP_PUT 2") && row(17, "none reported") && row(19, "completed 0 of 1") && row(16, "stuck:"), "timeout");
    boot(t, 1, BADCOPY, 0); show("wrong data from the copy engine", say);
    want(failedAt(5) && row(8, "wrong") && row(20, "first wrong word"), "wrong data from the copy engine");
    boot(t, 1, BADPROGRAM, 0); show("wrong data from the program", say);
    want(failedAt(8) && row(11, "wrong") && row(20, "first wrong word"), "wrong data from the program");
    boot(t, 1, REFUSE, t == 1 ? 0x2bc : 0x2c0); show("RM kills the channel", say);
    want(failedAt(8) && row(11, "Xid 13") && row(17, "0xffff") && row(17, "Xid 13"), "a channel error in the program");
    boot(t, 1, REFUSE, 0x1b0); want(failedAt(7) && row(10, "Xid 13"), "a channel error in the compute engine");
    boot(t, 1, REFUSE, 0x5c); want(failedAt(4) && row(7, "Xid 13"), "a channel error at the semaphore");
    /* every call into RM refused, one after the other; a few do not matter (names, the completion event) */
    for (n = 1, passes = 0; n <= ops; n++) {
        boot(t, 1, FAILOP, n);
        i = failedStep();
        passes += !i;
        if (say && !i) printf("---- RM refuses call %d: passes\n", n);
        want(i ? failedAt(i) && i <= 3 : row(1, "RESULT PASS"), "RM refuses a call");
        if (i && n == ops - 6) show("RM refuses a call", say);
    }
    want(passes == 15, "RM may refuse the completion event (6 calls), the card's name and size (5), the partner list and the rules of whose turn it is (3: order, limit, level), nothing else");
    for (n = 1; n <= ops; n++) {
        boot(t, 1, HANGOP, n);
        i = failedStep();
        want(i && failedAt(i) && row(3 + i, "did not come back"), "a call into RM never comes back");
        if (n == ops) show("a call into RM never comes back", say);
    }
    __builtin_memset(sh->file, 0, sizeof(sh->file));
    boot(t, 1, FILEERR, 1); want(!sh->file[0] && !sh->ops, "nothing runs without a file");
    boot(t, 1, FILEERR, 2); want(row(1, "RESULT FAIL") && row(4, "cannot be written") && !sh->ops, "nor when it stops taking writes");
    printf("gputestcheck: %s, first test: %d RM calls refused and hung one by one, %d power cuts\n", t == 3 ? "Ada" : t ? "Turing" : "Blackwell", ops, cuts);
}

/* the second one, with its fault step. In the calls that are refused or hang the first test is repeated 3 times, not 100 */
static void second(int t, int say)
{
    enum { ARG = 3 | FAULT };
    int n, i, cuts, late = 0;
    static struct shared keep;
    __builtin_memset(sh->file, 0, sizeof(sh->file));
    boot(t, 3, OK, 0); show("second test without the fault step", say);
    want(row(1, "RESULT PASS  10 of 10") && !failedStep() && !row(14, "fault"), "all steps but the fault pass");
    manyRounds = 100;
    boot(t, ARG, OK, 0); show("second test", say);
    want(row(1, "RESULT PASS  11 of 11") && !failedStep() && row(13, "100 times") && row(14, "Xid 31") && row(2, "3D 0x"), "all steps pass, 100 rounds");
    manyRounds = 3;
    boot(t, ARG, OK, 0); keep = *sh; cuts = sh->ncuts;
    want(row(1, "RESULT PASS"), "all steps pass");
    for (i = n = 0; i < cuts; i++) {
        int died = i > 0 && i < cuts - 1 && in(keep.cuts[i], "RUNNING");
        if (!died) continue;
        n++;
        __builtin_memcpy(sh->file, keep.cuts[i], sizeof(sh->file));
        boot(t, i & 1 ? 3 : 1, OK, 0);
        want(row(1, "RESULT SKIPPED") && row(1, i & 1 ? "nvc_gputest=4 " : "nvc_gputest=2 "), "after a power cut in the second test");
        if (in(keep.cuts[i], "bad read")) { late++; show("power cut at the fault, next boot", say); want(row(14, "DIED") && row(14, "bad read"), "the file says how far the step was"); }
        if (n % 6 == 0) { boot(t, 4, OK, 0); want(row(1, "RESULT PASS  10 of 10") && row(23, "went down in it"), "nvc_gputest=4 runs it again"); }
    }
    want(n >= 2 * N - 1 && late, "a cut in every step was tried");
    boot(t, ARG, REFUSE, 0x19d0); show("the 3D engine refuses the clear", say); want(failedAt(4) && row(7, "Xid 13"), "a channel error in the 3D engine");
    boot(t, ARG, REFUSE, 0x300); want(failedAt(5) && row(8, "Xid 13"), "a channel error in the copy to blocks");
    boot(t, ARG, BADCOPY, 0); show("wrong data in the second test", say); want(failedAt(4) && row(7, "wrong") && row(20, "first wrong pixel"), "wrong data shows in the first copy");
    boot(t, ARG, BADPROGRAM, 0); show("wrong data in a round", say);
    want(failedAt(10) && row(13, "round 1 at compute program") && row(21, "words wrong") && row(20, "first wrong word"), "wrong data in the repeated test");
    boot(t, 3, OLDDATA, 0); show("old data in new video memory", say);
    want(row(1, "RESULT PASS") && row(21, "memory 4194304, freed and taken again 4194304 of 4194304"), "old data is counted");
    boot(t, 3, OK, 0); want(row(21, "memory 0, freed and taken again 0 of 4194304"), "and none is none");
    boot(t, ARG, HANG, 0); want(failedAt(4) && row(7, "timeout"), "the card does nothing");
    printf("gputestcheck: %s, second test: %d power cuts\n", t == 3 ? "Ada" : t ? "Turing" : "Blackwell", cuts);
}

/* every PARTS-th call into RM in the second test, refused and hung */
#define PARTS 4
static void calls(int t, int part, int say)
{
    enum { ARG = 3 | FAULT };
    int n, i, ops;
    boot(t, ARG, OK, 0); ops = sh->ops;
    for (n = 1 + part; n <= ops; n += PARTS) {
        boot(t, ARG, FAILOP, n);
        i = failedStep();
        want(i ? failedAt(i) && i != 4 && i != 6 && i != 9 : row(1, "RESULT PASS"), "RM refuses a call in the second test");
        if (say && i) printf("---- RM refuses call %d of %d: step %d\n", n, ops, i);
        boot(t, ARG, HANGOP, n);
        i = failedStep();
        want(i && failedAt(i) && (row(3 + i, i < 10 ? "did not come back" : i == 10 ? "stuck in round " : "stuck in the ") || (i == 11 && row(14, "stuck in freeing the dead"))), "a call into RM never comes back in the second test");
        if (n > ops - 60 && n <= ops - 60 + PARTS) show("a call never comes back in the repeated test", say);
    }
    if (!part) printf("gputestcheck: %s, second test: %d RM calls refused and hung one by one\n", t == 3 ? "Ada" : t ? "Turing" : "Blackwell", ops);
}

int main(int argc, char **argv)
{
    enum { ADA = 4 + 2 * PARTS, JOBS = ADA + 2 };
    int say = argc > 1, job, st, pid[JOBS], bad = 0;
    fflush(NULL);
    /* parts that do not depend on each other, each with a file of its own; the even ones as a Turing card */
    for (job = 0; job < JOBS; job++) if (!(pid[job] = fork())) {
        sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (job < 2) first(!(job & 1), say && !(job & 1));
        else if (job < 4) second(!(job & 1), say && !(job & 1));
        else if (job < ADA) calls(!(job & 1), (job - 4) / 2, say && !(job & 1));
        else if (job == ADA) first(3, 0);       /* an Ada card: its own classes and programs. RM's calls are the same, so not once more */
        else second(3, 0);
        if (sh->fails) printf("gputestcheck: %d FAILED\n", sh->fails);
        fflush(NULL);
        _exit(sh->fails != 0);
    }
    for (job = 0; job < JOBS; job++) { st = 1; waitpid(pid[job], &st, 0); bad |= st != 0; }
    printf("gputestcheck: %s\n", bad ? "FAILED" : "ok");
    return bad;
}
