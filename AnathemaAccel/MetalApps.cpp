// SPDX-License-Identifier: MIT
// AnathemaMetalApps: Metal for programs on PCs whose graphics card has no Metal of ours (plain VGA, the firmware's picture, a
// card without a driver). Such a PC draws its desktop in software, and that stays so; but programs that can't work without
// Metal at all (Maps, Weather, Preview's pictures ...) get it here, drawn by the processor.
//
// Metal.framework looks for registered services of the class IOAccelerator and loads the bundle their MetalPluginName names. The
// layer works through Vulkan and asks the service for nothing. This one hangs on IOResources: it has no display and no pipes, so
// WindowServer, which pairs a display with the accelerator on the display's own PCI device, never sees it. Who gets a device
// is decided by the layer's gate (metal/runtime/gate.m): never the desktop, only the programs on its list.
//
// Exactly one side names the layer: an AnathemaGA with Metal on, or this service (anaMetalAppsNames in metal_policy.h).
#include <IOKit/IOLib.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <pexpert/pexpert.h>
#include "metal_policy.h"

class AnathemaMetalApps : public IOAccelerator {
	OSDeclareDefaultStructors(AnathemaMetalApps)
	bool named = false;
public:
	bool start(IOService *provider) override;
	void name(bool on);
};
OSDefineMetaClassAndStructors(AnathemaMetalApps, IOAccelerator)

static IOLock *gLock = IOLockAlloc();
static AnathemaMetalApps *gApps; // the only one: IOResources is there once, and it is never stopped
static uint32_t gCards;          // accelerators that name the layer themselves

void AnathemaMetalApps::name(bool on)
{
	if (on == named) return;
	named = on;
	if (!on) {
		removeProperty("MetalPluginName");
		removeProperty("MetalPluginClassName");
		IOLog("anathema-metalapps: a graphics card has Metal: not needed\n");
		return;
	}
	setProperty("MetalPluginName", kAnaMetalPlugin);
	setProperty("MetalPluginClassName", "AnathemaMetalDevice");
	IOLog("anathema-metalapps: no graphics card has Metal: " kAnaMetalPlugin " named for programs, the desktop stays in software\n");
	registerService(); // only now: a PC whose card has Metal never sees this service
}

// AnathemaGA.cpp: one of its accelerators names the layer, or no longer does
void anathemaMetalCard(bool has)
{
	IOLockLock(gLock);
	if (has) gCards++;
	else if (gCards) gCards--;
	if (gApps) gApps->name(anaMetalAppsNames(false, gCards));
	IOLockUnlock(gLock);
}

bool AnathemaMetalApps::start(IOService *provider)
{
	uint32_t metal = 0;
	const bool hasArg = PE_parse_boot_argn("anametal", &metal, sizeof metal);
	if (!anaMetalAppsNames(hasArg, 0)) return false;
	// built against the SDK's headers: with other sizes in this kernel our field would lie in the family's
	if (IOAccelerator::metaClass->getClassSize() != sizeof(IOAccelerator)) {
		IOLog("anathema-metalapps: IOAccelerator is 0x%x bytes in this kernel, 0x%x in our headers: not starting\n",
		      IOAccelerator::metaClass->getClassSize(), (unsigned)sizeof(IOAccelerator));
		return false;
	}
	if (!IOAccelerator::start(provider)) return false;
	IOLockLock(gLock);
	gApps = this;
	name(anaMetalAppsNames(hasArg, gCards));
	IOLockUnlock(gLock);
	return true;
}
