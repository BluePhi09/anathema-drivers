/*
 * The backend for Intel's Centrino Wireless-N 105, Wireless-N 2230 and Advanced-N 6235, behind include/wifi_backend.h. The IOKit side is
 * rtw89's (../rtw89/Rtw89Backend.cpp) compiled again, under the names of dvm_names.h; below it are dvm_drv.c and dvm_hw.c. Only
 * simulated cards have run it so far.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "dvm_names.h"
#define RTW_OTHER_CARDS
#include "../rtw89/Rtw89Backend.cpp"

namespace {
const struct Card { uint16_t id; const char *chip, *fw; } cards[] = {	/* as in dvm_drv.c */
	{ 0x0887, "Intel Centrino Wireless-N 2230", "iwlwifi-2030-6.ucode" }, { 0x0888, "Intel Centrino Wireless-N 2230", "iwlwifi-2030-6.ucode" },
	{ 0x088e, "Intel Centrino Advanced-N 6235", "iwlwifi-6000g2b-6.ucode" }, { 0x088f, "Intel Centrino Advanced-N 6235", "iwlwifi-6000g2b-6.ucode" },
	{ 0x0894, "Intel Centrino Wireless-N 105", "iwlwifi-105-6.ucode" }, { 0x0895, "Intel Centrino Wireless-N 105", "iwlwifi-105-6.ucode" },
};

class DvmCard : public DvmBackend {
public:
	DvmCard(IOPCIDevice *p, WiFiBackendClient *c, const Card &k) : DvmBackend(p, c), card(k) {}
	void getCapabilities(WiFiCapabilities *c) const override
	{
		DvmBackend::getCapabilities(c);
		strlcpy(c->chip, card.chip, sizeof c->chip);
		const char *v = strchr(c->firmware, ' ');       /* behind the other card's file name */
		char version[sizeof c->firmware];
		strlcpy(version, v ? v : "", sizeof version);
		snprintf(c->firmware, sizeof c->firmware, "%s%s", card.fw, version);
	}
	int powerOn() override
	{
		bool was = isPoweredOn();
		int r = DvmBackend::powerOn();
		WiFiCapabilities c;
		getCapabilities(&c);
		if (!was)
			LOG("%s, %s: %s", c.chip, c.firmware, r ? "did not start" : "started");
		return r;
	}
private:
	const Card &card;
};
}

anxwifi::WiFiBackend *anxwifi_dvm_create(IOService *, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	const Card *k = nullptr;
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x8086)
		return nullptr;
	for (const Card &c : cards)
		if (c.id == pci->configRead16(kIOPCIConfigDeviceID))
			k = &c;
	if (!k) {
		IOLog("AnathemaWiFi: 8086:%04x is not supported\n", pci->configRead16(kIOPCIConfigDeviceID));
		return nullptr;
	}
	rtw_xnu_reserve();
	const uint8_t *fw;
	size_t fwLen;
	if (rtw_os_firmware(k->fw, &fw, &fwLen)) {
		anx_fw_need(&k->fw, 1);         /* the front end waits for it (anxFwAwait) and starts the card again */
		IOLog("AnathemaWiFi: no firmware for the %s read from the disk yet\n", k->chip);
		return nullptr;
	}
	DvmCard *b = new DvmCard(pci, client, *k);
	if (b && !b->attach()) {
		delete b;
		b = nullptr;
	}
	return b;
}
