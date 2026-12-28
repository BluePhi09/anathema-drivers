/*
 * The Realtek Wi-Fi 5 backend of the Anathema Wi-Fi driver: RTL8821CE, 8822BE, 8822CE, 8723DE and 8723BE, behind include/wifi_backend.h.
 * It is rtw89's (../rtw89/Rtw89Backend.cpp) compiled again, under the names of rtw88_names.h and on top of rtw88: only which cards
 * there are, their names and their firmware is different.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "rtw88_names.h"
#define RTW_OTHER_CARDS
#include "../rtw89/Rtw89Backend.cpp"

namespace {
/* PROTECTS: the card joins WPA3 networks and protects management frames. All of these encrypt data only: management frames are sealed, opened
 * and checked by us. Tried on simulated cards only, some of them just in test/rtw88/wpa3.sh. A row that says nothing gets WPA2 only */
const struct Card { uint16_t id; const char *chip, *fw; bool protects; } cards[] = {	/* as in rtw88_card.c */
	{ 0xb821, "Realtek RTL8821CE Wi-Fi 5", "rtw8821c_fw.bin", true }, { 0xc821, "Realtek RTL8821CE Wi-Fi 5", "rtw8821c_fw.bin", true },
	{ 0xb822, "Realtek RTL8822BE Wi-Fi 5", "rtw8822b_fw.bin", true }, { 0xc822, "Realtek RTL8822CE Wi-Fi 5", "rtw8822c_fw.bin", true },
	{ 0xc82f, "Realtek RTL8822CE Wi-Fi 5", "rtw8822c_fw.bin", true }, { 0xd723, "Realtek RTL8723DE Wi-Fi 4", "rtw8723d_fw.bin", true },
	{ 0xb723, "Realtek RTL8723BE Wi-Fi 4", "rtl8723befw_36.bin", true },
};

class Rtw88Card : public Rtw88Backend {
public:
	Rtw88Card(IOPCIDevice *p, WiFiBackendClient *c, const Card &k) : Rtw88Backend(p, c), card(k) { protects = k.protects; }
	void getCapabilities(WiFiCapabilities *c) const override
	{
		Rtw88Backend::getCapabilities(c);
		strlcpy(c->chip, card.chip, sizeof c->chip);
		const char *v = strchr(c->firmware, ' ');       /* behind the other card's file name */
		char version[sizeof c->firmware];
		strlcpy(version, v ? v : "", sizeof version);
		snprintf(c->firmware, sizeof c->firmware, "%s%s", card.fw, version);
	}
	int powerOn() override
	{
		bool was = isPoweredOn();
		int r = Rtw88Backend::powerOn();
		WiFiCapabilities c;
		getCapabilities(&c);
		if (!was)
			LOG("%s, %s: %s%s", c.chip, c.firmware, r ? "did not start" : "started", card.protects ? "" : "; no WPA3 with this card yet");
		return r;
	}
private:
	const Card &card;
};
}

anxwifi::WiFiBackend *anxwifi_rtw88_create(IOService *, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	const Card *k = nullptr;
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x10ec)
		return nullptr;
	for (const Card &c : cards)
		if (c.id == pci->configRead16(kIOPCIConfigDeviceID))
			k = &c;
	if (!k) {
		IOLog("AnathemaWiFi: 10ec:%04x is not supported\n", pci->configRead16(kIOPCIConfigDeviceID));
		return nullptr;
	}
	rtw_xnu_reserve();
	const uint8_t *fw;
	size_t fwLen;
	if (rtw_os_firmware(k->fw, &fw, &fwLen)) {
		anx_fw_need(&k->fw, 1);         /* the front end waits for it (anxFwAwait) and starts the card again */
		IOLog("AnathemaWiFi: no Realtek firmware for %s in this build, nor read from the disk yet\n", k->chip);
		return nullptr;
	}
	Rtw88Card *b = new Rtw88Card(pci, client, *k);
	if (b && !b->attach()) {
		delete b;
		b = nullptr;
	}
	return b;
}
