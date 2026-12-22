/* Misaligned SSE accesses of user programs, carried out instead of refused.
 *
 * Legacy SSE instructions with a 128-bit memory operand (movaps, movdqa, addpd (mem), ...) raise a general-protection
 * fault when its address is not a multiple of 16. In macOS 27 Apple's x86_64 frameworks run under Rosetta only, which
 * doesn't check that, and some of their code does such accesses (VectorKit: every map). On a real processor the kernel
 * turns the fault into EXC_BAD_ACCESS and the program dies.
 *
 * The loader puts a jump at the start of the kernel's user_trap(): for a general-protection fault, and only for that, it
 * calls anathema_sse_trap() first (crates/anathema-xboot/src/ssealign.rs). If the instruction is one of those in insns.def or
 * a plain move and its operand is misaligned, the access is made with copyin/copyout, so with exactly the rights the
 * program itself has, and the program goes on behind it. For anything else user_trap() runs as if nothing had been there.
 *
 * boot-arg anssealign=0 turns it off, so does `sysctl kern.anssealign=0` (root). kern.anssealign_count counts. */
#include <mach/mach_types.h>
#include <mach/boolean.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <i386/trap.h>
#include <pexpert/pexpert.h>
#include "ssealign.h"

extern boolean_t ml_set_interrupts_enabled(boolean_t enable);

/* x86_saved_state_t with its 64-bit half, from XNU's osfmk/mach/i386/thread_status.h (not in the SDK) */
struct saved_state {
	uint32_t flavor, pad[3];
	uint64_t rdi, rsi, rdx, r10, r8, r9, cr2, r15, r14, r13, r12, r11, rbp, rbx, rcx, rax;
	uint32_t gs, fs, ds, es;
	uint16_t trapno, cpu;
	uint32_t pad2;
	uint64_t trapfn, err, rip, cs, rflags, rsp, ss;
};
_Static_assert(__builtin_offsetof(struct saved_state, trapno) == 0xa0, "the loader's jump reads it there");
enum { SAVED_STATE64 = 2, USER64_CS_ = 0x2b, RFLAGS_TF = 1 << 8 };

static int enabled = -1;        /* -1: the boot-arg has not been read yet */
static unsigned features;
static SInt64 done;

int sa_copyin(uint64_t from, void *to, unsigned n) { return copyin((user_addr_t)from, to, n); }
int sa_copyout(const void *from, uint64_t to, unsigned n) { return copyout(from, (user_addr_t)to, n); }

/* names each process once (two that share a slot of pids[] take turns), at most one line per second, after 32 lines one per
 * minute: a program can't fill the log with it */
static void note(uint64_t rip)
{
	static int pids[64];
	static uint64_t next;
	static unsigned quiet, lines;
	char name[33] = "";
	int pid = proc_selfpid();
	uint64_t now, was = next, wait;
	if (pids[pid & 63] == pid) return;
	clock_get_uptime(&now);
	nanoseconds_to_absolutetime((lines < 32 ? 1 : 60) * 1000000000ull, &wait);
	if (now < was || !OSCompareAndSwap64(was, now + wait, (volatile UInt64 *)&next)) {
		quiet++;
		return;
	}
	pids[pid & 63] = pid;
	lines++;
	proc_selfname(name, sizeof name);
	printf("AnathemaSSE: %s[%d] uses misaligned SSE operands (first seen at 0x%llx), carried out (%lld so far, %u by processes not named yet)\n",
	    name, pid, rip, (long long)done, quiet);
}

/* 1: the instruction is done, back to the program. 0: on to user_trap(). Called on the thread's kernel stack, interrupts
 * still off, the program's SSE registers live or, after a thread switch, brought back by the first instruction to use one */
__attribute__((used, noinline)) int anathema_sse_trap(struct saved_state *s)
{
	struct sa_regs r;
	uint64_t rip;
	int ok;

	/* the fault for alignment has error code 0 */
	if (s->flavor != SAVED_STATE64 || s->trapno != T_GENERAL_PROTECTION || s->cs != USER64_CS_ || s->err) return 0;
	if (enabled <= 0) {
		int v = 1;
		if (!enabled) return 0;
		PE_parse_boot_argn("anssealign", &v, sizeof v);
		features = sa_cpu_features();
		__asm__ volatile("" ::: "memory");      /* features before enabled */
		enabled = v != 0;
		if (!v) return 0;
	}
	r = (struct sa_regs){{s->rax, s->rcx, s->rdx, s->rbx, s->rsp, s->rbp, s->rsi, s->rdi, s->r8, s->r9, s->r10, s->r11, s->r12, s->r13, s->r14, s->r15}, s->rip, s->rflags};
	rip = s->rip;

	ml_set_interrupts_enabled(TRUE);        /* user_trap() does the same: the copies may have to page in */
	ok = sa_step(&r, features);
	if (ok && s->rip == rip) {              /* a debugger can set the state of a thread that waits for a page */
		s->rip = r.rip;
		s->rflags = r.rflags;
	}
	if (ok) {
		OSIncrementAtomic64(&done);
		note(rip);
		if (!(r.rflags & RFLAGS_TF)) return 1;
		s->trapno = T_DEBUG;            /* single step: the trap that would have followed the instruction */
	}
	ml_set_interrupts_enabled(FALSE);
	return 0;
}

/* what the loader calls: starts with the four bytes it checks, whatever the compiler makes of the function above */
extern int anathema_sse_entry(struct saved_state *);
__asm__(".text\n.private_extern _anathema_sse_entry\n.globl _anathema_sse_entry\n.p2align 4\n_anathema_sse_entry:\n"
	"pushq %rbp\n movq %rsp, %rbp\n call _anathema_sse_trap\n popq %rbp\n ret\n");

/* what the loader looks for in the kernel collection */
__attribute__((used)) const struct { char magic[16]; int (*handler)(struct saved_state *); } anathema_sse_hook = {
	"AnathemaSSETrap", anathema_sse_entry
};

static int count_sysctl SYSCTL_HANDLER_ARGS
{
	SInt64 v = done;
	return SYSCTL_OUT(req, &v, sizeof v);
}
SYSCTL_INT(_kern, OID_AUTO, anssealign, CTLFLAG_RW | CTLFLAG_LOCKED, &enabled, 0, "carry out misaligned SSE accesses of programs");
SYSCTL_PROC(_kern, OID_AUTO, anssealign_count, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, count_sysctl, "Q", "how many so far");

void anathema_sse_start(void)
{
	int v = 1;
	PE_parse_boot_argn("anssealign", &v, sizeof v);
	features = sa_cpu_features();
	__asm__ volatile("" ::: "memory");
	enabled = v != 0;
	sysctl_register_oid(&sysctl__kern_anssealign);
	sysctl_register_oid(&sysctl__kern_anssealign_count);
	printf("AnathemaSSE: misaligned SSE accesses of programs are %s\n", v ? "carried out" : "refused (anssealign=0)");
}
