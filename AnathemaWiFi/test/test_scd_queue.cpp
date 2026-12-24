/* SPDX-License-Identifier: MIT */
/* Host test: the answer to SCD_QUEUE_CONFIG (add). A real AX201 (8086:06f0, firmware 77.3cda2a2c) sets flags to 1 for a
 * queue it has made (2026-12-23); taken for an error, that ended every join before the first frame. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/iwl/iwl_api.h"

int main(void)
{
	struct iwl_tx_queue_cfg_rsp r = { 1, 1, 0, 0 };
	assert(iwl_scd_queue_made(&r, sizeof r) == 1);
	assert(iwl_scd_queue_made(&r, 4) == -1);
	r.flags = 0;
	assert(iwl_scd_queue_made(&r, sizeof r) == 1);
	r.queue_number = 0;
	assert(iwl_scd_queue_made(&r, sizeof r) == -1);        /* the command queue's number */
	r.queue_number = 512;
	assert(iwl_scd_queue_made(&r, sizeof r) == -1);
	puts("queue answers ok");
	return 0;
}
