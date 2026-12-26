/* SPDX-License-Identifier: MIT */
/* Host test: what the BE200's and BE201's firmware files ask of the driver beyond the AX210 generation's: more sections, the
 * country answer version 8, PHY_CONTEXT version 5. Made-up files and answers, from iwlwifi's source: nothing recorded.
 * Arguments: real .ucode files (optional). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/iwl/fw.h"
#include "../src/iwl/iwl_api.h"

static uint8_t file[65536];
static size_t len;
static void w32(uint32_t v) { memcpy(file + len, &v, 4); len += 4; }
static void sec(uint32_t addr) { w32(19); w32(8); w32(addr); w32(0); }

static int parse(unsigned lmac, unsigned umac, unsigned paging, struct iwl_fw *fw)
{
	memset(file, 0, sizeof file);
	len = 4;
	w32(0x0a4c5749);
	len = 88;
	for (unsigned i = 0; i < lmac; i++) sec(0x1000 + i);
	sec(IWL_SEP_CPU1_CPU2);
	for (unsigned i = 0; i < umac; i++) sec(0x2000 + i);
	sec(IWL_SEP_PAGING);
	for (unsigned i = 0; i < paging; i++) sec(0x3000 + i);
	w32(48); w32(8);
	const uint8_t v[8] = { PHY_CONTEXT_CMD, LONG_GROUP, 5, 0, MCC_UPDATE_CMD, LONG_GROUP, 1, 8 };
	memcpy(file + len, v, 8); len += 8;
	return iwl_fw_parse(file, len, fw);
}

/* an answer in memory of exactly its length, so that one byte too many is an error of the sanitizer */
static bool answer(uint8_t ver, uint32_t bytes, uint32_t channels, struct iwl_mcc_answer *a)
{
	uint8_t *p = (uint8_t *)calloc(1, bytes ? bytes : 1);
	const uint32_t at = ver == 8 ? 20 : 16;
	const uint16_t mcc = 'D' << 8 | 'E';
	if (bytes >= 6) memcpy(p + 4, &mcc, 2);
	if (bytes >= at + 4) { p[ver == 8 ? 16 : 12] = 0x10; memcpy(p + at, &channels, 4); }
	bool ok = iwl_mcc_parse(ver, p, bytes, a);
	free(p);
	return ok;
}

int main(int argc, char **argv)
{
	static struct iwl_fw fw;
	struct iwl_mcc_answer a;

	assert(IWL_FW_MAX_PART == IWL_MAX_DRAM_ENTRY);
	assert(parse(29, 19, 23, &fw) == IWL_FW_OK && fw.n_rt == 71 && fw.n_lmac == 29 && fw.n_umac == 19 && fw.n_paging == 23);
	assert(iwl_fw_cmd_version(&fw, LONG_GROUP, PHY_CONTEXT_CMD, 4) == 5);
	assert(iwl_fw_notif_version(&fw, LONG_GROUP, MCC_UPDATE_CMD, 4) == 8);
	assert(iwl_fw_notif_version(&fw, LONG_GROUP, SCAN_REQ_UMAC, 4) == 4);
	/* a part never outgrows its list in the context info, nor all of them the driver's */
	assert(parse(64, 1, 1, &fw) == IWL_FW_OK);
	assert(parse(65, 1, 1, &fw) == IWL_FW_SECTIONS && parse(1, 65, 1, &fw) == IWL_FW_SECTIONS);
	assert(parse(1, 1, 65, &fw) == IWL_FW_SECTIONS && parse(40, 40, 1, &fw) == IWL_FW_SECTIONS);

	assert(answer(8, 24 + 4 * 110, 110, &a) && a.n_channels == 110 && a.channels == 24 && a.mcc == ('D' << 8 | 'E') && a.source_id == 0x10);
	assert(answer(4, 20 + 4 * 51, 51, &a) && a.n_channels == 51 && a.channels == 20 && a.source_id == 0x10);
	assert(answer(6, 20 + 4 * 110, 110, &a) && a.channels == 20);
	for (uint32_t n = 0; n < 24; n++) assert(!answer(8, n, 0, &a));
	for (uint32_t n = 0; n < 20; n++) assert(!answer(4, n, 0, &a));
	assert(answer(8, 24, 0, &a) && !answer(8, 24, 1, &a) && !answer(8, 24 + 4 * 50 + 3, 51, &a));
	assert(!answer(8, 24 + 4 * 110, 0xffffffff, &a) && !answer(8, 24 + 4 * 110, 0x40000001, &a));
	assert(!answer(9, 24 + 4 * 110, 110, &a));

	assert(iwl_phy_context_version(4) == 4 && iwl_phy_context_version(5) == 5 && iwl_phy_context_version(3) == 4);

	for (int i = 1; i < argc; i++) {
		FILE *f = fopen(argv[i], "rb");
		assert(f && !fseek(f, 0, SEEK_END));
		size_t n = (size_t)ftell(f);
		uint8_t *b = (uint8_t *)malloc(n);
		rewind(f);
		assert(fread(b, 1, n, f) == n && !fclose(f));
		int r = iwl_fw_parse(b, n, &fw);
		printf("%s: %d, %u sections (%u, %u, %u), phy context %u, country answer %u\n", strrchr(argv[i], '/') + 1, r, fw.n_rt,
		    fw.n_lmac, fw.n_umac, fw.n_paging, iwl_fw_cmd_version(&fw, LONG_GROUP, PHY_CONTEXT_CMD, 0),
		    iwl_fw_notif_version(&fw, LONG_GROUP, MCC_UPDATE_CMD, 0));
		assert(r == IWL_FW_OK);
		free(b);
	}
	puts("firmware versions ok");
	return 0;
}
