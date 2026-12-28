/*
 * rtw88_xnu_chip.h: what rtw89_xnu.cpp has to know about the Wi-Fi 5 chips before their driver runs. Inside its anonymous
 * namespace, with RTW_XNU_CHIP_H naming this file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* The highest address the driver uses is 0xff1a (coex.c, every time the radio is switched on). BARs are powers of two, so one that
 * holds it has 64 KB at least. test/rtw88 traps whatever goes beyond */
bool linkedRings() { return card.pci->configRead16(kIOPCIConfigDeviceID) == 0xb723; }    /* the RTL8723BE (rtw88_linked.h): 16 KB, and it needs no more */
#define kBarNeeded (linkedRings() ? 0x4000u : 0x10000u)
constexpr uint8_t kBar = kIOPCIConfigBaseAddress2;
constexpr const char *kMaker = "Realtek";

/* RTK_PCI_CTRL's top byte, one bit for each queue the card may not touch: as rtw_pci_reset_buf_desc() does before it changes the
 * ring addresses, and rtw_pci_dma_reset() starts them again. The RTL8723BE has those bits one byte after its RTK_PCI_CTRL */
void haltTransfers(volatile uint8_t *bar)
{
	bool linked = linkedRings();
	volatile uint8_t *stop = bar + 0x300 + (linked ? 1 : 3);
	if (*(volatile uint32_t *)(bar + 0x300) != 0xffffffff) {
		*stop = *stop | (linked ? 0xff : 0xf7);
		(void)*stop;
		IOSleep(1);
	}
}
