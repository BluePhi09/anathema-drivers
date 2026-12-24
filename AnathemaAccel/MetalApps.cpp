// SPDX-License-Identifier: MIT
// Metal for programs on PCs whose graphics card has no Metal of ours (plain VGA, the firmware's picture, a card without a
// driver). Such a PC draws its desktop in software, and that stays so; but programs that can't work without Metal at all (Maps,
// Weather, Preview's pictures ...) get it here, drawn by the processor.
//
// Metal.framework looks for registered services of the class IOAccelerator and loads the bundle their MetalPluginName names. The
// layer works through Vulkan and asks that service for nothing. Exactly one service names it (anaAppsNamer in metal_policy.h): an
// AnathemaGA with Metal of its own; else the display's AnathemaGA, without pipes and without the accelerated state, so WindowServer
// goes on as before; else AnathemaMetalApps, which hangs on IOResources and has no display. Who then gets a device is decided
// by the layer's gate (metal/runtime/gate.m): never the desktop, only the programs on its list.
#include <IOKit/IOLib.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <pexpert/pexpert.h>
#include "metal_policy.h"

class AnathemaMetalApps : public IOAccelerator {
	OSDeclareDefaultStructors(AnathemaMetalApps)
public:
	bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(AnathemaMetalApps, IOAccelerator)

static IOLock *gLock = IOLockAlloc();
static uint32_t gCards;                                 // accelerators with Metal of their own
static bool gNoLayer;
static IOService *gNub, *gDisplay, *gNamed;             // none of them is ever stopped

static void decide() // with the lock
{
	uint32_t arg = 0;
	const AnaAppsNamer who = anaAppsNamer(PE_parse_boot_argn("anametal", &arg, sizeof arg), gCards, gNoLayer, gDisplay, gNub);
	IOService *want = who == kAnaAppsDisplay ? gDisplay : who == kAnaAppsNub ? gNub : nullptr;
	if (want == gNamed) return;
	if (gNamed && gNamed->getProperty(kAnaMetalAppsKey)) {
		gNamed->removeProperty("MetalPluginName");
		gNamed->removeProperty("MetalPluginClassName");
		gNamed->removeProperty(kAnaMetalAppsKey);
	}
	gNamed = want;
	if (!want) {
		IOLog("anathema-metalapps: %s\n", gNoLayer ? "the Metal layer is not installed" : "a graphics card has Metal: not needed");
		return;
	}
	if (!want->getProperty("IOAccelRevision")) want->setProperty("IOAccelRevision", 2ull, 32);
	want->setProperty(kAnaMetalAppsKey, true);
	want->setProperty("MetalPluginClassName", "AnathemaMetalDevice");
	want->setProperty("MetalPluginName", kAnaMetalPlugin);
	if (want == gNub) want->registerService(); // only now: a PC that needs no nub never sees one
	IOLog("anathema-metalapps: no graphics card has Metal: " kAnaMetalPlugin " named for programs on %s, the desktop stays in software\n",
	      want == gNub ? "a service without a display" : "the display's accelerator");
}

void anathemaMetalCard(bool has)
{
	IOLockLock(gLock);
	if (has) gCards++;
	else if (gCards) gCards--;
	decide();
	IOLockUnlock(gLock);
}
void anathemaMetalDisplay(IOService *accel)
{
	IOLockLock(gLock);
	if (!gDisplay) gDisplay = accel;
	decide();
	IOLockUnlock(gLock);
}
void anathemaMetalNoLayer()
{
	IOLockLock(gLock);
	gNoLayer = true;
	decide();
	IOLockUnlock(gLock);
}

bool AnathemaMetalApps::start(IOService *provider)
{
	uint32_t arg = 0;
	if (PE_parse_boot_argn("anametal", &arg, sizeof arg) || !IOAccelerator::start(provider)) return false;
	IOLockLock(gLock);
	gNub = this;
	decide();
	IOLockUnlock(gLock);
	return true;
}
