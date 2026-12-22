/* The decoder and sa_step() on arbitrary bytes, registers and failing copies, for ASan and UBSan. libFuzzer entry point;
 * with -DSTANDALONE a loop over random inputs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ssealign.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "check failed: %s\n", #x); abort(); } } while (0)
static const uint8_t *src;
static size_t left;
static uint64_t rip;
static unsigned copies, outs, list;
static int get(void) { if (!left) return 0; left--; return *src++; }

int sa_copyin(uint64_t from, void *to, unsigned n)
{
	if (list) {
		CHECK(n && n <= 384);
		if (!left) return 14;
		for (unsigned i = 0; i < n; i++) ((uint8_t *)to)[i] = (uint8_t)get();
		return 0;
	}
	CHECK(n && n <= 16);
	int avail = copies++ && from != rip ? 16 : get() & 31;  /* the code may end anywhere, or at a page's end */
	if ((unsigned)avail < n) return 14;
	for (unsigned i = 0; i < n; i++) ((uint8_t *)to)[i] = (uint8_t)get();
	return 0;
}
int sa_copyout(const void *from, uint64_t to, unsigned n)
{
	volatile uint8_t x = 0;
	CHECK(n == 16 && (to & 15));
	for (unsigned i = 0; i < n; i++) x ^= ((const uint8_t *)from)[i];
	outs++;
	return get() & 1;
}

static int wanted;
int sa_wanted(const struct sa_regs *r, const struct sa_insn *in) { (void)r; CHECK(in->ea & 15 && (in->base < 16 || in->base == SA_NO_BASE)); return wanted; }

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t size)
{
	struct sa_regs r;
	struct sa_insn in;
	if (size < sizeof r + 1) return 0;
	memcpy(&r, d, sizeof r);
	d += sizeof r, size -= sizeof r;
	unsigned features = (unsigned)*d * 0x101u & 0x1ff, n = size - 1 > 20 ? 20 : (unsigned)size - 1;
	uint8_t *exact = malloc(n ? n : 1);     /* a read past n is a read past the allocation */
	memcpy(exact, d + 1, n);
	if (!sa_decode(exact, n, &r, features, &in)) {
		CHECK(in.len >= 3 && in.len <= n && in.len <= 15 && in.reg < 16 && in.kind <= SA_OP);
		CHECK((in.kind == SA_OP) == !!in.stub);
		if (in.kind == SA_OP) {         /* the stub is the instruction itself: same prefix, map, opcode and immediate */
			const uint8_t *s = in.stub;
			unsigned i = 0, j = 0, p66 = 0, rep = 0;
			for (; exact[i] != 0x0f && (exact[i] & 0xf0) != 0x40; i++) p66 |= exact[i] == 0x66, rep |= exact[i] >= 0xf2 ? exact[i] : 0;
			if ((exact[i] & 0xf0) == 0x40) i++;
			if (p66 || rep) CHECK(s[j++] == (p66 ? 0x66 : rep));
			CHECK(exact[i] == 0x0f && s[j] == 0x0f);
			i++, j++;
			if (exact[i] == 0x38 || exact[i] == 0x3a) CHECK(exact[i++] == s[j++]);
			CHECK(exact[i] == s[j] && s[j + 1] == 0xca);
			if (in.flags & SA_IMM) CHECK(s[j + 2] == exact[in.len - 1] && s[j + 3] == 0xc3);
			else CHECK(s[j + 2] == 0xc3);
		}
	}
	free(exact);

	/* the whole step, with the features this processor has: a stub it lacks must never run */
	struct sa_regs before = r;
	src = d + 1, left = size - 1, rip = r.rip, copies = outs = 0;
	wanted = *d & 7;
	uint32_t mx = sa_mxcsr_read();
	sa_mxcsr_write((features << 7 & 0x1f80) | (features << 13 & 0x6000) | 0x1000);
	int ok = sa_step(&r, features & sa_cpu_features());
	sa_mxcsr_write(mx);
	CHECK(!memcmp(before.gpr, r.gpr, sizeof r.gpr));
	if (!wanted) CHECK(!ok && !outs);
	if (!ok) CHECK(r.rip == before.rip && r.rflags == before.rflags);
	else CHECK(r.rip - before.rip >= 3 && r.rip - before.rip <= 15 && !((r.rflags ^ before.rflags) & ~0x108d5ull));

	/* dyld's image list, just as free to lie */
	struct sa_image im;
	src = d + 1, left = size - 1, rip = 1, list = 1;
	if (!sa_image_of(r.gpr[0], r.gpr[1], &im)) {
		CHECK(im.name[0] && strnlen(im.name, sizeof im.name) < sizeof im.name && im.offset <= r.gpr[1]);
		for (const char *c = im.name; *c; c++) CHECK(*c > ' ' && *c < 127 && *c != '/');
	}
	list = 0;
	return 0;
}

#ifdef STANDALONE
int main(int c, char **v)
{
	uint64_t s = 88172645463325252ull, hits = 0;
	unsigned long n = c > 1 ? strtoul(v[1], 0, 0) : 1000000;
	static const uint8_t pre[] = {0x66, 0xf2, 0xf3, 0x67, 0x2e, 0x40, 0x41, 0x44, 0x48, 0x4f, 0x0f, 0x0f, 0x0f, 0x0f};
	for (unsigned long k = 0; k < n; k++) {
		uint8_t b[256];
		for (unsigned i = 0; i < sizeof b; i += 8) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; uint64_t x = s * 0x2545f4914f6cdd1dull; memcpy(b + i, &x, 8); }
		uint8_t *p = b + sizeof(struct sa_regs) + 1 + (s & 1);  /* the copy's length byte, or the code directly */
		for (unsigned i = 0; i < 3 && *p % 8 != 7; i++) *p = pre[*p % sizeof pre], p += 1;
		if (s & 6) *p++ = 0x0f;
		size_t len = s & 0x700 ? sizeof b : (s >> 11) % sizeof b;
		LLVMFuzzerTestOneInput(b, len);
		hits += copies > 1 || outs;
	}
	printf("%lu random inputs, %llu went as far as an operand\n", n, (unsigned long long)hits);
	return 0;
}
#endif
