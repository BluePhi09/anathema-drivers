/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * The two pieces of this backend that come from Linux 7.3.8, where mt76 is under the Clear BSD licence. Everything else
 * here was ported from v6.18.67, where it is ISC (see the other files). Kept apart so that each keeps its own terms.
 *
 * From Linux v7.3.8 drivers/net/wireless/mediatek/mt76:
 *  - mt76_fixed_rate_spe(): the antenna choice for fixed-rate frames, mt76_connac_mac.c mt76_connac2_mac_write_txwi()
 *    (the table it starts from, mt76_connac.h mt76_connac_spe_idx(), is the same in v6.18.67);
 *  - MT76_POWER_TABLE_SYNC_REG: the register read after each power table, mt76_connac_mcu.c
 *    mt76_connac_mcu_rate_txpower_band(), and MT_PSE_BASE, mt792x_regs.h.
 *
 * Copyright (C) 2020, 2023 MediaTek Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted (subject to the
 * limitations in the disclaimer below) provided that the following conditions are met:
 *
 *  * Redistributions of source code must retain the above copyright notice, this list of conditions and the following
 *    disclaimer.
 *
 *  * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
 *    following disclaimer in the documentation and/or other materials provided with the distribution.
 *
 *  * Neither the name of MediaTek Inc. nor the names of its contributors may be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * NO EXPRESS OR IMPLIED LICENSES TO ANY PARTY'S PATENT RIGHTS ARE GRANTED BY THIS LICENSE. THIS SOFTWARE IS PROVIDED BY
 * THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#ifndef ANX_MT76_CLEAR_H
#define ANX_MT76_CLEAR_H
#include <stdint.h>

/*
 * The spatial extension index (TXD7) of a fixed-rate frame, for the antennas in ANTENNA_MASK. Management frames left at
 * 0 go out on the first antenna alone; 24 duplicates them on both. 0 is also right for a card with one path, so the
 * fallback is only for a second one. MT_TXD6_SPE_ID_IDX stays clear: on these chips it would make the hardware take the
 * index from the WTBL and ignore this one.
 */
static inline uint8_t mt76_fixed_rate_spe(uint8_t antenna_mask)
{
	static const uint8_t ant_to_spe[] = { 0, 0, 1, 0, 3, 2, 4, 0, 9, 8, 6, 10, 16, 12, 18, 0 };
	uint8_t spe = antenna_mask < sizeof ant_to_spe ? ant_to_spe[antenna_mask] : 0;

	if (!spe && __builtin_popcount(antenna_mask) > 1)
		spe = 24;
	return spe;
}

/* read through the firmware after each power table, so that it has dealt with one before the next: several in a row can
 * run it out of packet buffers (PSE), and a lost table is a channel without our limit */
#define MT76_POWER_TABLE_SYNC_REG	0x820c8000	/* MT_PSE_BASE */

#endif /* ANX_MT76_CLEAR_H */
