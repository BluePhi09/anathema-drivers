/*
 * gputestcheck.c: the driver's GPU test (src/nvos/gputest.c) on the build machine (build.sh), over accel.c and the model of
 * RM and the GPU in rmmodel.h, as a Turing card and as a Blackwell one. Each run is a process of its own ("a boot"); the file
 * is handed from one to the next. What is tried: everything right; a card that does nothing; wrong data from the copy engine
 * and from the program; a channel that RM kills; every single RM call refused, and every one that never comes back; a file
 * that cannot be written; and a power cut after each write of the file.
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
static int argTest, fileErrAt, hangOp, writes;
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
    return !__builtin_strcmp(name, "nvc_gputest") ? (uint64_t)argTest : def;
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

/* one boot with nvc_gputest=arg; what goes wrong in it is set by the caller before */
enum { OK, HANG, BADCOPY, BADPROGRAM, REFUSE, FAILOP, HANGOP, FILEERR };
static void boot(int turing, int arg, int how, int n)
{
    int st = 0, pid;
    sh->ncuts = 0;
    fflush(NULL);
    if (!(pid = fork())) {
        model_turing = turing;
        model_init();
        argTest = arg;
        model_hang = how == HANG; model_bad_copy = how == BADCOPY; model_bad_program = how == BADPROGRAM;
        if (how == REFUSE) model_refuse = n;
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
    for (int i = 1; i <= NSTEPS; i++) if (i != s) ok &= i < s ? row(3 + i, " PASS") : row(3 + i, " -   ") && !row(3 + i, "PASS") && !row(3 + i, "FAIL");
    return ok;
}
static int failedStep(void) { for (int i = 1; i <= NSTEPS; i++) if (row(3 + i, " FAIL")) return i; return 0; }

int main(int argc, char **argv)
{
    int say = argc > 1, t, n, ops, passes, i, cuts;
    static struct shared keep;
    sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    for (t = 1; t >= 0; t--) {
        __builtin_memset(sh->file, 0, sizeof(sh->file));
        boot(t, 0, OK, 0); want(!sh->file[0], "without the boot argument there is no file");
        boot(t, 1, OK, 0); show("everything right", say); ops = sh->ops;
        want(row(1, "RESULT PASS  9 of 9") && failedStep() == 0 && row(11, "1024 words right") && row(8, "16384 words right"), "all steps pass");
        keep = *sh;
        cuts = sh->ncuts;
        /* a power cut after each write: a file that says RUNNING is not run again until asked, and then it is */
        for (i = n = 0; i < cuts; i++) {
            int died = i > 0 && i < cuts - 1;
            __builtin_memcpy(sh->file, keep.cuts[i], sizeof(sh->file));
            died = died && has(keep.cuts[i], "RUNNING");
            n += died;
            boot(t, 1, OK, 0);
            want(died ? row(1, "RESULT SKIPPED") && !row(1, "RUNNING") : row(1, "RESULT PASS"), "after a power cut");
            if (died && i == cuts - 6) show("power cut in a step, next boot", say);
            if (!died) continue;
            boot(t, 1, OK, 0); want(row(1, "RESULT SKIPPED"), "and it stays skipped");
            boot(t, 2, OK, 0); want(row(1, "RESULT PASS") && row(20, "went down in it"), "until nvc_gputest=2");
            boot(t, 1, OK, 0); want(row(1, "RESULT PASS"), "after which it is like any other");
        }
        want(n >= 2 * NSTEPS - 1, "a cut in every step was tried");
        boot(t, 1, HANG, 0); show("the card does nothing", say);
        want(failedAt(4) && row(7, "timeout") && row(16, "GP_PUT 2") && row(15, "none reported") && row(17, "completed 0 of 1") && row(13, "stuck:"), "timeout");
        boot(t, 1, BADCOPY, 0); show("wrong data from the copy engine", say);
        want(failedAt(5) && row(8, "wrong") && row(18, "first wrong word"), "wrong data from the copy engine");
        boot(t, 1, BADPROGRAM, 0); show("wrong data from the program", say);
        want(failedAt(8) && row(11, "wrong") && row(18, "first wrong word"), "wrong data from the program");
        boot(t, 1, REFUSE, t ? 0x2bc : 0x2c0); show("RM kills the channel", say);
        want(failedAt(8) && row(11, "Xid 13") && row(15, "0xffff") && row(15, "Xid 13"), "a channel error in the program");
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
        want(passes == 12, "RM may refuse the completion event (6 calls), the card's name and size (5) and the partner list, nothing else");
        for (n = 1; n <= ops; n++) {
            boot(t, 1, HANGOP, n);
            i = failedStep();
            want(i && failedAt(i) && row(3 + i, "did not come back"), "a call into RM never comes back");
            if (n == ops) show("a call into RM never comes back", say);
        }
        __builtin_memset(sh->file, 0, sizeof(sh->file));
        boot(t, 1, FILEERR, 1); want(!sh->file[0] && !sh->ops, "nothing runs without a file");
        boot(t, 1, FILEERR, 2); want(row(1, "RESULT FAIL") && row(4, "cannot be written") && !sh->ops, "nor when it stops taking writes");
        printf("gputestcheck: %s: %d RM calls refused and hung one by one, %d power cuts\n", t ? "Turing" : "Blackwell", ops, cuts);
    }
    if (sh->fails) printf("gputestcheck: %d FAILED\n", sh->fails); else printf("gputestcheck: ok\n");
    return sh->fails != 0;
}
