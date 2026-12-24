/* Decodes one instruction for sa_step(). The bytes come from user memory and may be anything: they are read from a
 * private copy, never past n, and every value taken from them indexes a table of its full range. */
#include "ssealign.h"

enum { NP, P66, PF3, PF2 };
#define FP SA_FP
#define IMM SA_IMM
#define FL SA_FL

/* N: number in this table. S and I: number among the plain and the immediate stubs, in the order run.S lays them out
 * (the _E enumerators take the step back for an instruction of the other table) */
enum {
#define OP(p, m, op, feat, f) N_##p##_##m##_##op,
#include "insns.def"
	N_OPS
};
enum {
#define OP(p, m, op, feat, f) S_##p##_##m##_##op, S_E_##p##_##m##_##op = S_##p##_##m##_##op - !!((f) & IMM),
#include "insns.def"
};
enum {
#define OP(p, m, op, feat, f) I_##p##_##m##_##op, I_E_##p##_##m##_##op = I_##p##_##m##_##op - !((f) & IMM),
#include "insns.def"
};
static const struct { uint16_t feat; uint8_t flags, stub; } ops[N_OPS] = {
#define OP(p, m, op, feat, f) [N_##p##_##m##_##op] = {SA_##feat, f, (f) & IMM ? I_##p##_##m##_##op : S_##p##_##m##_##op},
#include "insns.def"
};
/* [map - 1][prefix][opcode] -> number + 1, 0: not ours */
static const uint8_t index_of[3][4][256] = {
#define OP(p, m, op, feat, f) [m - 1][p][op] = N_##p##_##m##_##op + 1,
#include "insns.def"
};
_Static_assert(N_OPS < 256, "index_of holds bytes");

static const void *stub_of(unsigned n, uint8_t imm)
{
	return ops[n].flags & SA_IMM ? sa_imm_stubs + 8 * (256 * (unsigned)ops[n].stub + imm) : sa_stubs + 8 * (unsigned)ops[n].stub;
}

int sa_decode(const uint8_t *code, unsigned n, const struct sa_regs *r, unsigned features, struct sa_insn *out)
{
	unsigned i = 0, p66 = 0, rep = 0, a32 = 0, rex = 0, map = 1, imm = 0, num = 0;
	if (n > 15) n = 15;     /* the processor's limit */
	for (; i < n; i++) {
		uint8_t b = code[i];
		if (b == 0x66) p66 = 1;
		else if (b == 0xf2 || b == 0xf3) {
			if (rep && rep != b) return -1;
			rep = b;
		} else if (b == 0x67) a32 = 1;
		else if (b != 0x2e && b != 0x36 && b != 0x3e && b != 0x26) break; /* cs ss ds es: no effect in 64-bit code */
	}
	/* fs and gs (their bases would be needed), lock, and both kinds of mandatory prefix at once end up as "not ours" */
	if (rep && p66) return -1;
	if (i < n && (code[i] & 0xf0) == 0x40) rex = code[i++];
	if (n - i < 3 || code[i] != 0x0f) return -1;
	i++;
	if (code[i] == 0x38 || code[i] == 0x3a) map = code[i++] == 0x38 ? 2 : 3;
	if (n - i < 2) return -1;
	uint8_t op = code[i++], modrm = code[i++];
	unsigned pfx = rep == 0xf3 ? PF3 : rep == 0xf2 ? PF2 : p66 ? P66 : NP;
	unsigned mod = modrm >> 6, rm = modrm & 7;
	if (mod == 3) return -1;        /* no memory operand */

	int kind = -1;
	uint8_t flags = 0;
	if (map == 1 && pfx <= P66) {
		if (op == 0x28 || (op == 0x6f && pfx == P66)) kind = SA_LOAD;                   /* movaps/pd, movdqa */
		else if (op == 0x29 || op == 0x2b || ((op == 0x7f || op == 0xe7) && pfx == P66)) kind = SA_STORE; /* movaps/pd, movntps/pd, movdqa, movntdq */
	} else if (map == 2 && op == 0x2a && pfx == P66 && (features & SA_SSE41)) kind = SA_LOAD; /* movntdqa */
	if (kind < 0) {
		num = index_of[map - 1][pfx][op];
		/* the feature check: the code may have changed since the fault, and a stub must never fault in the kernel */
		if (!num || !(ops[num - 1].feat & features)) return -1;
		kind = SA_OP;
		flags = ops[num - 1].flags;
	}

	uint64_t ea = 0;
	unsigned disp = mod == 1 ? 1 : mod == 2 ? 4 : 0, riprel = 0, reg = SA_NO_BASE;
	if (rm == 4) {
		if (i >= n) return -1;
		uint8_t sib = code[i++];
		unsigned index = ((sib >> 3) & 7) | (rex & 2) << 2, base = sib & 7;
		if (index != 4) ea = r->gpr[index] << (sib >> 6);
		if (base == 5 && mod == 0) disp = 4;
		else reg = base | (rex & 1) << 3, ea += r->gpr[reg];
	} else if (rm == 5 && mod == 0) {
		disp = 4;
		riprel = 1;
	} else reg = rm | (rex & 1) << 3, ea = r->gpr[reg];
	if (n - i < disp + !!(flags & SA_IMM)) return -1;
	if (disp == 1) ea += (uint64_t)(int64_t)(int8_t)code[i];
	else if (disp == 4)
		ea += (uint64_t)(int64_t)(int32_t)(code[i] | (uint32_t)code[i + 1] << 8 | (uint32_t)code[i + 2] << 16 | (uint32_t)code[i + 3] << 24);
	i += disp;
	if (flags & SA_IMM) imm = code[i++];
	if (riprel) ea += r->rip + i;
	if (a32) ea = (uint32_t)ea;

	out->ea = ea;
	out->base = (uint8_t)reg;
	out->len = (uint8_t)i;
	out->kind = (uint8_t)kind;
	out->reg = (uint8_t)(((modrm >> 3) & 7) | (rex & 4) << 1);
	out->flags = flags;
	out->stub = kind == SA_OP ? stub_of(num - 1, (uint8_t)imm) : 0;
	return 0;
}

unsigned sa_cpu_features(void)
{
	uint32_t a = 1, b, c = 0, d, f = 0;
	__asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	if (d & 1u << 26) f |= SA_SSE2;
	if (c & 1u << 0) f |= SA_SSE3;
	if (c & 1u << 1) f |= SA_PCLMUL;
	if (c & 1u << 9) f |= SA_SSSE3;
	if (c & 1u << 19) f |= SA_SSE41;
	if (c & 1u << 20) f |= SA_SSE42;
	if (c & 1u << 25) f |= SA_AES;
	a = 0, c = 0;
	__asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	if (a >= 7) {
		a = 7, c = 0;
		__asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
		if (b & 1u << 29) f |= SA_SHA;
		if (c & 1u << 8) f |= SA_GFNI;
	}
	return f;
}
