/* The emulation against the processor itself (x86_64 Linux). Random instructions of every kind in insns.def and every
 * addressing form, random registers, data, rounding and flush modes: each runs natively with its operand aligned, then
 * misaligned, where the processor's fault goes to sa_step() on the live SSE registers, as in the kernel. All registers,
 * flags, MXCSR and memory must come out the same. Then the decoder against the documented encodings (encodings.h), which
 * needs no particular processor, and the documented ones against this processor. Built without SSE like the kernel code.
 * cpu_test [ROUNDS] [SEED] [HIDE]: HIDE are SA_ bits to treat as if cpuid did not list them. Under a hypervisor cpuid may
 * keep quiet about instructions the processor has (GFNI on some of the CI's runners): the handler leaves those alone.
 *
 * In macOS on our kernel the same program checks the kernel itself: nothing is carried out here, the faults must not arrive.
 * As root, for the settings (clang -arch x86_64 -O2 -mno-mmx -mno-sse cpu_test.c ../decode.c ../step.c ../run.S). */
#ifdef __APPLE__
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <sys/types.h>
#include <sys/sysctl.h>
#define U "_"
#else
#define _GNU_SOURCE
#define U ""
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include "../ssealign.h"
#include "encodings.h"

struct state { uint64_t gpr[16]; uint8_t xmm[16][16]; uint32_t mxcsr, pad; uint64_t rflags; };
struct state in_st, out_st;     /* named in the assembly below */
uint64_t host_rsp, entry, tmp_rax;
void run_insn(void);
void run_back(void);
/* loads in_st, jumps to `entry`; the code there ends with a jump to run_back, which fills out_st */
__asm__(".text\n.globl " U "run_insn, " U "run_back\n" U "run_insn:\n"
	"push %rbx; push %rbp; push %r12; push %r13; push %r14; push %r15; mov %rsp, " U "host_rsp(%rip)\n"
	"lea " U "in_st(%rip), %rax\n"
	".irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n movups 128+16*\\n(%rax), %xmm\\n\n .endr\n"
	"ldmxcsr 384(%rax)\n push 392(%rax); popf\n"
	"mov 8(%rax), %rcx; mov 16(%rax), %rdx; mov 24(%rax), %rbx; mov 32(%rax), %rsp; mov 40(%rax), %rbp; mov 48(%rax), %rsi; mov 56(%rax), %rdi\n"
	"mov 64(%rax), %r8; mov 72(%rax), %r9; mov 80(%rax), %r10; mov 88(%rax), %r11; mov 96(%rax), %r12; mov 104(%rax), %r13; mov 112(%rax), %r14; mov 120(%rax), %r15\n"
	"mov (%rax), %rax\n jmp *" U "entry(%rip)\n"
	U "run_back:\n mov %rax, " U "tmp_rax(%rip)\n lea " U "out_st(%rip), %rax\n"
	"mov %rcx, 8(%rax); mov %rdx, 16(%rax); mov %rbx, 24(%rax); mov %rsp, 32(%rax); mov %rbp, 40(%rax); mov %rsi, 48(%rax); mov %rdi, 56(%rax)\n"
	"mov %r8, 64(%rax); mov %r9, 72(%rax); mov %r10, 80(%rax); mov %r11, 88(%rax); mov %r12, 96(%rax); mov %r13, 104(%rax); mov %r14, 112(%rax); mov %r15, 120(%rax)\n"
	"mov " U "host_rsp(%rip), %rsp\n pushf; pop 392(%rax)\n stmxcsr 384(%rax)\n"
	".irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n movups %xmm\\n, 128+16*\\n(%rax)\n .endr\n"
	"mov " U "tmp_rax(%rip), %rcx; mov %rcx, (%rax)\n"
	"push $0x1f80; ldmxcsr (%rsp); pop %rax; push $0x202; popf\n emms\n"
	"pop %r15; pop %r14; pop %r13; pop %r12; pop %rbp; pop %rbx; ret\n");

static unsigned features;
static int emulate, steps, sig, trap;   /* sig: the instruction ended in this signal */
int sa_copyin(uint64_t from, void *to, unsigned n) { for (unsigned i = 0; i < n; i++) ((volatile uint8_t *)to)[i] = ((uint8_t *)from)[i]; return 0; }
int sa_copyout(const void *from, uint64_t to, unsigned n) { for (unsigned i = 0; i < n; i++) ((volatile uint8_t *)to)[i] = ((const uint8_t *)from)[i]; return 0; }

