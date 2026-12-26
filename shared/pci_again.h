// SPDX-License-Identifier: MIT
// A driver that was unloaded by hand must find its device when it is loaded again. macOS (IOPCIFamily, IOPCIDevice.cpp:
// detachFromChild, getResources) marks a PCI device for a reset when its driver lets go of it, and does the reset when
// the next driver is looked for. A device directly on bus 0 without a function reset of its own (most PCs' sound chip)
// has no bridge that could reset it: that fails, no driver is started, and only the mark is gone. So every second load
// found no device.
// Here the reset that can only fail is asked for while we are still there: it touches no hardware, and the mark is gone.
// Call it in detach(), after the parent class's detach().
#pragma once
#include <IOKit/pci/IOPCIDevice.h>

static inline void anaPCIAgain(IOService *driver, IOService *provider)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	// not marked: a driver that was only tried, or a device that goes too. Not at full power: it would look for drivers
	if (!pci || !driver->isInactive() || pci->isInactive() || pci->getPowerState() != kIOPCIDeviceOnState ||
	    pci->getChildEntry(gIOServicePlane))
		return;
	IOService *bridge = pci->getProvider();
	if (!bridge || OSDynamicCast(IOPCIDevice, bridge->getProvider()))
		return;		// a real bridge: the reset works, and it is macOS's to do
	UInt8 cap = 0;
	if (pci->findPCICapability(kIOPCIPCIExpressCapability, &cap) && cap && (pci->configRead32(cap + 4) & (1u << 28)))
		return;		// it can reset itself
	(void)pci->getResources();
}
