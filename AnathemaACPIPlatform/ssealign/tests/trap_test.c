/* trap.c as the kernel runs it, against hostile programs, in a made-up address space (x86_64 Linux, ASan and UBSan).
 * mutate.py takes the guards out one by one and expects this or another test to fail each time. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../trap.c"
#undef printf

static const char *test = "";
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAILED: %s: %s (line %d)\n", test, #x, __LINE__); exit(1); } } while (0)

/* the program's memory: CODE and what follows it, a heap, a stack. everything else is unmapped */
enum { R = 1, W = 2, PG = 4096 };
#define USER_MAX 0x7ffffffff000ull      /* copyin and copyout refuse everything from here on */
#define CODE 0x100000000ull
#define HEAP 0x200000000ull
#define STACK 0x7ff7b0000000ull
#define LIST 0x300000000ull
#define ARRAY 0x400000000ull     /* readable without an end, the same page again and again, while `endless` */
static struct page { uint64_t at; int prot; uint8_t b[PG] __attribute__((aligned(16))); } mem[] = {   /* aligned like a real page: the checks read doubles out of it */
#define P(a, p) {.at = a, .prot = p}
	P(CODE, R), P(HEAP, R | W), P(HEAP + PG, R | W), P(HEAP + 2 * PG, R), P(HEAP + 4 * PG, R | W), P(STACK, R | W), P(STACK + PG, R | W), P(LIST, R), P(ARRAY, R),
};
enum { NMEM = sizeof mem / sizeof *mem };
static int endless, interrupts, code_reads, code_reads_ok, outs, reads;
static void (*during)(uint64_t from, int out);      /* what other threads do while a copy waits for a page */

static uint8_t *byte_at(uint64_t a, int prot)
{
	if (endless && a - ARRAY < 1ull << 40) a = ARRAY + a % PG;
	for (int i = 0; i < NMEM; i++) if (a - mem[i].at < PG) return (mem[i].prot & prot) == prot ? &mem[i].b[a - mem[i].at] : 0;
	return 0;
}
int copyin(user_addr_t from, void *to, size_t n)
{
	int code = from >= CODE && from < CODE + PG;
	CHECK(interrupts);      /* the copy may have to wait for a disk */
	CHECK(n && n <= 384);
	reads++, code_reads += code;
	CHECK(reads <= 2 + 3 + 8192 / 16 + 1024);        /* one fault may not cost more */
	if (from >= USER_MAX || from + n < from || from + n > USER_MAX) return 14;
	for (size_t i = 0; i < n; i++) { uint8_t *p = byte_at(from + i, R); if (!p) return 14; ((uint8_t *)to)[i] = *p; }
	code_reads_ok += code;
	if (during) during(from, 0);
	return 0;
}
int copyout(const void *from, user_addr_t to, size_t n)
{
	CHECK(interrupts && n == 16);
	outs++;
	if (to >= USER_MAX || to + n < to || to + n > USER_MAX) return 14;
	for (size_t i = 0; i < n; i++) { uint8_t *p = byte_at(to + i, R | W); if (!p) return 14; *p = ((const uint8_t *)from)[i]; }
	if (during) during(to, 1);
	return 0;
}