int sa_wanted(const struct sa_regs *r, const struct sa_insn *in) { (void)r, (void)in; return 1; }

static uint64_t sig_rsp;
#ifdef __APPLE__
static void handler(int s, siginfo_t *si, void *u)
{
	mcontext_t m = ((ucontext_t *)u)->uc_mcontext;
	(void)si;
	trap = m->__es.__trapno, sig = s;
	sig_rsp = m->__ss.__rsp, m->__ss.__rsp = 0;     /* 27 returns to no thread whose rsp is not canonical: go() puts it back */
	m->__ss.__rip = (uint64_t)(uintptr_t)run_back;
}
static long long carried_out(void) { long long v = -1; size_t n = sizeof v; return sysctlbyname("kern.anssealign_count", &v, &n, 0, 0) ? -1 : v; }
static void setting(int v) { if (sysctlbyname("kern.anssealign", 0, 0, &v, sizeof v)) { perror("kern.anssealign"); exit(2); } }
#else
static const int greg[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI, REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
static void handler(int s, siginfo_t *si, void *u)
{
	greg_t *g = ((ucontext_t *)u)->uc_mcontext.gregs;
	void *fp = ((ucontext_t *)u)->uc_mcontext.fpregs;
	(void)si;
	trap = (int)g[REG_TRAPNO];
	if (emulate && s == SIGSEGV && trap == 13) {
		struct sa_regs r;
		for (int i = 0; i < 16; i++) r.gpr[i] = (uint64_t)g[greg[i]];
		r.rip = (uint64_t)g[REG_RIP], r.rflags = (uint64_t)g[REG_EFL];
		__asm__ volatile("fxrstorq (%0)" :: "r"(fp) : "memory");
		int ok = sa_step(&r, features);
		__asm__ volatile("fxsaveq (%0)" :: "r"(fp) : "memory");
		if (ok) {
			steps++;
			g[REG_RIP] = (greg_t)r.rip, g[REG_EFL] = (greg_t)r.rflags;
			return;
		}
	}
	sig = s;
	g[REG_RIP] = (greg_t)(uintptr_t)run_back;
}
static long long carried_out(void) { return steps; }
static void setting(int v) { (void)v; }
#endif

static void go(void) { sig_rsp = 0; run_insn(); if (sig_rsp) out_st.gpr[4] = sig_rsp; }

static uint64_t seed;
static uint64_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed * 0x2545f4914f6cdd1dull; }
static void rnd_vec(uint8_t *v)
{
	static const uint32_t f[] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000, 0x7f800001, 1, 0x007fffff, 0x00800000, 0x7f7fffff, 0x4b000000, 0x3f000000, 0x40490fdb, 0xcf000000};
	static const uint64_t d[] = {0, 1ull << 63, 0x3ff0000000000000, 0xbff8000000000000, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000, 0x7ff0000000000001, 1, 0x0010000000000000, 0x7fefffffffffffff, 0x41e0000000000000, 0x3810000000000000, 0x47f0000000000000, 0x3fd5555555555555, 0x000fffffffffffff};
	uint64_t q[2] = {rnd(), rnd()}, k = rnd() % 4;
	if (k == 1) for (int i = 0; i < 2; i++) q[i] = f[rnd() % 16] | (uint64_t)f[rnd() % 16] << 32;
	if (k == 2) for (int i = 0; i < 2; i++) q[i] = d[rnd() % 16];
	memcpy(v, q, 16);
}

#define PG 4096
static uint8_t *code, *data;    /* below 2 GB where that is possible, for absolute operands */
#ifdef __APPLE__        /* 27 has no pages that can be written and run, and no addresses below 4 GB */
enum { LOW = 0 };
static void writable(int on) { if (mprotect(code, PG, PROT_READ | (on ? PROT_WRITE : PROT_EXEC))) exit(2); }
#else
enum { LOW = 1 };
static void writable(int on) { (void)on; }
#endif
static uint8_t image[96];       /* what is in memory around the operand */

