/*
 * test_select.cpp: backend_select.cpp as in the kext that has every maker's driver (WIFI_FW=files, what the installer ships): each
 * Realtek card goes to the driver that has it in its list. The RTL8852AE once went to the Wi-Fi 5 driver, which refused it; a kext
 * with one Realtek driver in it doesn't show that.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../host/kit.h"
#define ANX_HAVE_QWX
#define ANX_HAVE_MT76
#define ANX_HAVE_RTW88
#define ANX_HAVE_RTW89
#define ANX_HAVE_ATH9K
#include "../../src/backend_select.cpp"

static int went;
#define MAKER(name, n) anxwifi::WiFiBackend *anxwifi_##name##_create(IOService *, void *, anxwifi::WiFiBackendClient *) { went = n; return nullptr; }
MAKER(intel, 1) MAKER(qwx, 2) MAKER(mt76, 3) MAKER(ath9k, 4) MAKER(rtw88, 88) MAKER(rtw89, 89)

static int asks(uint16_t vendor, uint16_t device)
{
	IOPCIDevice p;
	p.configWrite16(kIOPCIConfigVendorID, vendor);
	p.configWrite16(kIOPCIConfigDeviceID, device);
	went = 0;
	anxwifi_backend_create(nullptr, &p, nullptr);
	return went;
}

int main()
{
	int bad = 0, n = 0, wifi5 = 0;
	auto want = [&](unsigned v, unsigned d, int who) {
		int w = asks((uint16_t)v, (uint16_t)d);
		n++;
		if (w != who) { bad++; printf("FAIL: %04x:%04x goes to driver %d, not %d\n", v, d, w, who); }
	};
	for (const rtw89_card &c : rtw89_cards)
		want(0x10ec, c.device, 89);
	static char s[1 << 16];
	FILE *f = fopen("src/rtw88/rtw88_card.c", "r");
	s[f ? fread(s, 1, sizeof s - 1, f) : 0] = 0;
	for (char *p = s; (p = strstr(p, "CARD(0x")); p += 7, wifi5++)
		want(0x10ec, (unsigned)strtoul(p + 5, nullptr, 16), 88);
	if (!wifi5) { bad++; puts("FAIL: no card found in rtw88_card.c"); }
	want(0x8086, 0x2723, 1); want(0x17cb, 0x1103, 2); want(0x14c3, 0x7961, 3); want(0x168c, 0x0032, 4); want(0x1234, 1, 0);
	printf("which driver: %d cards, %d failed\n", n, bad);
	return bad != 0;
}
