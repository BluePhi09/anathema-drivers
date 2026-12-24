/* The legacy (not VEX or EVEX) encodings with a memory operand of 16 bytes or more, from the opcode maps and instruction
 * pages of Intel's SDM vol. 2, its instruction set extensions reference and AMD's APM vol. 3 to 5. Written down a second
 * time, apart from insns.def, so that cpu_test.c finds a slip in either on every processor, whatever that one can do.
 *
 * Looked up and not in the lists:
 * - VEX or EVEX only, which ask for no alignment (but for the vmovaps kind): SM3, SM4, SHA512, AVX-VNNI, CMPccXADD, AMX.
 * - Operands under 16 bytes: scalar and MMX forms, pmovsx/zx, cvtps2pd, cvtdq2pd, SSE4a's movntss and movntsd, movdiri, movbe,
 *   crc32, wrss, and RAO-INT (aadd, aand, aor, axor), which do want their 4 or 8 bytes aligned.
 * - No memory operand in modrm: SSE4a's extrq and insertq, maskmovdqu (any address), encodekey128/256, loadiwkey, hreset. */
enum { NOPFX, X66, XF3, XF2 };

/* 16 bytes, aligned, result in an SSE register, memory or RFLAGS: ours. Each needs the feature; imm: an immediate byte */
static const struct { uint8_t pfx, map; uint16_t feat; uint8_t imm; const char *ops; } listed[] = {
	{NOPFX, 1, 0, 0, "28 29 2b"},                                   /* movaps, movntps */
	{X66, 1, 0, 0, "28 29 2b 6f 7f e7"},                            /* movapd, movntpd, movdqa, movntdq */
	{NOPFX, 1, SA_SSE2, 0, "14 15 51 52 53 54 55 56 57 58 59 5b 5c 5d 5e 5f"},
	{X66, 1, SA_SSE2, 0, "14 15 51 54 55 56 57 58 59 5a 5b 5c 5d 5e 5f 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 74 75 76 "
		"d1 d2 d3 d4 d5 d8 d9 da db dc dd de df e0 e1 e2 e3 e4 e5 e6 e8 e9 ea eb ec ed ee ef f1 f2 f3 f4 f5 f6 f8 f9 fa fb fc fd fe"},
	{XF3, 1, SA_SSE2, 0, "5b"}, {XF2, 1, SA_SSE2, 0, "e6"},         /* cvttps2dq, cvtpd2dq */
	{NOPFX, 1, SA_SSE2, 1, "c2 c6"}, {X66, 1, SA_SSE2, 1, "70 c2 c6"}, {XF3, 1, SA_SSE2, 1, "70"}, {XF2, 1, SA_SSE2, 1, "70"},
	{X66, 1, SA_SSE3, 0, "7c 7d d0"}, {XF2, 1, SA_SSE3, 0, "7c 7d d0"}, {XF3, 1, SA_SSE3, 0, "12 16"},
	{X66, 2, SA_SSSE3, 0, "00 01 02 03 04 05 06 07 08 09 0a 0b 1c 1d 1e"}, {X66, 3, SA_SSSE3, 1, "0f"},
	{X66, 2, SA_SSE41, 0, "10 14 15 17 28 29 2a 2b 38 39 3a 3b 3c 3d 3e 3f 40 41"},
	{X66, 3, SA_SSE41, 1, "08 09 0c 0d 0e 40 41 42"},
	{X66, 2, SA_SSE42, 0, "37"},
	{X66, 2, SA_AES, 0, "db dc dd de df"}, {X66, 3, SA_AES, 1, "df"},
	{X66, 3, SA_PCLMUL, 1, "44"},
	{NOPFX, 2, SA_SHA, 0, "c8 c9 ca cb cc cd"}, {NOPFX, 3, SA_SHA, 1, "cc"},
	{X66, 2, SA_GFNI, 0, "cf"}, {X66, 3, SA_GFNI, 1, "ce cf"},      /* gf2p8mulb, gf2p8affineqb, gf2p8affineinvqb */
};

