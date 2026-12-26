/*
 * ath10k_xnu_chip.h: what rtw89_xnu.cpp has to know about the QCA6174 and QCA9377 before the driver runs. Inside its anonymous
 * namespace, with RTW_XNU_CHIP_H naming this file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* The highest registers are the PCI core's own, from 0x80000 on */
constexpr size_t kBarNeeded = 0x100000;
constexpr uint8_t kBar = kIOPCIConfigBaseAddress0;
constexpr const char *kMaker = "Qualcomm Atheros";

/* The copy engines do every transfer; a reset empties their rings, if an earlier system left some. That is ath10k_pci_warm_reset_ce(),
 * and as everywhere the chip has to be woken first (ath10k_pci_wake_wait(): 3 is awake) */
void haltTransfers(volatile uint8_t *bar)
{
	volatile uint32_t *state = (volatile uint32_t *)(bar + 0x80000), *wake = (volatile uint32_t *)(bar + 0x80004);
	volatile uint32_t *reset = (volatile uint32_t *)(bar + 0x800);
	*wake = 1;
	for (int i = 0; (*state & 7) != 3; i++) {
		if (i == 50)
			return;                 /* what doesn't wake transfers nothing; the driver tries again and says so */
		IODelay(100);
	}
	*reset = *reset | 1;
	(void)*reset;
	IOSleep(10);
	*reset = *reset & ~1u;
	(void)*reset;
	*wake = 0;
}