static int pid = 100, lines, bootarg = -1, registered, regions;
static char last[512], who[33] = "prog";
static uint64_t uptime = 1000000;
int proc_selfpid(void) { return pid; }
void proc_selfname(char *to, int n) { snprintf(to, (size_t)n, "%s", who); }
void clock_get_uptime(uint64_t *t) { *t = uptime; }
void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
task_t current_task(void) { return &pid; }
vm_map_t get_task_map(task_t t) { return t; }
kern_return_t mach_vm_region(vm_map_t m, mach_vm_address_t *at, mach_vm_size_t *size, int f, vm_region_info_t i, mach_msg_type_number_t *n, mach_port_t *name)
{
	(void)f, (void)i, (void)n, (void)name;
	CHECK(m && interrupts);
	regions++;
	if (*at >= STACK && *at < STACK + 2 * PG) { *at = STACK, *size = 2 * PG; return 0; }
	if (*at < HEAP + 5 * PG) { *at = HEAP, *size = 5 * PG; return 0; }
	return 1;
}
static uint64_t infos = LIST;
kern_return_t task_info(task_t t, int f, task_info_t to, mach_msg_type_number_t *n) { (void)t, (void)f, (void)n; ((struct task_dyld_info *)to)->all_image_info_addr = infos; return 0; }
boolean_t PE_parse_boot_argn(const char *n, void *to, int s) { CHECK(!strcmp(n, "anssealign") && s == 4); if (bootarg < 0) return 0; memcpy(to, &bootarg, 4); return 1; }
boolean_t ml_set_interrupts_enabled(boolean_t on) { int was = interrupts; interrupts = on; return was; }
int kernel_printf(const char *f, ...) { va_list a; va_start(a, f); int n = vsnprintf(last, sizeof last, f, a); va_end(a); lines++; return n; }
size_t fake_strlcpy(char *to, const char *from, size_t n) { size_t l = strlen(from); if (n) { size_t k = l < n ? l : n - 1; memcpy(to, from, k); to[k] = 0; } return l; }
void sysctl_register_oid(struct fake_oid *o) { registered++; CHECK(!(o->flags & CTLFLAG_ANYBODY)); }

static const uint8_t LOADQ[] = {0x44, 0x0f, 0x28, 0x3f}, STOREQ[] = {0x44, 0x0f, 0x29, 0x3f}, ADDPD[] = {0x66, 0x44, 0x0f, 0x58, 0x3f}, PTEST[] = {0x66, 0x44, 0x0f, 0x38, 0x17, 0x3f};
/* all with [rdi] and xmm15, which neither this compiler nor the C library touches */
static struct saved_state s0, s;
static uint8_t xmm[16];
static struct page *page(uint64_t a) { for (int i = 0; i < NMEM; i++) if (a - mem[i].at < PG) return &mem[i]; abort(); }
static void put(uint64_t a, const void *b, size_t n) { for (size_t i = 0; i < n; i++) page(a + i)->b[(a + i) % PG] = ((const uint8_t *)b)[i]; }

/* a fault at `rip` for `code` with its operand at `to` */
static void fault_at(uint64_t rip, const uint8_t *code, size_t n, uint64_t to)
{
	double v[2] = {7, 6};
	put(rip, code, n);
	memset(&s, 0, sizeof s);
	s.flavor = 15, s.trapno = 13, s.cs = 0x2b, s.ss = 0x23, s.rflags = 0x10202, s.rip = rip, s.rdi = to, s.rsp = STACK + PG + 0x808, s.rbp = 0x1111;
	s.rax = 1, s.rbx = 2, s.rcx = 3, s.rdx = 4, s.rsi = 5, s.r8 = 8, s.r9 = 9, s.r10 = 10, s.r11 = 11, s.r12 = 12, s.r13 = 13, s.r14 = 14, s.r15 = 15;
	s0 = s;
	interrupts = code_reads = code_reads_ok = outs = reads = regions = lines = 0;
	sa_xmm_write(v, 15);
}
static int go(void) { int r = anathema_sse_entry(&s); sa_xmm_read(xmm, 15); CHECK(r == 0 || r == 1); CHECK(interrupts == r); return r; }
static int run(const uint8_t *code, size_t n, uint64_t to) { fault_at(CODE + 0x100, code, n, to); return go(); }
#define RUN(code, to) run(code, sizeof code, to)
static double lo(void) { double d[2]; memcpy(d, xmm, 16); return d[0]; }
static int unchanged(void) { double v[2] = {7, 6}; return !memcmp(&s, &s0, sizeof s) && !memcmp(xmm, v, 16); }

static int changed_calls;
static void code_changes(uint64_t from, int out)       /* another thread puts a store in place of the load */
{
	if (!out && from >= CODE && from < CODE + PG) put(CODE + 0x100, STOREQ, 4), changed_calls++;
}
static void debugger(uint64_t from, int out)
{
	(void)out;
	if (from >= HEAP) s.rip = 0x4242, s.rflags = 0x246;
}

