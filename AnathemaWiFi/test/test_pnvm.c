/* host test: the PNVM section finder (src/iwl/gen3/pnvm.c) on a synthetic file, and, when given one, on a real
 * .pnvm file: the AX210's and AX211's sections by SKU id, MAC and RF type. usage: test_pnvm [FILE.pnvm] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/iwl/gen3/pnvm.h"

static int fails;
static uint8_t buf[4096];
static size_t len;

static void put32(uint32_t v) { for (int i = 0; i < 4; i++) buf[len++] = (uint8_t)(v >> (8 * i)); }
static void tlv(uint32_t t, const void *d, uint32_t n)
{
	put32(t); put32(n);
	memcpy(buf + len, d, n); len += n;
	while (len & 3) buf[len++] = 0;
}
static void want(const char *what, int got, int exp, const struct iwl_pnvm *p, unsigned n, uint32_t total)
{
	if (got != exp || (exp == IWL_PNVM_OK && (p->n != n || p->total != total))) {
		printf("FAIL %s: %d (want %d), %u segments of %u bytes\n", what, got, exp, p->n, p->total);
		fails++;
	}
}

int main(int argc, char **argv)
{
	uint32_t sku_a[3] = { 0x610d0, 0, 0 }, sku_b[3] = { 0x610d1, 0, 0 };
	uint16_t hw_ty[2] = { 0x42, 0x10d }, hw_so[2] = { 0x37, 0x10d }, hw_sof[2] = { 0x43, 0x10d };
	uint32_t ver = 0x1234;
	uint8_t sec1[24] = { 0xad, 0xde, 0xfe, 0xca, 1 }, sec2[13] = { 0xfe, 0xca, 0xad, 0xde, 2 };
	uint8_t sep[8] = { 0xee, 0xee, 0xdd, 0xdd };
	struct iwl_pnvm p;

	tlv(64, sku_a, 12); tlv(58, hw_ty, 4); tlv(62, &ver, 4); tlv(19, sep, 8); tlv(19, sec1, 24); tlv(19, sec2, 13);
	tlv(64, sku_b, 12); tlv(58, hw_so, 4); tlv(58, hw_sof, 4); tlv(62, &ver, 4); tlv(19, sec1, 24);
	want("ty section", iwl_pnvm_find(buf, len, sku_a, 0x42, 0x10d, &p), IWL_PNVM_OK, &p, 2, 20 + 9);
	want("payload starts after the offset", p.seg[1].data[0] == 2 ? 0 : 1, 0, &p, 2, 29);
	want("so section", iwl_pnvm_find(buf, len, sku_b, 0x37, 0x10d, &p), IWL_PNVM_OK, &p, 1, 20);
	want("sof section", iwl_pnvm_find(buf, len, sku_b, 0x43, 0x10d, &p), IWL_PNVM_OK, &p, 1, 20);
	want("wrong radio", iwl_pnvm_find(buf, len, sku_b, 0x37, 0x10a, &p), IWL_PNVM_NONE, &p, 0, 0);
	want("wrong sku", iwl_pnvm_find(buf, len, (uint32_t[3]){ 1, 0, 0 }, 0x37, 0x10d, &p), IWL_PNVM_NONE, &p, 0, 0);
	want("cut short", iwl_pnvm_find(buf, len - 4, sku_b, 0x37, 0x10d, &p), IWL_PNVM_BAD, &p, 0, 0);
	if (argc > 1) {
		FILE *f = fopen(argv[1], "rb");
		static uint8_t file[1 << 20];
		size_t n = f ? fread(file, 1, sizeof file, f) : 0;
		const char *base = strrchr(argv[1], '/') ? strrchr(argv[1], '/') + 1 : argv[1];
		int ty = strstr(base, "ty-") != NULL, gl = strstr(base, "gl-") != NULL, bz = strstr(base, "bz-") != NULL;
		uint32_t sku[3] = { gl || bz ? 0x51120 : ty ? 0x610d0 : 0x610d1, 0, 0 };
		int r = iwl_pnvm_find(file, n, sku, gl ? 0x47 : bz ? 0x46 : ty ? 0x42 : 0x37, gl || bz ? 0x112 : 0x10d, &p);
		printf("%s: sku 0x%x -> %d, version %08x, %u segments, %u bytes\n", base, sku[0], r, p.version, p.n, p.total);
		if (r != IWL_PNVM_OK)
			fails++;
	}
	printf("%s: PNVM sections\n", fails ? "FAILED" : "ok");
	return fails != 0;
}
