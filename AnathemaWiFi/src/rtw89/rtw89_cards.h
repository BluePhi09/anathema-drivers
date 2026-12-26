/*
 * rtw89_cards.h: the Realtek chips this backend drives, by PCI device id. Info.plist (both kexts) names the same ids,
 * test/rtw89/test_cards.c compares them and Realtek's own id tables.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>

struct rtw89_card {
	uint16_t device;
	const char *chip;		/* for people */
	const char *firmware;		/* linux-firmware's file: the first one Realtek's code asks for */
};

static const struct rtw89_card rtw89_cards[] = {
	{ 0xc852, "Realtek RTL8852CE Wi-Fi 6E", "rtw8852c_fw-2.bin" },
	{ 0x8852, "Realtek RTL8852AE Wi-Fi 6", "rtw8852a_fw-1.bin" },
	{ 0xa85a, "Realtek RTL8852AE Wi-Fi 6", "rtw8852a_fw-1.bin" },
};

static inline const struct rtw89_card *rtw89_card_find(uint16_t device)
{
	for (unsigned i = 0; i < sizeof rtw89_cards / sizeof rtw89_cards[0]; i++)
		if (rtw89_cards[i].device == device)
			return &rtw89_cards[i];
	return 0;
}