struct op { uint8_t pfx, map, op, imm, fl, fp; uint16_t feat; };
enum { FP = SA_FP, IMM = SA_IMM, FL = SA_FL };
static const struct op ops[] = {
	{1, 1, 0x28}, {0, 1, 0x28}, {1, 1, 0x6f}, {1, 1, 0x29}, {0, 1, 0x29}, {1, 1, 0x7f}, {0, 1, 0x2b}, {1, 1, 0x2b}, {1, 1, 0xe7}, {1, 2, 0x2a, .feat = SA_SSE41},
#define NP 0
#define P66 1
#define PF3 2
#define PF2 3
#define OP(p, m, o, ft, f) {p, m, o, !!((f) & IMM), !!((f) & FL), !!((f) & FP), SA_##ft},
#include "../insns.def"
};
#define NOPS (sizeof ops / sizeof *ops)

/* the instruction `o` with form choices from `form`, its operand at `target`; sets the registers in in_st it needs */
static unsigned encode(const struct op *o, uint64_t form, uint64_t target, uint8_t imm)
{
	uint8_t *p = code;
	unsigned kind = form % 8, reg = (form >> 3) & 15, base = (form >> 7) & 15, index = (form >> 11) & 15, scale = (form >> 15) & 3;
	unsigned a32 = LOW && !((form >> 17) & 7), w = (form >> 20) & 1, junk = (form >> 21) & 7;
	uint64_t *g = in_st.gpr;
	if (!LOW && kind == 6) kind = 7;
	writable(1);
	if (junk == 1) *p++ = 0x3e;
	if (o->pfx == 1) *p++ = 0x66;
	if (junk == 2) *p++ = 0x2e;
	if (junk == 3 && o->pfx == 1) *p++ = 0x66;
	if (a32) *p++ = 0x67;
	if (o->pfx > 1) *p++ = o->pfx == 2 ? 0xf3 : 0xf2;
	/* kind 0-2: [base + 0/8/32 bits], 3-5: [base + index*scale + 0/8/32], 6: [disp32] or [index*scale + disp32], 7: [rip + disp32] */
	int sib = (kind >= 3 && kind <= 6) || (kind < 3 && (base & 7) == 4);
	unsigned mod = kind < 6 ? kind % 3 : 0;
	if (kind == 6 && ((form >> 24) & 1)) index = 4;
	if (kind == 6 && a32 && index != 4) index = 4;
	if (mod == 0 && kind < 6 && (base & 7) == 5) mod = 1;
	if (kind >= 3 && kind < 6 && index == base) index = 4;
	if (kind < 3) index = 4;
	if (kind == 7) base = index = 0;
	if (kind == 6) base = 5;
	uint8_t rex = (uint8_t)(0x40 | w << 3 | (reg >> 3) << 2 | (index >> 3) << 1 | base >> 3);
	if (rex != 0x40 || junk == 4) *p++ = rex;
	*p++ = 0x0f;
	if (o->map > 1) *p++ = o->map == 2 ? 0x38 : 0x3a;
	*p++ = o->op;
	*p++ = (uint8_t)(mod << 6 | (reg & 7) << 3 | (kind == 7 ? 5 : sib ? 4 : base & 7));
	if (kind != 7 && sib) *p++ = (uint8_t)(scale << 6 | (index & 7) << 3 | (base & 7));
	int32_t disp = mod == 1 ? (int8_t)(form >> 32) : mod == 2 ? (int32_t)(form >> 32) : 0;
	uint64_t x = index == 4 ? 0 : g[index] << scale;
	if (kind == 7) disp = (int32_t)(target - (uint64_t)(p + 4 + o->imm));
	else if (kind == 6) {
		if (index != 4) g[index] = (rnd() & 0xffff), x = g[index] << scale;
		disp = (int32_t)(target - x);
	} else {
		g[base] = target - x - (uint64_t)(int64_t)disp;
		if (a32) g[base] ^= rnd() << 32;
	}
	unsigned n = mod == 1 ? 1 : mod == 2 || kind >= 6 ? 4 : 0;
	memcpy(p, &disp, n), p += n;
	if (o->imm) *p++ = imm;
	unsigned len = (unsigned)(p - code);
	uint64_t back = (uint64_t)(uintptr_t)run_back;
	const uint8_t j[6] = {0xff, 0x25};
	memcpy(p, j, 6), memcpy(p + 6, &back, 8);
	writable(0);
	return len;
}

