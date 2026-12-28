// SPDX-License-Identifier: MIT
#include "../xtx_firmware.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t file[1 << 20];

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
	assert(!rp_xtx_layout_read(kind, file, n, &l));
	assert(l.count == 2 && l.offset == 256 && l.length == 32 && l.version == 0x1234);
	assert(l.part[0].offset == n - 32 && l.part[1].offset == n - 16);
	assert(l.part[1].length == 16 && l.part[1].id == 2);
	assert(rp_xtx_layout_read(sos ? RP_XTX_SMU : RP_XTX_SOS, file, n, &l));
	for (unsigned i = 0; i < n; ++i) {
		put(0, i);
		assert(rp_xtx_layout_read(kind, file, i, &l));
	}
	put(0, n);
	const unsigned fields[] = {0,4,8,12,20,24,sos ? 32u : 36u,dir + stride - 8,
	                           dir + stride - 4,dir + 2 * stride - 8,dir + 2 * stride - 4};
	for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
		uint32_t old = rp_xtx_le32(file + fields[i]);
		put(fields[i], UINT32_MAX);
		assert(rp_xtx_layout_read(kind, file, n, &l));
		assert(!l.offset && !l.count && !l.part[0].length);
		put(fields[i], old);
	}
	put(dir + stride, 1);
	assert(rp_xtx_layout_read(kind, file, n, &l));
	put(dir + stride, 2);
	put(dir + 2 * stride - 8, start + 15);
	assert(rp_xtx_layout_read(kind, file, n, &l));
	if (!sos) {
		put(36, 0); put(0, dir);
		assert(!rp_xtx_layout_read(kind, file, dir, &l) && !l.count);
		put(40, UINT32_MAX);
		assert(rp_xtx_layout_read(kind, file, dir, &l));
	}
}

int main(int argc, char **argv)
{
	if (argc == 1) {
		tests(RP_XTX_SOS);
		tests(RP_XTX_SMU);
		puts("Navi 31 firmware layout tests passed");
		return 0;
	}
	if (argc != 2 || (strcmp(argv[1], "sos") && strcmp(argv[1], "smu"))) return 2;
	size_t n = fread(file, 1, sizeof(file), stdin);
	struct rp_xtx_layout l;
	if (n == sizeof(file) || ferror(stdin) ||
	    rp_xtx_layout_read(!strcmp(argv[1], "sos") ? RP_XTX_SOS : RP_XTX_SMU, file, n, &l)) return 1;
	printf("%s version %#x, payload at %u, %u bytes, %u entries\n",
	       argv[1], l.version, l.offset, l.length, l.count);
	return 0;
}
