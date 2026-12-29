/*
 * The chip backend for a PCI device: the one place that knows which backends this kext was built with. A backend adds
 * its vendor here behind the define its part of build.sh sets.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../include/wifi_backend.h"
#include "mlme/card_back.h"
#include "rtw89/rtw89_cards.h"

anxwifi::WiFiBackend *anxwifi_backend_create(IOService *owner, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	uint16_t vendor = pci ? pci->configRead16(kIOPCIConfigVendorID) : 0;
	if (pci)
		CardBack::found(pci);
	switch (vendor) {
	case 0x8086:
#ifdef ANX_HAVE_DVM
		switch (pci->configRead16(kIOPCIConfigDeviceID)) {	/* the cards of 2011 and 2012: another firmware, another driver */
		case 0x0887: case 0x0888: case 0x088e: case 0x088f: case 0x0894: case 0x0895:
			return anxwifi_dvm_create(owner, pciv, client);
		}
#endif
		return anxwifi_intel_create(owner, pciv, client);
#ifdef ANX_HAVE_QWX
	case 0x17cb:
		return anxwifi_qwx_create(owner, pciv, client);
#endif
#ifdef ANX_HAVE_MT76
	case 0x14c3:
		return anxwifi_mt76_create(owner, pciv, client);
#endif
#if defined ANX_HAVE_ATH9K || defined ANX_HAVE_ATH10K
	case 0x168c:	/* two generations: Wi-Fi 5, with firmware, and Wi-Fi 4 */
#ifdef ANX_HAVE_ATH10K
		switch (pci->configRead16(kIOPCIConfigDeviceID)) {
		case 0x003e: case 0x0041: case 0x0042:
			return anxwifi_ath10k_create(owner, pciv, client);
		}
#endif
#ifdef ANX_HAVE_ATH9K
		return anxwifi_ath9k_create(owner, pciv, client);
#endif
#endif
#if defined ANX_HAVE_RTW88 || defined ANX_HAVE_RTW89
	case 0x10ec:	/* two generations: Wi-Fi 6 and Wi-Fi 5 */
#ifdef ANX_HAVE_RTW89
#ifdef ANX_HAVE_RTW88
		if (rtw89_card_find(pci->configRead16(kIOPCIConfigDeviceID)))
#endif
			return anxwifi_rtw89_create(owner, pciv, client);
#endif
#ifdef ANX_HAVE_RTW88
		return anxwifi_rtw88_create(owner, pciv, client);
#endif
#endif
	default:
		IOLog("AnathemaWiFi: this build has no driver for cards of PCI vendor %04x\n", vendor);
		return nullptr;
	}
}