/* aligned too, and deliberately left to the fault. pfx: -1 for any. reg: the opcode extension in modrm, -1 for all; w: with REX.W only */
static const struct { int8_t pfx; uint8_t map, op; int8_t reg; uint8_t w; const char *why; } left_alone[] = {
	{X66, 1, 0x2c, -1, 0, "cvttpd2pi: the result is in an MMX register"}, {X66, 1, 0x2d, -1, 0, "cvtpd2pi: the same"},
	{NOPFX, 1, 0xae, 0, 0, "fxsave: 512 bytes"}, {NOPFX, 1, 0xae, 1, 0, "fxrstor: 512 bytes"},
	{NOPFX, 1, 0xae, 4, 0, "xsave: aligned to 64"}, {NOPFX, 1, 0xae, 5, 0, "xrstor: aligned to 64"}, {NOPFX, 1, 0xae, 6, 0, "xsaveopt: aligned to 64"},
	{-1, 1, 0xc7, 1, 1, "cmpxchg16b: atomic, two copies would not be"}, {NOPFX, 1, 0xc7, 4, 0, "xsavec: aligned to 64"},
	{NOPFX, 1, 0xc7, 3, 0, "xrstors: for kernels"}, {NOPFX, 1, 0xc7, 5, 0, "xsaves: for kernels"},
	{X66, 2, 0xf8, -1, 0, "movdir64b: its destination, aligned to 64 and written at once"},
	{XF2, 2, 0xf8, -1, 0, "enqcmd: its destination, a device's register"}, {XF3, 2, 0xf8, -1, 0, "enqcmds: the same"},
};

/* 16 bytes and more at any address */
static const struct { uint8_t pfx, map; const char *ops; } any_address[] = {
	{NOPFX, 1, "10 11"}, {X66, 1, "10 11"}, {XF3, 1, "6f 7f"}, {XF2, 1, "f0"},      /* movups, movupd, movdqu, lddqu */
	{NOPFX, 1, "1a 1b"}, {X66, 1, "1a 1b"},                         /* MPX: bndldx, bndstx, bndmov */
	{X66, 3, "60 61 62 63"},                                        /* pcmpestrm, pcmpestri, pcmpistrm, pcmpistri */
	{XF3, 2, "d8 dc dd de df"},                                     /* Key Locker: its handle of 48 or 64 bytes is loaded unaligned */
	{X66, 2, "80 81 82"},                                           /* invept, invvpid, invpcid: for kernels */
};

static int has(const char *ops, int op)
{
	for (; *ops; ops += 2 + (ops[2] == ' ')) {
		char two[3] = {ops[0], ops[1], 0};
		if (strtol(two, 0, 16) == op) return 1;
	}
	return 0;
}
static int find_listed(int pfx, int map, int op)
{
	for (unsigned i = 0; i < sizeof listed / sizeof *listed; i++) if (listed[i].pfx == pfx && listed[i].map == map && has(listed[i].ops, op)) return (int)i;
	return -1;
}
static int is_any_address(int pfx, int map, int op)
{
	for (unsigned i = 0; i < sizeof any_address / sizeof *any_address; i++) if (any_address[i].pfx == pfx && any_address[i].map == map && has(any_address[i].ops, op)) return 1;
	return 0;
}
/* reg -2: whatever modrm says */
static const char *why_left_alone(int pfx, int map, int op, int reg, int w)
{
	for (unsigned i = 0; i < sizeof left_alone / sizeof *left_alone; i++)
		if ((left_alone[i].pfx < 0 || left_alone[i].pfx == pfx) && left_alone[i].map == map && left_alone[i].op == op && (reg == -2 || ((left_alone[i].reg < 0 || left_alone[i].reg == reg) && left_alone[i].w <= w)))
			return left_alone[i].why;
	return 0;
}
