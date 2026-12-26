/*
 * rtw88_xnu_chip.h: what rtw89_xnu.cpp has to know about the Wi-Fi 5 chips before their driver runs. Inside its anonymous
 * namespace, with RTW_XNU_CHIP_H naming this file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* The highest address the driver uses is 0xff1a (coex.c, every time the radio is switched on). BARs are powers of two, so one that
 * holds it has 64 KB at least. test/rtw88 traps whatever goes beyond */
constexpr size_t kBarNeeded = 0x10000;
constexpr uint8_t kBar = kIOPCIConfigBaseAddress2;
constexpr const char *kMaker = "Realtek";

/* RTK_PCI_CTRL's top byte, one bit for each queue the card may not touch: as rtw_pci_reset_buf_desc() does before it changes the
 * ring addresses, and rtw_pci_dma_reset() starts them again */
void haltTransfers(volatile uint8_t *bar)
{
	volatile uint8_t *stop = bar + 0x300 + 3;
	if (*(volatile uint32_t *)(bar + 0x300) != 0xffffffff) {
		*stop = *stop | 0xf7;
		(void)*stop;
		IOSleep(1);
	}
}
