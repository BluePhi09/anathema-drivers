/*
 * ath9k_xnu_chip.h: what rtw89_xnu.cpp has to know about Atheros's AR9300 family before the driver runs. Inside its anonymous
 * namespace, with RTW_XNU_CHIP_H naming this file.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* The highest register is below 0x18000 (the radio at 0x16000), on the AR9462 below 0x24000: Ath9kBackend.cpp asks for that one */
constexpr size_t kBarNeeded = 0x18000;
constexpr uint8_t kBar = kIOPCIConfigBaseAddress0;
constexpr const char *kMaker = "Atheros";

/* Receiving and sending off, if an earlier system left the chip awake. The clock's status at 0x7044 can be read while the rest
 * sleeps (AR_RTC_STATUS: 2 is on); what sleeps transfers nothing, and its registers must not be touched */
void haltTransfers(volatile uint8_t *bar)
{
	uint32_t status = *(volatile uint32_t *)(bar + 0x7044);
	if (status == 0xffffffff || (status & 0x3f) != 2)
		return;
	*(volatile uint32_t *)(bar + 0x24) = 0;                 /* AR_IER: no interrupts */
	*(volatile uint32_t *)(bar + 0x08) = 0x20;              /* AR_CR: AR_CR_RXD */
	*(volatile uint32_t *)(bar + 0x880) = 0x3ff;            /* AR_Q_TXD: every queue */
	(void)*(volatile uint32_t *)(bar + 0x880);
	IOSleep(1);
}