static void place(uint64_t target) { for (int i = 0; i < 96; i++) data[PG - 48 + i] = 0; memcpy((void *)(target - 32), image, 80); }
static void fail(const char *why, const struct op *o, unsigned len)
{
	printf("FAILED: %s: prefix %d map %d opcode %02x, bytes", why, o->pfx, o->map, o->op);
	for (unsigned i = 0; i < len; i++) printf(" %02x", code[i]);
	printf("\nsignal %d, trap %d, MXCSR before %x, after %x\n", sig, trap, in_st.mxcsr, out_st.mxcsr);
	exit(1);
}

static unsigned long n_done, n_declined, n_itself;
static void one(const struct op *o, int unmasked)
{
	uint64_t form = rnd(), rsp_low = rnd() & 0xffff;
	uint8_t imm = (uint8_t)rnd();
	struct state start, native;
	for (int i = 0; i < 16; i++) in_st.gpr[i] = rnd(), rnd_vec(in_st.xmm[i]);
	(void)rsp_low;
	in_st.mxcsr = (uint32_t)((unmasked ? rnd() & 0x1f80 : 0x1f80) | (rnd() & 0xe040) | (rnd() % 2 ? rnd() & 0x3f : 0));
	/* a sticky flag whose exception is unmasked raises nothing by itself */
	in_st.rflags = 0x202 | (rnd() & 0x8d5);
	for (int i = 0; i < 80; i += 16) rnd_vec(image + i);
	start = in_st;
	uint64_t aligned = (uint64_t)data + PG - 16 + (rnd() % 2) * 16, mis = aligned - 16 + 1 + rnd() % 15;

	uint64_t s0 = seed;     /* encode() draws numbers too: the same ones both times */
	unsigned len = encode(o, form, aligned, imm);
	place(aligned);
	struct state set = in_st;
	entry = (uint64_t)code, emulate = 0, sig = 0;
	go();
	int native_sig = sig;
	native = out_st;
	for (int i = 0; i < 16; i++) if (native.gpr[i] != set.gpr[i]) fail("test: a general register changed natively", o, len);
	uint8_t mem[80];
	memcpy(mem, (void *)(aligned - 32), 80);
	if (native_sig && native_sig != SIGFPE) fail("test: fault on an aligned operand", o, len);

	in_st = start, seed = s0;
	len = encode(o, form, mis, imm);
	place(mis);
	set = in_st, emulate = 1, sig = 0, steps = 0;
	long long count = carried_out();
	go();
	count = carried_out() - count;
	if (native_sig || sig) {
		if (native_sig && !sig) fail("the program wanted an exception and did not get one", o, len);
		if (!native_sig && (start.mxcsr & 1 << 11)) fail("declined", o, len);
		if (trap != 13) fail("a wrong trap", o, len);
		if (memcmp(set.xmm, out_st.xmm, 256) || out_st.mxcsr != set.mxcsr || memcmp((void *)(mis - 32), image, 80)) fail("declined, but something changed", o, len);
		n_declined++;
		return;
	}
	if (!count && o->feat >= SA_AES) { n_itself++; return; } /* AMD's Zen 3 has no alignment check on the SHA ones */
	if (LOW ? count != 1 : count < 1) fail("the processor did the misaligned access itself", o, len);
	if (memcmp(set.gpr, out_st.gpr, 128)) fail("general registers", o, len);
	if (memcmp(native.xmm, out_st.xmm, 256)) fail("SSE registers", o, len);
	if (native.mxcsr != out_st.mxcsr) fail("MXCSR", o, len);
	if ((native.rflags ^ out_st.rflags) & 0x10cd5) fail("RFLAGS", o, len);
	if (memcmp(mem, (void *)(mis - 32), 80)) fail("memory", o, len);
	n_done++;
}

static int dangerous(int map, int op)   /* system calls, jumps, segment registers */
{
	return map == 1 && (op == 0x05 || op == 0x07 || op == 0x34 || op == 0x35 || (op >= 0x80 && op <= 0x8f) || op == 0xa0 || op == 0xa1 || op == 0xa8 || op == 0xa9 ||
	    op == 0xb2 || op == 0xb4 || op == 0xb5 || op == 0x38 || op == 0x3a || op == 0xa6 || op == 0xa7 || op == 0x37 || op == 0x01);
}
static const uint8_t pfx_byte[4] = {0, 0x66, 0xf3, 0xf2};
static uint8_t *opcode_at(uint8_t *p, int pfx, int map, int op, int w)
{
	if (pfx_byte[pfx]) *p++ = pfx_byte[pfx];
	if (w) *p++ = 0x48;
	*p++ = 0x0f;
	if (map > 1) *p++ = map == 2 ? 0x38 : 0x3a;
	*p++ = (uint8_t)op;
	return p;
}

