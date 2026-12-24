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
 * An operand on the thread's stack is a case of its own: a compiler lays out its frames for aligned accesses, so there it
 * mostly means that the whole stack is 8 bytes off, a bug in code m27aot made (or in what it calls). Such an access is
 * counted and logged separately, with the image and offset, and can be left to crash.
 *
 * boot-arg anssealign, or `sysctl kern.anssealign` as root: 1 (default) carries out all, 2 all but those on the stack (for
 * test runs, which should see such bugs as crashes), 0 none. kern.anssealign_count and kern.anssealign_stack count. */
#ifdef SA_HOST
#include "tests/fakekernel.h"
#else
#include <mach/mach_types.h>
#include <mach/boolean.h>
#include <mach/mach_vm.h>
#include <mach/task.h>
#include <mach/thread_status.h>
#include <mach/task_info.h>
#include <mach/vm_region.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <i386/trap.h>
#include <pexpert/pexpert.h>
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
extern vm_map_t get_task_map(task_t);
extern task_t current_task(void);
#endif
#include "ssealign.h"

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
enum { SAVED_STATE64 = THREAD_STATE_NONE + 2 /* 15 */, USER64_CS_ = 0x2b, RFLAGS_TF = 1 << 8 };

enum { OFF, ALL, NOT_STACK };
static int enabled = -1;        /* one of these; -1: the boot-arg has not been read yet */
static unsigned features;
static SInt64 done, stack;

int sa_copyin(uint64_t from, void *to, unsigned n) { return copyin((user_addr_t)from, to, n); }
int sa_copyout(const void *from, uint64_t to, unsigned n) { return copyout(from, (user_addr_t)to, n); }

/* 32 lines at once, then one per minute: a program can't fill the log */
struct limit { uint64_t next; unsigned lines, quiet; };
static int may_log(struct limit *l)
{
	uint64_t now, was = l->next, wait;
	clock_get_uptime(&now);
	nanoseconds_to_absolutetime(60 * 1000000000ull, &wait);
	if (l->lines >= 32 && (now < was || !OSCompareAndSwap64(was, now + wait, (volatile UInt64 *)&l->next))) {
		l->quiet++;
		return 0;
	}
	l->lines++;
	return 1;
}

/* a program chooses its name: only printable characters reach the log, as in image.c */
static void name_of_self(char *name, int size)
{
	proc_selfname(name, size);
	for (; *name; name++) if (*name < ' ' || *name > 126) *name = '?';
}

/* names each process once (two that share a slot take turns) */
static void note(uint64_t rip)
{
	static int pids[64];
	static struct limit l;
	char name[33] = "";
	int pid = proc_selfpid();
	if (pids[pid & 63] == pid || !may_log(&l)) return;
	pids[pid & 63] = pid;
	name_of_self(name, sizeof name);
	printf("AnathemaSSE: %s[%d] uses misaligned SSE operands (first seen at 0x%llx), carried out (%lld so far, %u by processes not named yet)\n",
	    name, pid, rip, (long long)done, l.quiet);
}

/* names each place once per process */
static void note_stack(const struct sa_regs *r, const struct sa_insn *in, int left)
{
	static uint64_t places[64];
	static struct limit l;
	char name[33] = "";
	int pid = proc_selfpid();
	uint64_t place = r->rip ^ (uint64_t)pid << 47;
	unsigned slot = (unsigned)((r->rip >> 2 ^ (unsigned)pid) & 63);
	struct task_dyld_info d = {0};
	mach_msg_type_number_t n = TASK_DYLD_INFO_COUNT;
	struct sa_image i;
	if (places[slot] == place || !may_log(&l)) return;
	places[slot] = place;
	if (task_info(current_task(), TASK_DYLD_INFO, (task_info_t)&d, &n) || sa_image_of(d.all_image_info_addr, r->rip, &i)) {
		strlcpy(i.name, "(no image)", sizeof i.name);
		i.offset = r->rip;
	}
	name_of_self(name, sizeof name);
	printf("AnathemaSSE: stack off by 8, likely a translator bug: %s[%d] at %s+0x%llx, operand %s, rsp ends in %x, rbp in %x, %s\n", name, pid, i.name,
	    i.offset, in->base == SA_RSP ? "rsp-based" : in->base == SA_RBP ? "rbp-based" : "on the stack through a pointer",
	    (unsigned)r->gpr[SA_RSP] & 15, (unsigned)r->gpr[SA_RBP] & 15, left ? "left to crash" : "carried out");
}

