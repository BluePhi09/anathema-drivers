/*
 * The chip backend for a PCI device: the one place that knows which backends this kext was built with. A backend adds
 * its vendor here behind the define its part of build.sh sets.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../include/wifi_backend.h"

anxwifi::WiFiBackend *anxwifi_backend_create(IOService *owner, void *pciv, anxwifi::WiFiBackendClient *client)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (OSObject *)pciv);
	uint16_t vendor = pci ? pci->configRead16(kIOPCIConfigVendorID) : 0;
	switch (vendor) {
	case 0x8086:
		return anxwifi_intel_create(owner, pciv, client);
#ifdef ANX_HAVE_QWX
	case 0x17cb:
		return anxwifi_qwx_create(owner, pciv, client);
#endif
#ifdef ANX_HAVE_MT76
	case 0x14c3:
		return anxwifi_mt76_create(owner, pciv, client);
#endif
#ifdef ANX_HAVE_RTW89
	case 0x10ec:
		return anxwifi_rtw89_create(owner, pciv, client);
#endif
	default:
		IOLog("AnathemaWiFi: this build has no driver for cards of PCI vendor %04x\n", vendor);
		return nullptr;
	}
}
