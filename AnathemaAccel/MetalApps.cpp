// SPDX-License-Identifier: MIT
// Metal for programs on PCs whose graphics card has no Metal of ours (plain VGA, the firmware's picture, a card without a
// driver). Such a PC draws its desktop in software, and that stays so; but programs that can't work without Metal at all (Maps,
// Weather, Preview's pictures ...) get it here, drawn by the processor.
//
// Metal.framework looks for registered services of the class IOAccelerator and loads the bundle their MetalPluginName names. The
// layer works through Vulkan and asks that service for nothing. Exactly one service names it (anaAppsNamer in metal_policy.h): an
// AnathemaGA with Metal of its own; else the display's AnathemaGA, without pipes and without the accelerated state, so WindowServer
// goes on as before; else AnathemaMetalApps on the display's PCI device (the firmware's picture, a card without a driver); else
// AnathemaMetalApps on IOResources, without a display. On a card AnathemaGA is going to decide about, nothing of ours is registered before it
// has (anaAcceleratorToCome): macOS keeps the first accelerator it finds on a card. Who then gets a device is decided
// by the layer's gate (metal/runtime/gate.m): never the desktop, only the programs on its list.
#include <IOKit/IOLib.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
#include <kern/thread_call.h>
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
static IOService *gOnCard[8], *gScreen;                 // our services on graphics cards; the card that shows the first framebuffer
static struct { IOService *pci; bool named, decided; } gAccel[8];       // cards whose framebuffer names AnathemaGA, or whose AnathemaGA has decided
static bool gNoDisplay;                                 // kAnaAppsNoDisplaySeconds are over

static void note(IOService *pci, bool named, bool decided) // with the lock
{
	for (auto &c : gAccel)
		if (!c.pci || c.pci == pci) {
			c.pci = pci;
			c.named |= named;
			c.decided |= decided;
			return;
		}
}
static bool toCome(IOService *nub)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, nub->getProvider());
	bool named = false, decided = false;
	for (auto &c : gAccel)
		if (pci && c.pci == pci) { named = c.named; decided = c.decided; }
	return pci && anaAcceleratorToCome(pci->configRead32(kIOPCIConfigVendorID), named, decided);
}

static void decide() // with the lock
{
	uint32_t arg = 0;
	IOService *screen = nullptr;
	bool wait = false;                              // on any card: a second one with Metal is the one device there is then
	for (IOService *s : gOnCard) {
		if (s && s->getProvider() == gScreen) screen = s;
		wait |= s && toCome(s);
	}
	const AnaAppsNamer who = anaAppsNamer(PE_parse_boot_argn("anametal", &arg, sizeof arg), gCards, gNoLayer, gDisplay, wait ? nullptr : screen,
	                                      gNoDisplay && !gScreen && !wait ? gNub : nullptr);
	IOService *want = who == kAnaAppsDisplay ? gDisplay : who == kAnaAppsDisplayNub ? screen : who == kAnaAppsNub ? gNub : nullptr;
	if (want == gNamed) return;
	if (gNamed && gNamed->getProperty(kAnaMetalAppsKey)) {
		gNamed->removeProperty("MetalPluginName");
		gNamed->removeProperty("MetalPluginClassName");
		gNamed->removeProperty(kAnaMetalAppsKey);
		// one of ours that was registered goes away: macOS would go on pairing that card with it
		if (gNamed != gDisplay) {
			for (IOService *&s : gOnCard)
				if (s == gNamed) s = nullptr;
			if (gNub == gNamed) gNub = nullptr;
			gNamed->terminate();
		}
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
	if (want != gDisplay) want->registerService(); // only now: a PC that needs none of ours never sees one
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
// AnathemaGA's start on this card is over: it took the card (then one of the two above came first), or it didn't
void anathemaMetalDecided(IOService *pci)
{
	IOLockLock(gLock);
	note(pci, false, true);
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

static bool framebuffer(void *, void *, IOService *fb, IONotifier *)
{
	for (IORegistryEntry *e = fb; e; e = e->getParentEntry(gIOServicePlane))
		if (IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, e)) {
			IOLockLock(gLock);
			OSObject *types = fb->copyProperty("IOAccelTypes");
			OSString *t = OSDynamicCast(OSString, types);
			if (t && anaAcceleratorNamed(t->getCStringNoCopy())) note(pci, true, false);
			OSSafeReleaseNULL(types);
			if (!gScreen) gScreen = pci;
			decide();
			IOLockUnlock(gLock);
			break;
		}
	return true;
}

static void noDisplay(thread_call_param_t, thread_call_param_t)
{
	IOLockLock(gLock);
	gNoDisplay = true;
	decide();
	IOLockUnlock(gLock);
}

bool AnathemaMetalApps::start(IOService *provider)
{
	uint32_t arg = 0;
	if (PE_parse_boot_argn("anametal", &arg, sizeof arg) || !IOAccelerator::start(provider)) return false;
	const bool card = OSDynamicCast(IOPCIDevice, provider) != nullptr;
	IOLockLock(gLock);
	if (card) {
		setProperty("IOAccelIndex", 0ull, 32); // GPUWrangler pairs a card with its accelerator through this
		for (IOService *&s : gOnCard)
			if (!s) { s = this; break; }
	} else gNub = this;
	decide();
	IOLockUnlock(gLock);
	// for good, like this service: which card shows the picture. Without the lock: it calls back at once for those already there
	static bool once;
	if (card || once) return true;
	once = true;
	addMatchingNotification(gIOFirstPublishNotification, serviceMatching("IOFramebuffer"), framebuffer, nullptr, nullptr, 0);
	thread_call_t call = thread_call_allocate(noDisplay, nullptr);  // for good, like the notification
	uint64_t at;
	clock_interval_to_deadline(kAnaAppsNoDisplaySeconds, kSecondScale, &at);
	if (call) thread_call_enter_delayed(call, at);
	return true;
}
