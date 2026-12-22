/* Carries out legacy SSE instructions whose memory operand is not 16-byte aligned. See trap.c for why and when.
 * decode.c and step.c know nothing of the kernel, so tests/ runs them on the host against the real processor. */
#pragma once
#include <stdint.h>

enum { SA_LOAD, SA_STORE, SA_OP };
enum { SA_RSP = 4, SA_RBP = 5, SA_NO_BASE = 255 };
enum { SA_FP = 1, SA_IMM = 2, SA_FL = 4 };
enum { SA_SSE2 = 1, SA_SSE3 = 2, SA_SSSE3 = 4, SA_SSE41 = 8, SA_SSE42 = 16, SA_AES = 32, SA_PCLMUL = 64, SA_SHA = 128, SA_GFNI = 256 };

struct sa_insn {
	uint64_t ea;            /* address of the 16-byte operand, not checked in any way */
	const void *stub;       /* SA_OP: the same instruction on registers, `op %xmm2, %xmm1; ret` */
	uint8_t len, kind, reg, flags, base;    /* base: the address register, SA_NO_BASE if there is none */
};

struct sa_regs {                /* a thread's registers; the SSE registers and MXCSR are the live ones */
	uint64_t gpr[16];       /* rax rcx rdx rbx rsp rbp rsi rdi r8..r15 */
	uint64_t rip, rflags;
};

/* 0 and `out` filled in, or -1: not one of ours, cut short after n bytes, or this processor (features) lacks it */
int sa_decode(const uint8_t *code, unsigned n, const struct sa_regs *r, unsigned features, struct sa_insn *out);
unsigned sa_cpu_features(void);

/* What the instruction at r->rip would do if alignment did not matter. 1: done, r has the new rip and rflags.
 * 0: not ours or not possible, nothing changed (a store whose second page fails may have written its first part). */
int sa_step(struct sa_regs *r, unsigned features);

/* step.c needs these. asked before anything is done for a misaligned access: 0 leaves it alone */
int sa_wanted(const struct sa_regs *r, const struct sa_insn *in);
/* copy from and to the thread's memory, 0 on success */
int sa_copyin(uint64_t from, void *to, unsigned n);
int sa_copyout(const void *from, uint64_t to, unsigned n);

struct sa_image { uint64_t offset; char name[48]; };
/* the image `pc` is in, from dyld's list at `infos`. 0, or -1 if that can't be told */
int sa_image_of(uint64_t infos, uint64_t pc, struct sa_image *out);

/* run.S */
void sa_xmm_read(void *to, unsigned reg);               /* movups %xmmN, (to) */
void sa_xmm_write(const void *from, unsigned reg);      /* movups (from), %xmmN */
uint32_t sa_mxcsr_read(void);
void sa_mxcsr_write(uint32_t v);
/* runs a stub on *d and *s with %xmm0 as it is; *mxcsr is loaded before and stored after. returns rflags.
 * every register is as before afterwards */
uint64_t sa_run(const void *stub, void *d, const void *s, uint32_t *mxcsr);
extern const uint8_t sa_stubs[], sa_imm_stubs[];
