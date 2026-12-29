// SPDX-License-Identifier: MIT
#include "../xtx_firmware.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t file[1 << 20];

// Keep the sanitizer red zone at the declared end even for short inputs.
static int parse(enum rp_xtx_kind kind, const uint8_t *bytes, size_t n, struct rp_xtx_layout *out)
{
	uint8_t *copy = n ? malloc(n) : NULL;
	if (n) {
		assert(copy);
		memcpy(copy, bytes, n);
	}
	int result = rp_xtx_layout_read(kind, copy, n, out);
	free(copy);
	return result;
}

static void put(size_t at, uint32_t v)
{
	for (unsigned i = 0; i < 4; i++) file[at + i] = (uint8_t)(v >> (8 * i));
}

static void tests(enum rp_xtx_kind kind)
{
	memset(file, 0, sizeof(file));
	const int sos = kind == RP_XTX_SOS;
	const unsigned n = sos ? 288 : 344, dir = sos ? 36 : 288, stride = sos ? 16 : 12;
	const unsigned start = sos ? 0 : 312;
	put(0, n); put(4, sos ? 36 : 44); put(8, sos ? 2 : 0x10002);
	put(12, 13); put(16, 0x1234); put(20, 32); put(24, 256);
	put(sos ? 32 : 36, 2);
	if (!sos) put(40, dir);
	for (unsigned i = 0; i < 2; i++) {
		put(dir + i * stride, i + 1);
		put(dir + (i + 1) * stride - 8, start + 16 * i);
		put(dir + (i + 1) * stride - 4, 16);
	}
	struct rp_xtx_layout l;
	assert(!parse(kind, file, n, &l));
	assert(l.count == 2 && l.offset == 256 && l.length == 32 && l.version == 0x1234);
	assert(l.part[0].offset == n - 32 && l.part[1].offset == n - 16);
	assert(l.part[1].length == 16 && l.part[1].id == 2);
	assert(parse(sos ? RP_XTX_SMU : RP_XTX_SOS, file, n, &l));
	assert(parse((enum rp_xtx_kind)99, file, n, &l));
	assert(parse(kind, file, n, NULL));
	assert(rp_xtx_layout_read(kind, NULL, n, &l));
	// Keep the directory and all component lengths intact. Code must end
	// exactly at EOF (SOS) or at the directory (SMU).
	put(20, 31);
	assert(parse(kind, file, n, &l));
	put(20, 32);
	if (!sos) {
		put(40, n + 1);
		assert(parse(kind, file, n, &l));
		put(40, dir);
	}
	// A trailing byte belongs to no component, even if the outer sizes agree.
	put(0, n + 1);
	if (sos) put(20, 33);
	assert(parse(kind, file, n + 1, &l));
	put(20, 32);
	put(0, n);
	// Contiguous and in bounds, but the second component is empty.
	put(dir + stride - 4, 32);
	put(dir + 2 * stride - 8, start + 32);
	put(dir + 2 * stride - 4, 0);
	assert(parse(kind, file, n, &l));
	put(dir + stride - 4, 16);
	put(dir + 2 * stride - 8, start + 16);
	put(dir + 2 * stride - 4, 16);
	for (unsigned i = 0; i < n; ++i) {
		put(0, i);
		assert(parse(kind, file, i, &l));
	}
	put(0, n);
	const unsigned fields[] = {0,4,8,12,20,24,sos ? 32u : 36u,dir + stride - 8,
	                           dir + stride - 4,dir + 2 * stride - 8,dir + 2 * stride - 4};
	for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
		uint32_t old = rp_xtx_le32(file + fields[i]);
		put(fields[i], UINT32_MAX);
		assert(parse(kind, file, n, &l));
		assert(!l.offset && !l.count && !l.part[0].length);
		put(fields[i], old);
	}
	put(dir + stride, 1);
	assert(parse(kind, file, n, &l));
	put(dir + stride, 2);
	put(dir + 2 * stride - 8, start + 15);
	assert(parse(kind, file, n, &l));
	if (!sos) {
		put(36, 0); put(0, dir);
		assert(!parse(kind, file, dir, &l) && !l.count);
		put(40, UINT32_MAX);
		assert(parse(kind, file, dir, &l));
	}
}

// All entries fit in the file. SOS has room for 13 before its payload,
// whereas SMU can fit more entries than the output array can hold.
static void directory_limit(enum rp_xtx_kind kind, unsigned count, int ok)
{
	const int sos = kind == RP_XTX_SOS;
	const unsigned dir = sos ? 36 : 288, stride = sos ? 16 : 12;
	const unsigned start = sos ? 0 : dir + stride * count;
	const unsigned n = (sos ? 256 : start) + count * 4;
	memset(file, 0, n);
	put(0, n); put(4, sos ? 36 : 44); put(8, sos ? 2 : 0x10002);
	put(12, 13); put(20, sos ? count * 4 : 32); put(24, 256);
	put(sos ? 32 : 36, count);
	if (!sos) put(40, dir);
	for (unsigned i = 0; i < count; ++i) {
		put(dir + i * stride, i + 1);
		put(dir + (i + 1) * stride - 8, start + 4 * i);
		put(dir + (i + 1) * stride - 4, 4);
	}
	struct rp_xtx_layout l;
	assert((parse(kind, file, n, &l) == 0) == ok);
	assert(l.count == (ok ? count : 0));
	if (count == 3 && ok) {
		// 4 + (2^32 - 4) + 12 wraps to the right end in a 32-bit
		// accumulator. The middle part alone exceeds the file.
		put(dir + 2 * stride - 4, UINT32_MAX - 3);
		put(dir + 3 * stride - 8, start);
		put(dir + 3 * stride - 4, 12);
		assert(parse(kind, file, n, &l));
		assert(!l.count && !l.offset && !l.part[0].length);
	}
}

int main(int argc, char **argv)
{
	if (argc == 1) {
		tests(RP_XTX_SOS);
		tests(RP_XTX_SMU);
		directory_limit(RP_XTX_SOS, 3, 1);
		directory_limit(RP_XTX_SMU, 3, 1);
		directory_limit(RP_XTX_SOS, 13, 1);
		directory_limit(RP_XTX_SOS, 14, 0);
		directory_limit(RP_XTX_SMU, RP_XTX_MAX_PARTS, 1);
		directory_limit(RP_XTX_SMU, RP_XTX_MAX_PARTS + 1, 0);
		puts("Navi 31 firmware layout tests passed");
		return 0;
	}
	if (argc != 2 || (strcmp(argv[1], "sos") && strcmp(argv[1], "smu"))) return 2;
	size_t n = fread(file, 1, sizeof(file), stdin);
	struct rp_xtx_layout l;
	if (n == sizeof(file) || ferror(stdin) ||
	    parse(!strcmp(argv[1], "sos") ? RP_XTX_SOS : RP_XTX_SMU, file, n, &l)) return 1;
	printf("%s version %#x, payload at %u, %u bytes, %u entries\n",
	       argv[1], l.version, l.offset, l.length, l.count);
	return 0;
}
