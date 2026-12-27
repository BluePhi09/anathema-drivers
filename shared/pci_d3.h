// SPDX-License-Identifier: MIT
// A PC without the old kind of sleep (S3) takes no card's power while macOS sleeps: the machine only gets to its low-power
// states if every card is told to sleep (D3). IOPCIFamily does that, for a driver that asks: after the driver's own
// setPowerState(0) it writes D3 to the card's power register, before setPowerState(1) D0 and the configuration space.
//
// anaPCISleepD3() in start(), once the card is open. true: the card will be in D3 while macOS sleeps, so in setPowerState(0)
// the driver stops it, and from then until setPowerState(1) no register may be touched (they read all ones). Afterwards the
// card may have forgotten everything, or not be back yet: the full set-up, with waits that end.
// The card's own wake signal (PME) stays off: IOPCIFamily arms it only after hasPCIPowerManagement(kPCIPMCPMESupport...).
//
// Only where macOS sleeps without S3: AnathemaACPIPlatform says so. With S3 the firmware switches the cards off, and all
// stays as it was: D0.
#pragma once
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

static inline bool anaPCISleepD3(IOPCIDevice *pci)
{
	IOPlatformExpert *platform = IOService::getPlatform();
	UInt8 at = 0;
	bool d3 = platform && platform->getProperty("AnathemaIdleSleep") == kOSBooleanTrue &&
	    pci->findPCICapability(kIOPCICapabilityIDPowerManagement, &at);
	return pci->enablePCIPowerManagement(d3 ? kPCIPMCSPowerStateD3 : kPCIPMCSPowerStateD0) == kIOReturnSuccess && d3;
}
