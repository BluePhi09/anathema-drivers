/* host test: the gen1 (9000 family) byte-count table entry, against iwl_txq_gen1_update_byte_cnt_tbl() of Linux 7.3.8:
 * the TX command's len, 4 bytes of CRC, 4 of delimiter and the cipher's MIC, in dwords rounded up; the station above */
#include <cstdio>
#include "../src/iwl/gen1/iwl_gen1.h"

int main()
{
	static const struct { uint32_t len, sta; uint16_t want; } t[] = {
		{ 30, 0, 0x000a },              /* authentication: 38 bytes */
		{ 32, 0, 0x000a }, { 33, 0, 0x000b },
		{ 24 + 8 + 1508 + 8, 0, 0x0185 },   /* a full CCMP frame, 1556 bytes with everything */
		{ 30, 1, 0x100a },
	};
	int bad = 0;
	for (auto &c : t)
		if (iwl_gen1_bc_entry(c.len, c.sta) != c.want) {
			printf("FAIL len %u sta %u: 0x%04x, want 0x%04x\n", c.len, c.sta, iwl_gen1_bc_entry(c.len, c.sta), c.want);
			bad++;
		}
	printf("%s: gen1 byte-count entries\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
