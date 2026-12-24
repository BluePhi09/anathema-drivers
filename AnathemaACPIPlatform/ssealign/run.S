/* The SSE part, in assembly: the kernel is built without SSE, and the registers here are the user thread's own. A thread
 * that is preempted in the middle keeps them (the kernel saves and reloads them with the thread, also for a trap taken
 * in kernel mode). Built for the kernel (Mach-O) and for the tests (ELF). */
#ifdef __APPLE__
#define SYM(x) _##x
#define END(x)
	.text
#else
#define SYM(x) x
#define END(x) .size x, .-x
	.section .note.GNU-stack,"",@progbits
	.text
#endif
#ifdef __APPLE__
#define FUNC(x) .private_extern SYM(x); .globl SYM(x); .p2align 4; SYM(x):
#else
#define FUNC(x) .globl SYM(x); .type SYM(x), @function; .p2align 4; SYM(x):
#endif

FUNC(sa_xmm_read)
	andl $15, %esi
	leaq 1f(%rip), %rax
	leaq (%rax,%rsi,8), %rax
	jmp *%rax
	.p2align 3
1:
	.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	movups %xmm\n, (%rdi)
	ret
	.p2align 3
	.endr
END(sa_xmm_read)

FUNC(sa_xmm_write)
	andl $15, %esi
	leaq 1f(%rip), %rax
	leaq (%rax,%rsi,8), %rax
	jmp *%rax
	.p2align 3
1:
	.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	movups (%rdi), %xmm\n
	ret
	.p2align 3
	.endr
END(sa_xmm_write)

FUNC(sa_mxcsr_read)
	pushq %rax
	stmxcsr (%rsp)
	popq %rax
	movl %eax, %eax
	ret
END(sa_mxcsr_read)

FUNC(sa_mxcsr_write)
	pushq %rdi
	ldmxcsr (%rsp)
	popq %rdi
	ret
END(sa_mxcsr_write)

FUNC(sa_run)
	pushq %rbp
	movq %rsp, %rbp
	subq $48, %rsp
	movups %xmm1, (%rsp)
	movups %xmm2, 16(%rsp)
	stmxcsr 32(%rsp)
	ldmxcsr (%rcx)
	movups (%rsi), %xmm1
	movups (%rdx), %xmm2
	call *%rdi
	pushfq
	popq %rax
	stmxcsr (%rcx)
	movups %xmm1, (%rsi)
	ldmxcsr 32(%rsp)
	movups 16(%rsp), %xmm2
	movups (%rsp), %xmm1
	leave
	ret
END(sa_run)

/* stubs of 8 bytes: the instruction with register operands (reg xmm1, rm xmm2 = modrm ca), ret, filled up with int3.
 * an instruction with an immediate has 256 of them, one per value. the order is that of insns.def, as in decode.c */
#define PFX_NP
#define PFX_P66 .byte 0x66;
#define PFX_PF2 .byte 0xf2;
#define PFX_PF3 .byte 0xf3;
#define MAP_1 .byte 0x0f;
#define MAP_2 .byte 0x0f, 0x38;
#define MAP_3 .byte 0x0f, 0x3a;
#define FP 1
#define IMM 2
#define FL 4

FUNC(sa_stubs)
#define OP(p, m, op, feat, f) .if ((f) & IMM) == 0; PFX_##p MAP_##m .byte op, 0xca, 0xc3; .p2align 3, 0xcc; .endif;
#include "insns.def"
END(sa_stubs)

FUNC(sa_imm_stubs)
#define OP(p, m, op, feat, f) .if (f) & IMM; .set i, 0; .rept 256; PFX_##p MAP_##m .byte op, 0xca, i, 0xc3; .p2align 3, 0xcc; .set i, i + 1; .endr; .endif;
#include "insns.def"
END(sa_imm_stubs)
