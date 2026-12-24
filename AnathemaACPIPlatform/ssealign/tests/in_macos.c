/* For macOS on our kernel, not for the host tests: misaligned legacy SSE accesses the kernel must carry out, hostile ones it
 * must refuse as before, races between threads, and what an access costs, also other programs.
 * clang -arch x86_64 -O1 -Wall in_macos.c -o in_macos; in_macos: the checks; in_macos hammer N SECONDS / spin N SECONDS: load
 * from N threads; in_macos victim SECONDS: how much one thread gets done. Exit code 0: nothing bad. */
#include <emmintrin.h>
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>
static sigjmp_buf jb;
static volatile int armed;
static volatile int sig, trapno;
static volatile uint64_t at;
static int bad;
static void h(int s, siginfo_t *si, void *u)
{
	(void)si;
	sig = s;
	trapno = ((ucontext_t *)u)->uc_mcontext->__es.__trapno;
	at = ((ucontext_t *)u)->uc_mcontext->__ss.__rip;
	if (!armed) {
		printf("BAD  signal %d outside a check\n", s);
		_exit(2);
	}
	armed = 0;
	siglongjmp(jb, 1);
}
#define TRY(code)                                                                                                                                    \
	do {                                                                                                                                         \
		sig = trapno = 0;                                                                                                                    \
		if (!sigsetjmp(jb, 1)) {                                                                                                             \
			armed = 1;                                                                                                                   \
			code;                                                                                                                        \
		}                                                                                                                                    \
		armed = 0;                                                                                                                           \
	} while (0)
