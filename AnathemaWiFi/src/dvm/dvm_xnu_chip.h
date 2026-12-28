/*
 * dvm_xnu_chip.h: what rtw89_xnu.cpp has to know about Intel's cards of 2011 and 2012 before the driver runs. Inside its anonymous
 * namespace, with RTW_XNU_CHIP_H naming this file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* The highest register is the last ring's at 0x1cxx (if_iwnreg.h); the card's window has 8 KB */
constexpr size_t kBarNeeded = 0x2000;
constexpr uint8_t kBar = kIOPCIConfigBaseAddress0;
constexpr const char *kMaker = "Intel";

/* If an earlier system left the card at work: no interrupts, then no transfers of its own any more. These two registers answer while
 * the card sleeps too. IWN_INT_MASK, IWN_RESET with STOP_MASTER (bit 9) and MASTER_DISABLED (bit 8) */
void haltTransfers(volatile uint8_t *bar)
{
	volatile uint32_t *reset = (volatile uint32_t *)(bar + 0x20);
	uint32_t v = *reset;
	if (v == 0xffffffff)
		return;
	*(volatile uint32_t *)(bar + 0x0c) = 0;
	*reset = 0x200;
	for (int i = 0; i < 10 && !((v = *reset) & 0x100); i++)
		IOSleep(1);
}
