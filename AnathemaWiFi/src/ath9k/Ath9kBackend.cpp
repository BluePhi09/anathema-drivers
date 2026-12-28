/*
 * The Atheros backend of the Anathema Wi-Fi driver: AR9380, AR9485, AR9580, AR9462, QCA9565 and AR1111, behind
 * include/wifi_backend.h. It is rtw89's (../rtw89/Rtw89Backend.cpp) compiled again, under the names of ath9k_names.h and on top of
 * ath9k_drv.c: only which cards there are and their names is different. These chips have no firmware.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "ath9k_names.h"
#define RTW_OTHER_CARDS
#include "../rtw89/Rtw89Backend.cpp"

namespace {
/* PROTECTS: the card joins WPA3 networks and protects management frames. All of these encrypt data only: management frames are sealed, opened
 * and checked in software (HAL_MFP_PASSTHRU), and a card with false joins such networks by WPA2 or not at all, as before */
const struct Card { uint16_t id; const char *chip; uint32_t bar; bool protects; } cards[] = {	/* as in ath9k_drv.c */
	{ 0x0030, "Atheros AR9380 Wi-Fi 4", 0x18000, true }, { 0x0032, "Atheros AR9485 Wi-Fi 4", 0x18000, true },
	{ 0x0033, "Atheros AR9580 Wi-Fi 4", 0x18000, true }, { 0x0034, "Atheros AR9462 Wi-Fi 4", 0x24000, true },
	{ 0x0036, "Atheros QCA9565 Wi-Fi 4", 0x18000, true }, { 0x0037, "Atheros AR1111 Wi-Fi 4", 0x18000, true },
};

class Ath9kCard : public Ath9kBackend {
public:
	Ath9kCard(IOPCIDevice *p, WiFiBackendClient *c, const Card &k) : Ath9kBackend(p, c), card(k) { protects = k.protects; }
	void getCapabilities(WiFiCapabilities *c) const override
	{
		Ath9kBackend::getCapabilities(c);
		strlcpy(c->chip, card.chip, sizeof c->chip);
		strlcpy(c->firmware, "none", sizeof c->firmware);
	}
	int powerOn() override
	{
		bool was = isPoweredOn();
		int r = Ath9kBackend::powerOn();
		if (!was)
			LOG("%s: %s%s", card.chip, r ? "did not start" : "started", card.protects ? "" : "; no WPA3 with this card yet");
		return r;
	}
private:
	const Card &card;
};
}

anxwifi::WiFiBackend *anxwifi_ath9k_create(IOService *, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	const Card *k = nullptr;
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x168c)
		return nullptr;
	for (const Card &c : cards)
		if (c.id == pci->configRead16(kIOPCIConfigDeviceID))
			k = &c;
	if (!k) {
		IOLog("AnathemaWiFi: 168c:%04x is not supported\n", pci->configRead16(kIOPCIConfigDeviceID));
		return nullptr;
	}
	IODeviceMemory *mem = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!mem || mem->getLength() < k->bar) {
		IOLog("AnathemaWiFi: %s: only %llu bytes of registers\n", k->chip, mem ? (unsigned long long)mem->getLength() : 0ULL);
		return nullptr;
	}
	rtw_xnu_reserve();
	Ath9kCard *b = new Ath9kCard(pci, client, *k);
	if (b && !b->attach()) {
		delete b;
		b = nullptr;
	}
	return b;
}