/* The decoder knows the listed encodings and nothing else, each with its own feature, its length and its kind */
static void documented(void)
{
	unsigned n = 0;
	for (int map = 1; map <= 3; map++) for (int pfx = 0; pfx < 4; pfx++) for (int op = 0; op < 256; op++) {
		if (map == 1 && (op == 0x38 || op == 0x3a)) continue;   /* the way into the other two maps */
		uint8_t b[15] = {0};
		struct sa_insn in;
		struct sa_regs r = {0};
		unsigned len = (unsigned)(opcode_at(b, pfx, map, op, 0) - b) + 1;       /* and modrm 0: [rax] */
		int l = find_listed(pfx, map, op), known = !sa_decode(b, 15, &r, ~0u, &in);
		const char *wrong = 0;
		if (known != (l >= 0)) wrong = known ? "the decoder knows it, the list does not" : "documented, but the decoder does not know it";
		else if (known && (is_any_address(pfx, map, op) || why_left_alone(pfx, map, op, -2, 0))) wrong = "in two lists";
		else if (known && in.len != len + listed[l].imm) wrong = "wrong length";
		else if (known && listed[l].feat && (sa_decode(b, 15, &r, listed[l].feat, &in) || !sa_decode(b, 15, &r, ~(unsigned)listed[l].feat, &in))) wrong = "tied to another feature";
		else if (known && !listed[l].feat && sa_decode(b, 15, &r, 0, &in)) wrong = "tied to a feature";
		if (wrong) {
			printf("FAILED: prefix %d map %d opcode %02x: %s\n", pfx, map, op, wrong);
			exit(1);
		}
		n += (unsigned)known;
	}
	printf("documented encodings: the decoder knows all %u and no others\n", n);
}

/* What this processor makes of every opcode. Only a contradiction to the documented encodings is a failure: what a newer
 * processor adds is named, for somebody to look up and put into encodings.h (and insns.def) */
static void sweep(void)
{
	int need = 0, ours = 0, left = 0, hidden = 0, unknown = 0;
	char quiet[4096] = "";
	/* [rax] with every opcode. 0F AE and 0F C7 are eight instructions each, by modrm's reg field, two of them with REX.W */
	for (int map = 1; map <= 3; map++) for (int pfx = 0; pfx < 4; pfx++) for (int op = 0; op < 256; op++) {
		int group = map == 1 && (op == 0xae || op == 0xc7);
		if (dangerous(map, op)) continue;
		for (int ext = 0; ext < (group ? 16 : 1); ext++) {
			int s[2], t[2], reg = ext & 7, w = ext >> 3;
			writable(1);
			uint8_t *p = opcode_at(code, pfx, map, op, w);
			*p++ = (uint8_t)(reg << 3 | (group ? 7 : 0));   /* [rdi] for the groups: eax selects what xsave writes */
			if (map == 3 || (map == 1 && ((op >= 0x70 && op <= 0x73) || op == 0xc2 || op == 0xc4 || op == 0xc5 || op == 0xc6 || op == 0xa4 || op == 0xac || op == 0xba))) *p++ = 0;
			uint64_t back = (uint64_t)(uintptr_t)run_back;
			const uint8_t j[6] = {0xff, 0x25};
			memcpy(p, j, 6), memcpy(p + 6, &back, 8);
			writable(0);
			for (int k = 0; k < 2; k++) {
				memset(&in_st, 0, sizeof in_st);
				for (int i = 0; i < 16; i++) in_st.gpr[i] = (uint64_t)data + PG + 512 + (k ? 8 : 0);
				if (group) in_st.gpr[0] = 7, in_st.gpr[2] = 0;
				memset(data + PG, 0, 2048);
				in_st.mxcsr = 0x1f80, in_st.rflags = 0x202, entry = (uint64_t)code, emulate = 0, sig = trap = 0;
				go();
				s[k] = sig, t[k] = trap;
				if (group) __asm__ volatile("fninit");
			}
			struct sa_insn in;
			struct sa_regs r = {0};
			int l = find_listed(pfx, map, op), known = !sa_decode(code, 15, &r, features, &in), needs = !s[0] && s[1] == SIGSEGV && t[1] == 13;
			const char *wrong = 0;
			need += needs;
			if (l >= 0) {
				if (known && s[0]) wrong = "cpuid lists it, the processor does not run it";
				else if (known && !needs && listed[l].feat < SA_AES) wrong = "documented as aligned, the processor needs no alignment";
				else if (known && !needs) printf("prefix %d map %d opcode %02x: this processor needs no alignment\n", pfx, map, op);
				else if (needs && known) ours++;
				else if (needs) {
					size_t n = strlen(quiet);
					snprintf(quiet + n, sizeof quiet - n, " %d/%d/%02x", pfx, map, op), hidden++;
				}
			} else if (needs && is_any_address(pfx, map, op)) wrong = "documented as good for any address, the processor needs alignment";
			else if (needs && why_left_alone(pfx, map, op, reg, w)) left++;
			else if (needs) {
				printf("NEW: prefix %d map %d opcode %02x /%d%s: this processor needs alignment for it and tests/encodings.h does not name it. "
				    "Not a failure of this change: look the instruction up and add it there, and to insns.def if it takes 16 bytes\n", pfx, map, op, reg, w ? " REX.W" : "");
				unknown++;
			}
			if (wrong) {
				printf("FAILED: prefix %d map %d opcode %02x: %s\n", pfx, map, op, wrong);
				exit(1);
			}
		}
	}
	if (hidden) printf("%d the processor has although cpuid does not list them, so the handler leaves them alone (prefix/map/opcode):%s\n", hidden, quiet);
	printf("all opcodes: %d need alignment: %d ours, %d ours but not listed by cpuid, %d left alone on purpose, %d not documented\n", need, ours, hidden, left, unknown);
}