static void is(const char *n, int ok)
{
	printf("%s %s (signal %d, trap %d)\n", ok ? "ok  " : "BAD ", n, sig, trapno);
	bad += !ok;
}
static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}
static long long val(const char *n)
{
	long long v = -1;
	size_t l = sizeof v;
	if (sysctlbyname(n, &v, &l, 0, 0)) return -1;
	return v;
}
static long long count(void) { return val("kern.anssealign_count"); }
static _Atomic int stop;
static double *shared;
static void *writer(void *a)
{
	(void)a;
	double x = 1;
	while (!stop) {
		__m128d v = _mm_set1_pd(x);
		__asm__ volatile("movapd %0, (%1)" ::"x"(v), "r"(shared) : "memory");
		x += 1;
	}
	return 0;
}
static void *worker(void *a)
{ // rounding mode and registers of this thread, across faults and thread switches
	long id = (long)a, wrong = 0;
	double *d = aligned_alloc(16, 32);
	for (int i = 0; i < 4; i++) d[i] = id + i;
	_mm_setcsr(0x1f80 | (unsigned)(id & 3) << 13);
	for (int i = 0; i < 100000; i++) {
		__m128d v = _mm_set_pd(3 * id, 5 * id);
		double r[2];
		__asm__ volatile("addpd (%1), %0" : "+x"(v) : "r"(d + 1) : "memory");
		_mm_storeu_pd(r, v);
		wrong += r[0] != 6 * id + 1 || r[1] != 4 * id + 2 || (_mm_getcsr() & 0x6000) != (unsigned)(id & 3) << 13;
	}
	return (void *)wrong;
}
// two threads against each other: one rewrites the instruction or takes the page away while the other runs into the fault
static uint8_t *race_code, *race_data;
static _Atomic long flips;
static void *flip_code(void *a)
{
	(void)a; // movaps (%rdi), %xmm0 <-> movaps %xmm0, (%rdi) <-> not ours, on a second view of the page
	static const uint8_t ops[] = {0x28, 0x29, 0x2e, 0x28};
	for (long i = 0; !stop; i++) {
		((volatile uint8_t *)race_code)[1] = ops[i & 3];
		flips++;
	}
	return 0;
}
static void *flip_page(void *a)
{
	(void)a;
	while (!stop) {
		mprotect(race_data, 4096, PROT_NONE);
		mprotect(race_data, 4096, PROT_READ);
		mprotect(race_data, 4096, PROT_READ | PROT_WRITE);
		munmap(race_data + 4096, 4096);
		mmap(race_data + 4096, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
		flips++;
	}
	return 0;
}
static void alarm_h(int s)
{
	(void)s;
	flips++;
}
static double hot[4] __attribute__((aligned(16)));
static double seconds;
static void *hammer(void *a)
{
	double t0 = now();
	while (now() - t0 < seconds)
		for (int i = 0; i < 1000; i++)
			if (a) __asm__ volatile("movaps (%0), %%xmm3" ::"r"(hot + 1) : "xmm3");
			else
				__asm__ volatile("pause");
	return 0;
}
int main(int c, char **v)
{
	if (c == 4) {
		pthread_t t[64];
		int n = atoi(v[2]);
		seconds = atof(v[3]);
		if (n > 64) return 2;
		for (int i = 0; i < n; i++) pthread_create(&t[i], 0, hammer, v[1][0] == 'h' ? v : 0);
		for (int i = 0; i < n; i++) pthread_join(t[i], 0);
		return 0;
	}
	if (c == 3) {
		double t0 = now(), s = atof(v[2]);
		long n = 0;
		int fd[2];
		char b = 0;
		pipe(fd);
		while (now() - t0 < s) {
			for (int i = 0; i < 200; i++) {
				write(fd[1], &b, 1);
				read(fd[0], &b, 1);
			}
			n++;
		}
		printf("victim: %.0f pipe round trips a second\n", n * 200 / (now() - t0));
		return 0;
	}
	struct sigaction a = {.sa_sigaction = h, .sa_flags = SA_SIGINFO};
	sigaction(SIGSEGV, &a, 0);
	sigaction(SIGBUS, &a, 0);
	sigaction(SIGILL, &a, 0);
	sigaction(SIGTRAP, &a, 0);
	sigaction(SIGFPE, &a, 0);
	setvbuf(stdout, 0, _IONBF, 0);
	long long c0 = count();
	int on = 1;
	size_t l = sizeof on;
	if (sysctlbyname("kern.anssealign", &on, &l, 0, 0)) on = -1;
	printf("kern.anssealign %d, count %lld\n", on, c0);
	static _Alignas(64) double d[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	double r[2] = {0};
	__m128d x = _mm_set_pd(10, 20);
	TRY(__asm__ volatile("movapd (%1), %0" : "=x"(x) : "r"(d + 1) : "memory"); _mm_storeu_pd(r, x));
	is("movapd load", !sig && r[0] == 2 && r[1] == 3);
	TRY(__asm__ volatile("movapd %0, (%1)" ::"x"(_mm_set_pd(10, 20)), "r"(d + 5) : "memory"));
	is("movapd store", !sig && d[5] == 20 && d[6] == 10 && d[4] == 5 && d[7] == 8);
	x = _mm_set_pd(10, 20);
	TRY(__asm__ volatile("addpd (%1), %0" : "+x"(x) : "r"(d + 1) : "memory"); _mm_storeu_pd(r, x));
	is("addpd", !sig && r[0] == 22 && r[1] == 13);
	TRY(__asm__ volatile("shufpd $1, (%1), %0" : "+x"(x) : "r"(d + 1) : "memory"); _mm_storeu_pd(r, x));
	is("shufpd", !sig && r[0] == 13 && r[1] == 2);
	if (__builtin_cpu_supports("avx")) {
		float y[8] = {0};
		TRY(__asm__ volatile("vbroadcastss %2, %%ymm7; movaps (%1), %%xmm7; vmovups %%ymm7, %0; vzeroupper" : "=m"(y) : "r"(d + 1),
		                     "m"((float){2.5f}) : "xmm7", "memory"));
		double w[2];
		memcpy(w, y, 16);
		is("upper half of ymm kept", w[0] == 2 && w[1] == 3 && y[4] == 2.5f && y[7] == 2.5f);
	}
	{ // operands on the stack: a pointer to it, and a stack 8 bytes off as a translator bug leaves it. refused with anssealign=2
		_Alignas(16) double sd[4] = {1, 2, 3, 4};
		int want = on == 1 || on == -1;
		long long s0 = val("kern.anssealign_stack");
		TRY(__asm__ volatile("movapd (%1), %0" : "=x"(x) : "r"(sd + 1) : "memory"); _mm_storeu_pd(r, x));
		is("on the stack through a pointer", want ? !sig && r[0] == 2 && r[1] == 3 : sig && trapno == 13);
		TRY(__asm__ volatile("mov %%rsp, %%rbx; and $-16, %%rsp; sub $136, %%rsp; movaps %%xmm0, 16(%%rsp); mov %%rbx, %%rsp" :: : "rbx",
		                     "memory"));
		is("stack 8 bytes off, rsp-based", want ? !sig : sig && trapno == 13);
		if (c0 >= 0) is("both counted as stack cases", val("kern.anssealign_stack") - s0 == (on ? 2 : 0));
	}
	long pg = sysconf(_SC_PAGESIZE);
	char *m = mmap(0, 4 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	TRY(__asm__ volatile("movaps %0, (%1)" ::"x"(_mm_set_pd(7, 6)), "r"(m + pg - 8) : "memory"));
	is("store over two untouched pages", !sig && *(double *)(m + pg - 8) == 6 && *(double *)(m + pg) == 7);
	mprotect(m + 2 * pg, pg, PROT_READ);
	TRY(__asm__ volatile("movaps %0, (%1)" ::"x"(_mm_set_pd(7, 6)), "r"(m + 2 * pg + 8) : "memory"));
	is("store to a read-only page refused", sig && trapno == 13);
	mprotect(m + 2 * pg, pg, PROT_NONE);
	TRY(__asm__ volatile("movaps (%1), %0" : "=x"(x) : "r"(m + 2 * pg + 8) : "memory"));
	is("load from a page without access refused", sig && trapno == 13);
	TRY(__asm__ volatile("movaps (%1), %0" : "=x"(x) : "r"(8) : "memory"));
	is("load from address 8 refused", sig && trapno == 13);
	TRY(__asm__ volatile("movaps (%1), %0" : "=x"(x) : "r"(0xffffff8000400008ull) : "memory"));
	is("load from a kernel address refused", sig && trapno == 13);
	TRY(__asm__ volatile("movaps %0, (%1)" ::"x"(x), "r"(0xffffff8000400888ull) : "memory"));
	is("store to a kernel address refused", sig && trapno == 13);
	TRY(__asm__ volatile("movaps (%1), %0" : "=x"(x) : "r"(0x8000000000000008ull) : "memory"));
	is("non-canonical address refused", sig && trapno == 13);
	TRY(__asm__ volatile("mov (%0), %%rax" ::"r"(0x8000000000000008ull) : "rax", "memory"));
	is("plain non-canonical load as before", sig && trapno == 13);
	TRY(__asm__ volatile("cli"));
	is("cli as before", sig && trapno == 13);
	TRY(__asm__ volatile("mov (%0), %%rax" ::"r"(m + 2 * pg) : "rax", "memory"));
	is("page fault as before", sig && trapno == 14);
	{ // the commpage: readable for everyone, written by nobody
		volatile double *cp = (double *)0x7fffffe00008ull;
		double was[2] = {cp[0], cp[1]};
		TRY(__asm__ volatile("movaps (%1), %0" : "=x"(x) : "r"(cp) : "memory"); _mm_storeu_pd(r, x));
		is("load from the commpage", sig ? trapno == 13 : !memcmp(r, was, 16));
		TRY(__asm__ volatile("movaps %0, (%1)" ::"x"(_mm_set_pd(7, 6)), "r"(cp) : "memory"));
		double is2[2] = {cp[0], cp[1]};
		is("store to the commpage refused", sig && trapno == 13 && !memcmp(is2, was, 16));
	}
	TRY(__asm__ volatile("movaps %0, (%1)" ::"x"(x), "r"(0x7ffffffff008ull) : "memory"));
	is("store over the end of user memory refused", sig && trapno == 13);
	{ // a file mapped read-only stays as it is
		FILE *f = tmpfile();
		double fd2[4] = {1, 2, 3, 4};
		fwrite(fd2, 1, 32, f);
		fflush(f);
		double *q = mmap(0, pg, PROT_READ, MAP_SHARED, fileno(f), 0);
		TRY(__asm__ volatile("movaps %0, (%1)" ::"x"(_mm_set_pd(7, 6)), "r"(q + 1) : "memory"));
		is("store to a file mapped read-only refused", sig && trapno == 13 && q[1] == 2 && q[2] == 3);
		fclose(f);
	}
	if (geteuid()) {
		int two = 0;
		is("kern.anssealign is for root only", sysctlbyname("kern.anssealign", 0, 0, &two, sizeof two) == -1 && errno == EPERM);
	}
	{ // a watchpoint on the operand: the kernel makes the access, so it isn't reported (as in read()), and nothing worse happens
		x86_debug_state64_t ds = {0}, back;
		ds.__dr0 = (uint64_t)(d + 1);
		ds.__dr7 = 0x400 | 1 | 0xf << 16;
		mach_msg_type_number_t dn = x86_DEBUG_STATE64_COUNT;
		thread_t me = mach_thread_self();
		if (!thread_set_state(me, x86_DEBUG_STATE64, (thread_state_t)&ds, dn)) {
			TRY(for (int i = 0; i < 1000; i++) __asm__ volatile("movaps (%0), %%xmm3" ::"r"(d + 1) : "xmm3"));
			is("watchpoint on the operand", !on ? sig : !sig || sig == SIGTRAP);
			dn = x86_DEBUG_STATE64_COUNT;
			thread_get_state(me, x86_DEBUG_STATE64, (thread_state_t)&back, &dn);
			memset(&ds, 0, sizeof ds);
			ds.__dr7 = 0x400;
			thread_set_state(me, x86_DEBUG_STATE64, (thread_state_t)&ds, x86_DEBUG_STATE64_COUNT);
		} else
			printf("     no debug registers here\n");
	}
	// the instruction itself over a page's end, with and without a page behind it
	char *k = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	static const uint8_t ins[] = {0x0f, 0x28, 0x07, 0xc3}; // movaps (%rdi), %xmm0; ret
	memcpy(k + pg - 4, ins, 4);
	munmap(k + pg, pg);
	mprotect(k, pg, PROT_READ | PROT_EXEC);
	TRY(x = ((__m128d (*)(void *))(k + pg - 4))(d + 1); _mm_storeu_pd(r, x));
	is("instruction at the end of its last page", !sig && r[0] == 2 && r[1] == 3);
	// single step over a misaligned access must stop right behind it
	static uint64_t after;
	sig = 0;
	if (!sigsetjmp(jb, 1)) {
		armed = 1;
		__asm__ volatile("lea 1f(%%rip), %%rax; mov %%rax, %1; pushfq; orq $0x100, (%%rsp); popfq; movaps (%0), %%xmm3; 1: nop; nop"
		                 :
		                 : "r"(d + 1), "m"(after)
		                 : "rax", "xmm3", "memory", "cc");
	}
	is("single step arrives as a trace trap", sig == SIGTRAP && at == after);
	shared = d + 1;
	pthread_t t[8];
	stop = 0;
	long torn = 0;
	d[1] = d[2] = 0; // 8-aligned halves are never torn
	if (c0 >= 0 && on) {
		pthread_create(&t[0], 0, writer, 0);
		double last = 0;
		for (int i = 0; i < 300000; i++) {
			double s = *(volatile double *)&d[1];
			torn += s < last || s != (double)(long)s;
			last = s;
		}
		stop = 1;
		pthread_join(t[0], 0);
		is("no torn halves", !torn);
		long wrong = 0;
		for (long i = 0; i < 8; i++) pthread_create(&t[i], 0, worker, (void *)(i + 1));
		for (int i = 0; i < 8; i++) {
			void *w;
			pthread_join(t[i], &w);
			wrong += (long)w;
		}
		is("8 threads, registers and rounding modes their own", !wrong);
		for (int k2 = 0; k2 < 3; k2++) {
			const int n = 300000;
			double t0 = now();
			for (int i = 0; i < n; i++) __asm__ volatile("movaps (%0), %%xmm3" ::"r"(d + 1) : "xmm3");
			double t1 = now();
			for (int i = 0; i < n; i++) __asm__ volatile("addpd (%0), %%xmm3" ::"r"(d + 1) : "xmm3");
			double t2 = now();
			for (int i = 0; i < n; i++) __asm__ volatile("movaps %%xmm3, (%0)" ::"r"(d + 1) : "memory");
			double t3 = now();
			printf("ns per access: load %.0f, addpd %.0f, store %.0f\n", (t1 - t0) / n * 1e9, (t2 - t1) / n * 1e9, (t3 - t2) / n * 1e9);
		}
	}
	if (c0 >= 0 && on) { // races: every outcome is one the program could have had without them, and the kernel lives
		vm_address_t view = 0;
		vm_prot_t cur, most;
		race_code = mmap(0, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		memcpy(race_code, ins, 4);
		int two = !vm_remap(mach_task_self(), &view, pg, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (vm_address_t)race_code, 0, &cur, &most,
		                    VM_INHERIT_NONE) &&
		          !mprotect((void *)view, pg, PROT_READ | PROT_EXEC);
		if (two) {
			long odd = 0, faults = 0;
			stop = 0;
			flips = 0;
			pthread_create(&t[0], 0, flip_code, 0);
			for (int i = 0; i < 400000; i++) {
				d[1] = 2, d[2] = 3;
				x = _mm_set_pd(5, 4);
				TRY(__asm__ volatile("call *%1" : "+x"(x) : "r"(view), "D"(d + 1) : "memory", "cc"));
				_mm_storeu_pd(r, x);
				faults += sig != 0;
				int loaded = r[0] == 2 && r[1] == 3 && d[1] == 2 && d[2] == 3,
				    stored = d[1] == 4 && d[2] == 5 && r[0] == 4 && r[1] == 5,
				    nothing = r[0] == 4 && r[1] == 5 && d[1] == 2 && d[2] == 3;
				odd += !(sig ? nothing : loaded || stored || nothing);
			}
			stop = 1;
			pthread_join(t[0], 0);
			printf("     code rewritten %ld times, %ld faults\n", (long)flips, faults);
			is("another thread rewrites the instruction", !odd && flips > 1000);
		} else
			printf("     no second view of a code page here\n");
		race_data = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		stop = 0;
		flips = 0;
		pthread_create(&t[0], 0, flip_page, 0);
		long faults = 0, through = 0;
		for (int i = 0; i < 200000; i++) {
			char *at2 = (char *)race_data + (i & 1 ? 4096 - 8 : 8);
			TRY(__asm__ volatile("movaps %0, (%1); movaps (%1), %0" : "+x"(x) : "r"(at2) : "memory"));
			faults += sig != 0, through += !sig;
		}
		stop = 1;
		pthread_join(t[0], 0);
		printf("     page taken away %ld times, %ld faults, %ld through\n", (long)flips, faults, through);
		is("another thread takes the page away", faults && through);
		struct sigaction al = {.sa_handler = alarm_h, .sa_flags = SA_RESTART};
		sigaction(SIGALRM, &al, 0);
		struct itimerval it = {{0, 200}, {0, 200}}, none = {{0, 0}, {0, 0}};
		flips = 0;
		setitimer(ITIMER_REAL, &it, 0);
		long wrong = 0;
		for (int i = 0; i < 1000000; i++) {
			x = _mm_set_pd(i, 1);
			__asm__ volatile("addpd (%1), %0" : "+x"(x) : "r"(hot + 1) : "memory");
			_mm_storeu_pd(r, x);
			wrong += r[0] != 1 || r[1] != i;
		}
		setitimer(ITIMER_REAL, &none, 0);
		printf("     %ld signals\n", (long)flips);
		is("signals in between", !wrong && flips > 100);
	}
	{
		const int n = 200000;
		char *f = mmap(0, (size_t)n * pg / 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		double t0 = now();
		for (int i = 0; i < n / 16; i++) f[(size_t)i * pg] = 1;
		printf("ns per zero-fill page fault: %.0f\n", (now() - t0) / (n / 16) * 1e9);
	}
	printf("count %lld (+%lld); %d bad\n", count(), count() - c0, bad);
	return bad != 0;
}