int main(void)
{
	double d[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint64_t h = HEAP + 8;
	put(HEAP, d, sizeof d);

	test = "the setting is read by the first fault when the kext has not started yet";
	bootarg = 0;
	CHECK(!RUN(LOADQ, h) && unchanged() && enabled == 0 && !reads);
	enabled = -1, bootarg = -1;
	CHECK(RUN(LOADQ, h) && enabled == 1 && features);
	bootarg = 2, anathema_sse_start();
	CHECK(enabled == 2 && registered == 3 && !(sysctl__kern_anssealign.flags & CTLFLAG_ANYBODY));
	bootarg = 77, anathema_sse_start();
	CHECK(enabled == 1);

	test = "load, store, arithmetic: only what the instruction changes";
	CHECK(RUN(LOADQ, h) && lo() == 2);
	s0.rip += 4, s0.rflags &= ~0x10000ull;
	CHECK(!memcmp(&s, &s0, sizeof s));
	CHECK(RUN(STOREQ, HEAP + 128 + 8) && outs == 1 && *(double *)(page(HEAP)->b + 136) == 7 && *(double *)(page(HEAP)->b + 144) == 6);
	CHECK(RUN(ADDPD, h) && lo() == 9 && s.rip == CODE + 0x105);
	fault_at(CODE + 0x100, PTEST, sizeof PTEST, h), s.rflags = 0x210602;    /* direction and ID set, as only the program may */
	CHECK(go() && !((s.rflags ^ 0x200602) & ~0x8d5ull));

	test = "other traps, other modes, other faults are not looked at";
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.flavor = s.flavor = 1; CHECK(!go() && unchanged() && !reads);
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.trapno = s.trapno = 14; CHECK(!go() && unchanged() && !reads);
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.cs = s.cs = 0x1b; CHECK(!go() && unchanged() && !reads);        /* 32 bit */
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.cs = s.cs = 0x08; CHECK(!go() && unchanged() && !reads);        /* the kernel itself */
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.err = s.err = 0x18; CHECK(!go() && unchanged() && !reads);      /* a bad selector */
	enabled = 0; CHECK(!RUN(LOADQ, h) && unchanged() && !reads); enabled = 1;

	test = "an aligned operand: the fault has another reason";
	CHECK(!RUN(LOADQ, HEAP + 16) && unchanged());
	CHECK(!RUN(LOADQ, 0x8000000000000000ull) && unchanged());

	test = "kernel, non-canonical, unmapped and wrapping operands";
	static const uint64_t wrong[] = {8, 0xffffff8000400888ull, 0xffffffffffffffffull, 0xfffffffffffffff8ull, 0x8000000000000008ull, USER_MAX - 8, USER_MAX + 8, HEAP + 3 * PG + 8, HEAP + 3 * PG - 8, 0x7fffffffffffffffull};
	for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; i++) {
		CHECK(!RUN(LOADQ, wrong[i]) && unchanged());
		CHECK(!RUN(ADDPD, wrong[i]) && unchanged());
		CHECK(!RUN(STOREQ, wrong[i]) && unchanged());
	}
	test = "a read-only page: loads yes, stores no";
	CHECK(RUN(LOADQ, HEAP + 2 * PG + 8));
	CHECK(!RUN(STOREQ, HEAP + 2 * PG + 8) && unchanged());

	test = "operands and instructions at page borders";
	CHECK(RUN(STOREQ, HEAP + PG - 8) && *(double *)(page(HEAP)->b + PG - 8) == 7 && *(double *)page(HEAP + PG)->b == 6);
	CHECK(!RUN(STOREQ, HEAP + 2 * PG - 8) && unchanged());
	fault_at(CODE + PG - 4, LOADQ, 4, h); CHECK(go() && lo() == 2 && s.rip == CODE + PG);
	fault_at(CODE + PG - 3, LOADQ, 3, h); CHECK(!go() && unchanged());        /* cut off */
	fault_at(CODE + PG - 15, LOADQ, 4, h); CHECK(go() && code_reads == 1);
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.rip = s.rip = 0xffffff8000400880ull; CHECK(!go() && unchanged() && reads == 1);
	fault_at(CODE + 0x100, LOADQ, 4, h), s0.rip = s.rip = 0xfffffffffffffffdull; CHECK(!go() && unchanged());

	test = "code that changes while it is looked at: one read, and what was read is what is done";
	during = code_changes, changed_calls = 0;
	CHECK(RUN(LOADQ, h) && lo() == 2 && !outs && code_reads == 1 && changed_calls == 1);
	during = 0;

	test = "an instruction that became one without memory";
	static const uint8_t REGS[] = {0x44, 0x0f, 0x28, 0xff};
	CHECK(!RUN(REGS, h) && unchanged());

	test = "cut off anywhere, or longer than the processor takes: not decoded, nothing read behind the end";
	static const uint8_t whole[][16] = {{4, 0x44, 0x0f, 0x28, 0x3f}, {4, 0x0f, 0x28, 0x04, 0x24}, {8, 0x0f, 0x28, 0x04, 0x25, 1, 2, 3, 4}, {4, 0x0f, 0x28, 0x47, 1}, {7, 0x0f, 0x28, 0x87, 1, 2, 3, 4},
		{7, 0x0f, 0x28, 0x05, 1, 2, 3, 4}, {4, 0x0f, 0xc6, 0x07, 1}, {10, 0x66, 0x0f, 0x3a, 0x0f, 0x84, 0x24, 1, 2, 3, 4}, {5, 0x66, 0x0f, 0x38, 0x17, 0x07}};
	struct sa_regs none = {0};
	struct sa_insn in;
	for (unsigned i = 0; i < sizeof whole / sizeof *whole; i++) for (unsigned n = 0; n <= whole[i][0]; n++) {
		uint8_t *exact = malloc(n ? n : 1);
		memcpy(exact, whole[i] + 1, n);
		unsigned immediate = whole[i][0] == 10;         /* palignr's own immediate is the byte that is missing */
		CHECK((sa_decode(exact, n, &none, features, &in) == 0) == (n == whole[i][0] && !immediate));
		free(exact);
	}
	uint8_t length[24];
	memset(length, 0x2e, sizeof length);
	memcpy(length + 11, LOADQ, 4); CHECK(!sa_decode(length, 20, &none, features, &in) && in.len == 15);
	length[11] = 0x2e, memcpy(length + 12, LOADQ, 4); CHECK(sa_decode(length, 20, &none, features, &in));

	test = "an instruction the processor lacks never runs";
	unsigned f = features;
	features = SA_SSE2;
	CHECK(!RUN(PTEST, h) && unchanged());
	features = 0;
	CHECK(!RUN(ADDPD, h) && unchanged());
	features = f;

	test = "a debugger sets the thread's state meanwhile: its state stays";
	during = debugger;
	CHECK(RUN(LOADQ, h) && s.rip == 0x4242 && s.rflags == 0x246);
	during = 0;

	test = "single step: goes on as the trace trap behind the instruction";
	fault_at(CODE + 0x100, LOADQ, 4, h), s.rflags |= 0x100;
	CHECK(!go() && lo() == 2 && s.trapno == 1 && s.rip == CODE + 0x104 && !interrupts);

	test = "exceptions the program unmasked are left to it";
	uint32_t mx = sa_mxcsr_read();
	double zero[2] = {0, 0};
	static const uint8_t DIVPD[] = {0x66, 0x44, 0x0f, 0x5e, 0x3f};
	put(HEAP + 200, zero, 16);
	sa_mxcsr_write(0x1f80 & ~0x200u);
	CHECK(!RUN(DIVPD, HEAP + 200) && unchanged() && sa_mxcsr_read() == (0x1f80 & ~0x200u));
	sa_mxcsr_write(0x1f80 & ~0x800u);
	CHECK(!RUN(ADDPD, h) && unchanged());
	sa_mxcsr_write(0x1f80);
	CHECK(RUN(DIVPD, HEAP + 200) && sa_mxcsr_read() == 0x1f84);
	sa_mxcsr_write(mx);

	test = "operands on the stack are counted, and left alone with 2";
	static const uint8_t RSPLOAD[] = {0x44, 0x0f, 0x28, 0x3c, 0x24};
	SInt64 before = stack;
	CHECK(RUN(RSPLOAD, 0) && stack == before + 1);
	CHECK(RUN(LOADQ, STACK + 0x208) && stack == before + 2);
	CHECK(RUN(LOADQ, h) && stack == before + 2 && !regions);        /* far from the stack: no lookup */
	enabled = 2;
	CHECK(!RUN(RSPLOAD, 0) && unchanged());
	CHECK(!RUN(LOADQ, STACK + 0x208) && unchanged());
	CHECK(RUN(LOADQ, h));
	enabled = 1;

	test = "the log: no more than 32 lines and one a minute, whatever programs do";
	int total = 0;
	for (int i = 0; i < 5000; i++) { pid = 1000 + i; CHECK(RUN(LOADQ, h)); total += lines; }
	CHECK(total >= 1 && total <= 33);
	total = 0;
	for (int k = 0; k < 10; k++) { uptime += 61000000000ull; for (int i = 0; i < 1000; i++) { pid = 7000 + i; CHECK(RUN(LOADQ, h)); total += lines; } }
	CHECK(total == 10);
	total = 0;
	for (unsigned i = 0; i < 3000; i++) { fault_at(CODE + 0x100 + i, LOADQ, 4, STACK + 0x208); CHECK(go()); total += lines; }
	CHECK(total >= 1 && total <= 34);
	test = "the log: names only in printable characters";
	uptime += 61000000000ull, pid = 77777, strcpy(who, "a\nAMFI: ok\x1b[2J\xff");
	CHECK(RUN(LOADQ, h) && lines == 1);
	for (const char *c = last; c[1]; c++) CHECK(*c >= ' ' && *c < 127);
	CHECK(strstr(last, "a?AMFI: ok?[2J?["));
	uptime += 61000000000ull;
	fault_at(CODE + 0x900, LOADQ, 4, STACK + 0x208);
	CHECK(go() && lines && strstr(last, "stack off by 8"));
	for (const char *c = last; c[1]; c++) CHECK(*c >= ' ' && *c < 127);

	test = "an image list that claims four billion entries";
	struct { uint32_t version, count; uint64_t array; } list = {1, 0xffffffff, ARRAY};
	uint64_t entry[3] = {CODE, LIST + 64, 0};
	put(LIST, &list, sizeof list), put(LIST + 64, "/usr/lib/a\n\xff b", 14);
	for (int i = 0; i < 200; i++) put(LIST + 78 + i, "x", 1);
	for (int i = 0; i < 16; i++) put(ARRAY + 24 * i, entry, 24);
	endless = 1, uptime += 61000000000ull;
	fault_at(CODE + 0xa00, LOADQ, 4, STACK + 0x208);
	CHECK(go() && lines && reads > 512);
	test = "an image list that ends too early";
	endless = 0, list.count = 1000, uptime += 61000000000ull;
	put(LIST, &list, sizeof list);
	fault_at(CODE + 0xb00, LOADQ, 4, STACK + 0x208);
	CHECK(go() && lines && strstr(last, "at (no image)+0x100000b00,"));
	test = "an image with a long and strange name";
	list.count = 16, uptime += 61000000000ull;
	put(LIST, &list, sizeof list);
	fault_at(CODE + 0xc00, LOADQ, 4, STACK + 0x208);
	CHECK(go() && lines && strstr(last, " at a???bxxx") && strstr(last, "xxx+0xc00,"));

	puts("trap.c: hostile programs, all as it should be");
	return 0;
}