/* cpuid does not list this one: does the processor run it all the same? */
static int runs_anyway(const struct op *o)
{
	if (!LOW) return 0;     /* in macOS the kernel's handler asks cpuid */
	memset(&in_st, 0, sizeof in_st);
	in_st.mxcsr = 0x1f80, in_st.rflags = 0x202;
	encode(o, 0, (uint64_t)data + PG, 0);
	entry = (uint64_t)code, emulate = 0, sig = 0;
	go();
	return !sig;
}

int main(int c, char **v)
{
	unsigned long rounds = c > 1 ? strtoul(v[1], 0, 0) : 20000;
	seed = c > 2 ? strtoull(v[2], 0, 0) : 0x9e3779b97f4a7c15ull;
#ifdef __APPLE__
	code = mmap(0, 4 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
#else
	code = mmap(0, 4 * PG, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
#endif
	data = code + PG;       /* in reach of rip-relative operands */
	if (code == MAP_FAILED) return 2;
	stack_t ss = {.ss_sp = malloc(1 << 17), .ss_size = 1 << 17};
	sigaltstack(&ss, 0);
	struct sigaction a = {.sa_sigaction = handler, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER};
	sigaction(SIGSEGV, &a, 0), sigaction(SIGBUS, &a, 0), sigaction(SIGILL, &a, 0), sigaction(SIGFPE, &a, 0), sigaction(SIGTRAP, &a, 0);
	features = sa_cpu_features() & ~(c > 3 ? (unsigned)strtoul(v[3], 0, 0) : 0);
	documented();
	setting(1);
	unsigned skipped = 0, quiet = 0;
	for (unsigned i = 0; i < NOPS; i++) {
		unsigned listed_by_cpuid = features;
		if (ops[i].feat && !(ops[i].feat & features)) {
			if (!runs_anyway(&ops[i])) { skipped++; continue; }
			quiet++, features |= ops[i].feat;       /* a chance to check the stub: carried out here, not by the kernel */
		}
		for (unsigned long k = 0; k < rounds; k++) one(&ops[i], k % 8 == 7);
		features = listed_by_cpuid;
	}
	printf("%u instructions (%u this processor lacks, %u it has but cpuid does not list), %lu carried out like the processor does, %lu declined with unmasked exceptions, %lu misaligned ones the processor did itself\n", (unsigned)NOPS, skipped, quiet, n_done, n_declined, n_itself);
	setting(0);     /* the faults themselves */
	sweep();
	setting(1);
	return 0;
}
