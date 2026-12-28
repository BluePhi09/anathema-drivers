/*
 * The backend of the Anathema Wi-Fi driver for Qualcomm's QCA6164, QCA6174 and QCA9377, behind include/wifi_backend.h. It is rtw89's
 * (../rtw89/Rtw89Backend.cpp) compiled again, under the names of ath10k_names.h and on top of ath10k: only which cards there are,
 * their names and their firmware is different.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "ath10k_names.h"
#define RTW_OTHER_CARDS
#include "../rtw89/Rtw89Backend.cpp"

extern "C" bool ath10k_protects(void);		/* ath10k_card.c */

namespace {
/* A QCA6174 says which revision it is only once it is awake, and the number of the device doesn't tell. So the files of both have to be
 * there. Names: shared/fw_file.h knows no folders (ath10k_request_firmware() in ath10k_os.c) */
const char *const fw6174[] = {
	"qca6174-hw3.0-firmware-6.bin", "qca6174-hw3.0-board-2.bin", "qca6174-hw3.0-board.bin",
	"qca6174-hw2.1-firmware-5.bin", "qca6174-hw2.1-board-2.bin", "qca6174-hw2.1-board.bin",
};
const char *const fw9377[] = { "qca9377-hw1.0-firmware-6.bin", "qca9377-hw1.0-board-2.bin", "qca9377-hw1.0-board.bin" };
const struct Card { uint16_t id; const char *chip, *const *fw; unsigned nfw; } cards[] = {	/* as in ath10k_card.c */
	{ 0x003e, "Qualcomm QCA6174 Wi-Fi 5", fw6174, 6 }, { 0x0041, "Qualcomm QCA6164 Wi-Fi 5", fw6174, 6 },
	{ 0x0042, "Qualcomm QCA9377 Wi-Fi 5", fw9377, 3 },
};
OSData *smbios;

class Ath10kCard : public Ath10kBackend {
public:
	Ath10kCard(IOPCIDevice *p, WiFiBackendClient *c, const Card &k) : Ath10kBackend(p, c), card(k) {}
	void getCapabilities(WiFiCapabilities *c) const override
	{
		Ath10kBackend::getCapabilities(c);
		strlcpy(c->chip, card.chip, sizeof c->chip);
		const char *v = strchr(c->firmware, ' ');       /* behind the other card's file name */
		char version[sizeof c->firmware];
		strlcpy(version, v ? v + 1 : "ath10k", sizeof version);
		strlcpy(c->firmware, version, sizeof c->firmware);
	}
	/* WPA3 and protected management frames: off in attach(), and on once the firmware's file has said that it can. The front end asks for
	 * the card's abilities after powerOn(), also after one that ends at the radio switch */
	void firmwareKnown() { allowWpa3(ath10k_protects()); }
	int powerOn() override
	{
		bool was = isPoweredOn();
		int r = Ath10kBackend::powerOn();
		firmwareKnown();
		WiFiCapabilities c;
		getCapabilities(&c);
		if (!was)
			LOG("%s, firmware %s: %s%s", c.chip, c.firmware, r ? "did not start" : "started", r || ath10k_protects() ? "" : "; no WPA3 with this card's firmware");
		return r;
	}
private:
	const Card &card;
};
}

/* The machine's own tables: some laptops name their antenna's board data there (ath10k_core_check_smbios()) */
extern "C" const uint8_t *ath10k_os_smbios(size_t *n)
{
	if (!smbios) {
		OSDictionary *m = IOService::serviceMatching("AppleSMBIOS");
		IOService *s = m ? IOService::copyMatchingService(m) : nullptr;
		OSObject *o = s ? s->copyProperty("SMBIOS") : nullptr;
		smbios = OSDynamicCast(OSData, o);
		if (!smbios)
			OSSafeReleaseNULL(o);
		OSSafeReleaseNULL(m);
		OSSafeReleaseNULL(s);
	}
	*n = smbios ? smbios->getLength() : 0;
	return smbios ? (const uint8_t *)smbios->getBytesNoCopy() : nullptr;
}

anxwifi::WiFiBackend *anxwifi_ath10k_create(IOService *, void *pciv, anxwifi::WiFiBackendClient *client)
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
	rtw_xnu_reserve();
	if (!anx_fw_need(k->fw, k->nfw)) {      /* the front end waits for them (anxFwAwait) and starts the card again */
		IOLog("AnathemaWiFi: no Qualcomm firmware for %s read from the disk yet\n", k->chip);
		return nullptr;
	}
	Ath10kCard *b = new Ath10kCard(pci, client, *k);
	if (b && !b->attach()) {
		delete b;
		b = nullptr;
	}
	return b;
}
