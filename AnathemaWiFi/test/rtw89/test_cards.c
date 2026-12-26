/*
 * test_cards.c: the cards of src/rtw89/rtw89_cards.h are those of Realtek's drivers that are built in, each with the firmware file
 * Realtek's code asks for first, and those both kexts' Info.plist name. A card in one list only is found and never started, or
 * never found. Realtek's Wi-Fi 5 cards in there belong to src/rtw88 and have to be in its table.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/rtw89/linux/core.h"
#include "../../src/rtw89/linux/pci.h"
#include "../../src/rtw89/rtw89_cards.h"

extern const struct pci_driver *const rtw_pci_driver_rtw89_8852ce_driver, *const rtw_pci_driver_rtw89_8852ae_driver;
static int bad;
#define T(x, ...) do { if (!(x)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)

static size_t slurp(const char *path, char *s, size_t room)
{
	FILE *f = fopen(path, "r");
	size_t got = f ? fread(s, 1, room - 1, f) : 0;
	s[got] = 0;
	if (f) fclose(f);
	return got;
}
static bool wifi5(unsigned id)
{
	static char s[1 << 16];
	char row[16];
	T(s[0] || slurp("src/rtw88/rtw88_card.c", s, sizeof s), "src/rtw88/rtw88_card.c: not read");
	snprintf(row, sizeof row, "CARD(0x%04x,", id);
	return strstr(s, row);
}
static void plist(const char *path)
{
	static char s[1 << 17];
	size_t got = slurp(path, s, sizeof s);
	unsigned found = 0;
	T(got && got < sizeof s - 1, "%s: not read", path);
	for (char *p = s; (p = strstr(p, "10ec")); p += 4) {		/* 0xDEVI10ec, as IOPCIMatch has it */
		if (p < s + 6 || p[-6] != '0' || p[-5] != 'x')
			continue;
		unsigned id = (unsigned)strtoul((char[]){ p[-4], p[-3], p[-2], p[-1], 0 }, NULL, 16);
		if (rtw89_card_find((uint16_t)id)) found++;
		else T(wifi5(id), "%s: 10ec:%04x is neither in rtw89_cards.h nor in rtw88_card.c", path, id);
	}
	T(found == ARRAY_SIZE(rtw89_cards), "%s: %u of our %zu cards", path, found, ARRAY_SIZE(rtw89_cards));
}

int main(void)
{
	const struct pci_driver *all[] = { rtw_pci_driver_rtw89_8852ce_driver, rtw_pci_driver_rtw89_8852ae_driver };
	unsigned n = 0;
	for (unsigned i = 0; i < ARRAY_SIZE(all); i++)
		for (const struct pci_device_id *id = all[i]->id_table; id->vendor; id++, n++) {
			const struct rtw89_card *c = rtw89_card_find((uint16_t)id->device);
			const struct rtw89_chip_info *chip = ((const struct rtw89_driver_info *)id->driver_data)->chip;
			char want[64];
			T(id->vendor == 0x10ec && c, "Realtek's 10ec:%04x is not in rtw89_cards.h", id->device);
			if (!c) continue;
			/* the newest format the driver knows; format 0 has no number in its name */
			snprintf(want, sizeof want, chip->fw_def.fw_format_max ? "%s-%d.bin" : "%s.bin", chip->fw_def.fw_basename, chip->fw_def.fw_format_max);
			T(!strcmp(strncmp(want, "rtw89/", 6) ? want : want + 6, c->firmware), "10ec:%04x: Realtek's code asks for %s, the list says %s", id->device, want, c->firmware);
		}
	T(n == ARRAY_SIZE(rtw89_cards), "%u cards in Realtek's tables, %zu in ours", n, ARRAY_SIZE(rtw89_cards));
	T(!rtw89_card_find(0xb852) && !rtw89_card_find(0), "a card that has no code here is found");
	plist("Info.plist"); plist("../AnxWiFi80211/Info.plist");
	printf("rtw89 cards: %u, %d failed\n", n, bad);
	return bad != 0;
}