/* in the memory region the stack pointer is in? rbp alone says nothing: code without frame pointers keeps data in it */
static int on_stack(const struct sa_regs *r, const struct sa_insn *in)
{
	uint64_t rsp = r->gpr[SA_RSP];
	mach_vm_address_t at = rsp;
	mach_vm_size_t size = 0;
	vm_region_basic_info_data_64_t info;
	mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t name = MACH_PORT_NULL;
	if (in->base == SA_RSP) return 1;
	if (in->ea - rsp + (64ull << 20) >= 128ull << 20) return 0;     /* no stack is larger: saves the lookup */
	if (mach_vm_region(get_task_map(current_task()), &at, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &name)) return 0;
	return at <= rsp && in->ea >= at && in->ea - at < size;
}

int sa_wanted(const struct sa_regs *r, const struct sa_insn *in)
{
	int left = enabled == NOT_STACK;
	if (!on_stack(r, in)) return 1;
	OSIncrementAtomic64(&stack);
	note_stack(r, in, left);
	return !left;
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
		enabled = v == OFF || v == NOT_STACK ? v : ALL;
		if (!enabled) return 0;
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
#ifdef SA_HOST
int anathema_sse_entry(struct saved_state *s) { return anathema_sse_trap(s); }
#else
__asm__(".text\n.private_extern _anathema_sse_entry\n.globl _anathema_sse_entry\n.p2align 4\n_anathema_sse_entry:\n"
	"pushq %rbp\n movq %rsp, %rbp\n call _anathema_sse_trap\n popq %rbp\n ret\n");
#endif

/* what the loader looks for in the kernel collection */
__attribute__((used)) const struct { char magic[16]; int (*handler)(struct saved_state *); } anathema_sse_hook = {
	"AnathemaSSETrap", anathema_sse_entry
};

static int count_sysctl SYSCTL_HANDLER_ARGS
{
	SInt64 v = arg2 ? stack : done;
	return SYSCTL_OUT(req, &v, sizeof v);
}
SYSCTL_INT(_kern, OID_AUTO, anssealign, CTLFLAG_RW | CTLFLAG_LOCKED, &enabled, 0, "misaligned SSE accesses of programs: 1 carry out, 2 all but those on the stack, 0 none");
SYSCTL_PROC(_kern, OID_AUTO, anssealign_count, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, count_sysctl, "Q", "carried out so far");
SYSCTL_PROC(_kern, OID_AUTO, anssealign_stack, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 1, count_sysctl, "Q", "on the stack so far, carried out or not");

extern void user_trap(struct saved_state *);
void anathema_sse_start(void)
{
	int v = ALL;
	PE_parse_boot_argn("anssealign", &v, sizeof v);
	features = sa_cpu_features();
	__asm__ volatile("" ::: "memory");
	enabled = v == OFF || v == NOT_STACK ? v : ALL;
	sysctl_register_oid(&sysctl__kern_anssealign);
	sysctl_register_oid(&sysctl__kern_anssealign_count);
	sysctl_register_oid(&sysctl__kern_anssealign_stack);
#ifndef SA_HOST
	/* the loader's half (crates/anathema-xboot/src/ssealign.rs) is a jump at the start of user_trap: without it nobody calls us */
	if (*(const volatile uint8_t *)user_trap != 0xe9) {
		printf("AnathemaSSE: not in use, the loader is older than this kext collection: programs with misaligned SSE accesses (Maps) will crash; install the loader that belongs to it\n");
		return;
	}
#endif
	printf("AnathemaSSE: misaligned SSE accesses of programs are %s\n", !enabled ? "refused (anssealign=0)" : enabled == ALL ? "carried out" : "carried out, except on the stack (anssealign=2)");
}
