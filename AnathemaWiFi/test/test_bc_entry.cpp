/* SPDX-License-Identifier: MIT */
/* Host test: the gen2 byte-count table entry (iwl_gen2_bc_entry). A wrong one passes on a model that finds frames
 * through the TFD alone and fails on a card. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../src/iwl/iwl_api.h"
#include "../src/iwl/gen3/iwl_gen3.h"

int main(void)
{
	/* one TB (what sendFrame uses): the chunk bits stay 0 whatever the frame's length */
	assert(iwl_gen2_bc_entry(24, 1) == 6);
	assert(iwl_gen2_bc_entry(26, 1) == 7);
	assert(iwl_gen2_bc_entry(1024, 1) == 256);
	assert(iwl_gen2_bc_entry(1025, 1) == 257);
	assert(iwl_gen2_bc_entry(24 + 8 + 1500, 1) == 383);
	for (uint32_t len = 1; len <= 2400; len++)
		assert(iwl_gen2_bc_entry(len, 1) == (len + 3) / 4);
	/* the TFD's own size: 2 + 10 bytes per TB, in 64-byte chunks */
	assert(iwl_gen2_bc_entry(1500, 6) == 375);
	assert(iwl_gen2_bc_entry(1500, 7) == (375 | 1 << 12));
	assert(iwl_gen2_bc_entry(1500, 25) == (375 | 3 << 12));
	/* the AX210 generation: bytes, and the chunk count two bits higher */
	for (uint32_t len = 1; len <= 2400; len++)
		assert(iwl_gen3_bc_entry(len, 1) == len);
	assert(iwl_gen3_bc_entry(1500, 6) == 1500);
	assert(iwl_gen3_bc_entry(1500, 7) == (1500 | 1 << 14));
	assert(iwl_gen3_bc_entry(1500, 25) == (1500 | 3 << 14));
	puts("byte-count entries ok");
	return 0;
}
