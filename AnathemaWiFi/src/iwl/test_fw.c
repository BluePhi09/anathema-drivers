/* Host test: ./test.sh [file.ucode]. Synthetic cases always, a real firmware file when given. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fw.h"

static size_t put32(uint8_t *b, size_t o, uint32_t v) { for (int i = 0; i < 4; i++) b[o + i] = v >> (8 * i); return o + 4; }

static size_t sec(uint8_t *b, size_t o, uint32_t addr, uint32_t bytes)
{
	o = put32(b, o, 19);
	o = put32(b, o, 4 + bytes);
	o = put32(b, o, addr);
	memset(b + o, 0x5a, bytes);
	return o + ((bytes + 3) & ~3u);
}

int main(int argc, char **argv)
{
	static uint8_t b[512];
	struct iwl_fw fw;
	size_t o;

	put32(b, 4, 0x0a4c5749);
	put32(b, 72, 77);
	o = sec(b, 88, 0x1000, 5);              /* odd length: next TLV must still be found */
	o = sec(b, o, IWL_SEP_CPU1_CPU2, 4);
	o = sec(b, o, 0x2000, 8);
	o = sec(b, o, IWL_SEP_PAGING, 4);
	o = sec(b, o, 0x3000, 8);
	assert(iwl_fw_parse(b, o, &fw) == IWL_FW_OK);
	assert(fw.ver == 77 && fw.n_rt == 3 && fw.n_lmac == 1 && fw.n_umac == 1 && fw.n_paging == 1);
	assert(fw.rt[0].addr == 0x1000 && fw.rt[0].len == 5 && fw.rt[2].addr == 0x3000);

	assert(iwl_fw_parse(b, 87, &fw) == IWL_FW_SHORT);
	assert(iwl_fw_parse(b, 88 + 10, &fw) == IWL_FW_TLV);       /* TLV runs past the end */
	put32(b, 88 + 4, 0xfffffffc);                              /* length that would wrap */
	assert(iwl_fw_parse(b, o, &fw) == IWL_FW_TLV);
	put32(b, 4, 0);
	assert(iwl_fw_parse(b, o, &fw) == IWL_FW_MAGIC);
	puts("synthetic: ok");

	if (argc > 1) {
		FILE *f = fopen(argv[1], "rb");
		assert(f);
		fseek(f, 0, SEEK_END);
		long n = ftell(f);
		rewind(f);
		uint8_t *d = malloc(n);
		assert(fread(d, 1, n, f) == (size_t)n);
		fclose(f);
		int r = iwl_fw_parse(d, n, &fw);
		printf("%s: rc=%d name=%s ver=%u fw=%u.%08x.%u cpus=%u tlvs=%u\n", argv[1], r, fw.name, fw.ver,
		       fw.major, fw.minor, fw.local, fw.num_cpu, fw.n_tlv);
		uint64_t total = 0;
		for (unsigned i = 0; i < fw.n_rt; i++) total += fw.rt[i].len;
		printf("runtime: %u sections (lmac %u, umac %u, paging %u), %llu bytes, scan channels %u\n",
		       fw.n_rt, fw.n_lmac, fw.n_umac, fw.n_paging, (unsigned long long)total, fw.n_scan_channels);
		assert(r == IWL_FW_OK && fw.n_lmac && fw.n_umac);
		/* truncations of a real file must never crash */
		for (long cut = 0; cut < n; cut += 4093) iwl_fw_parse(d, cut, &fw);
		free(d);
	}
	return 0;
}
