// SPDX-License-Identifier: MIT
// Metal for programs on PCs whose graphics card has no Metal of ours (plain VGA, the firmware's picture, a card without a
// driver). Such a PC draws its desktop in software, and that stays so; but programs that can't work without Metal at all (Maps,
// Weather, Preview's pictures ...) get it here, drawn by the processor.
//
// Metal.framework looks for registered services of the class IOAccelerator and loads the bundle their MetalPluginName names. The
// layer works through Vulkan and asks that service for nothing. Exactly one service names it (anaAppsNamer in metal_policy.h): an
// AnathemaGA with Metal of its own; else the display's AnathemaGA, without pipes and without the accelerated state, so WindowServer
// goes on as before; else AnathemaMetalApps on the display's PCI device (the firmware's picture, a card without a driver); else
// AnathemaMetalApps on IOResources, without a display. On a card AnathemaGA is going to decide about, there is nothing of ours before it
// has (anaAcceleratorToCome): macOS keeps the first accelerator it finds on a card. Nor is it enough not to register ours: an IOAccelerator
// that only stands there keeps the family's display machine of AnathemaGA from ever finding the card's framebuffer (no pipe, WindowServer
// aborts; RTX 3070, 2026-12-24). So no personality matches cards; ours is made when it is wanted (onCard). Who then gets a device is decided
// by the layer's gate (metal/runtime/gate.m): never the desktop, only the programs on its list.
#include <IOKit/IOLib.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
#include <kern/thread_call.h>
#include "metal_policy.h"
#include "../shared/intel_desk.h"
#include "../shared/radeon_desk.h"

class AnathemaMetalApps : public IOAccelerator {
	OSDeclareDefaultStructors(AnathemaMetalApps)
public:
	bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(AnathemaMetalApps, IOAccelerator)

static IOLock *gLock = IOLockAlloc();
static uint32_t gCards;                                 // accelerators with Metal of their own
static bool gNoLayer;
static IOService *gNub, *gDisplay, *gNamed;             // ours are never stopped; an accelerator says when it goes (anathemaMetalGone)
static IOService *gOnCard, *gScreen;                    // our service on a graphics card, made by decide(); the card that shows the first framebuffer
static struct { IOService *pci; bool named, decided; } gAccel[8];       // graphics cards; the framebuffer names AnathemaGA; AnathemaGA has decided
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
static void lookAgain();
static bool toCome()                                    // on any card: a second one with Metal is the one device there is then
{
	bool any = false;
	for (auto &c : gAccel)
		if (IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, c.pci)) {
			// in this order: the key is set before the wait ends
			const bool waits = pci->getProperty(kIntelDeskWait) == kOSBooleanTrue || pci->getProperty(kRadeonDeskWait) == kOSBooleanTrue,
			           key = pci->getProperty(kAnaIntelKey) || pci->getProperty(kRadeonGPUKey);
			const uint32_t id = pci->configRead32(kIOPCIConfigVendorID);
			uint32_t v = 0;
			const bool vmware = anaVMware3D(id, PE_parse_boot_argn(kAnaVMwareArg, &v, sizeof v), v);
			any |= anaAcceleratorToCome(id, c.named, c.decided, waits, key || vmware);
			if (waits) lookAgain();         // nobody calls when it is over
		}
	return any;
}

static IOService *onCard(IOService *pci) // with the lock
{
	AnathemaMetalApps *s = new AnathemaMetalApps;
	if (!s) return nullptr;
	bool ok = s->init();
	if (ok) {
		s->setName("AnathemaMetalApps");
		// a client without a category counts as the card's driver, and no other could start there
		s->setProperty("IOMatchCategory", "AnathemaMetalApps");
		s->setProperty("IOAccelIndex", 0ull, 32); // GPUWrangler pairs a card with its accelerator through this
		ok = s->attach(pci);
		if (ok && !s->start(pci)) { s->detach(pci); ok = false; }
	}
	s->release(); // the card holds it now
	return ok ? s : nullptr;
}

static void decide() // with the lock
{
	uint32_t arg = 0;
	const bool wait = toCome();
	const AnaAppsNamer who = anaAppsNamer(PE_parse_boot_argn("anametal", &arg, sizeof arg), gCards, gNoLayer, gDisplay, gScreen && !wait,
	                                      gNoDisplay && !gScreen && !wait ? gNub : nullptr);
	if (who == kAnaAppsDisplayNub && !gOnCard) gOnCard = onCard(gScreen);
	IOService *want = who == kAnaAppsDisplay ? gDisplay : who == kAnaAppsDisplayNub ? gOnCard : who == kAnaAppsNub ? gNub : nullptr;
	if (want == gNamed) return;
	if (gNamed && gNamed->getProperty(kAnaMetalAppsKey)) {
		gNamed->removeProperty("MetalPluginName");
		gNamed->removeProperty("MetalPluginClassName");
		gNamed->removeProperty(kAnaMetalAppsKey);
		// one of ours that was registered goes away: macOS would go on pairing that card with it
		if (gNamed != gDisplay) {
			if (gOnCard == gNamed) gOnCard = nullptr;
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

static void lookAgain() // with the lock
{
	static thread_call_t call;                      // for good
	if (!call) call = thread_call_allocate([](thread_call_param_t, thread_call_param_t) {
		IOLockLock(gLock);
		decide();
		IOLockUnlock(gLock);
	}, nullptr);
	uint64_t at;
	clock_interval_to_deadline(500, kMillisecondScale, &at);
	if (call) thread_call_enter_delayed(call, at);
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
// this accelerator is being freed: never touched again. (The next one that comes names the layer again.)
void anathemaMetalGone(IOService *accel)
{
	IOLockLock(gLock);
	if (gDisplay == accel) gDisplay = nullptr;
	if (gNamed == accel) gNamed = nullptr;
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
			// AnathemaNouveau's names nothing, but AnathemaGA comes there too, once all its heads are there
			if ((t && anaAcceleratorNamed(t->getCStringNoCopy())) || fb->metaCast("AnathemaNouveauFB")) note(pci, true, false);
			OSSafeReleaseNULL(types);
			if (!gScreen) gScreen = pci;
			decide();
			IOLockUnlock(gLock);
			break;
		}
	return true;
}

static bool graphicsCard(void *, void *, IOService *pci, IONotifier *)
{
	IOLockLock(gLock);
	note(pci, false, false);
	decide();
	IOLockUnlock(gLock);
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
	if (OSDynamicCast(IOPCIDevice, provider)) return true; // made by onCard(), which has the lock
	IOLockLock(gLock);
	gNub = this;
	decide();
	IOLockUnlock(gLock);
	// for good, like this service: which cards there are, and which one shows the picture. Without the lock: they call back at once for those
	// already there. The cards first: a framebuffer must not be decided about before the card it is on, or another one, is known
	static bool once;
	if (once) return true;
	once = true;
	if (OSDictionary *cards = serviceMatching("IOPCIDevice")) {
		if (OSString *cls = OSString::withCString("0x03000000&0xff000000")) {
			cards->setObject("IOPCIClassMatch", cls);
			cls->release();
			addMatchingNotification(gIOFirstPublishNotification, cards, graphicsCard, nullptr, nullptr, 0);
		}
		cards->release();
	}
	addMatchingNotification(gIOFirstPublishNotification, serviceMatching("IOFramebuffer"), framebuffer, nullptr, nullptr, 0);
	thread_call_t call = thread_call_allocate(noDisplay, nullptr);  // for good, like the notification
	uint64_t at;
	clock_interval_to_deadline(kAnaAppsNoDisplaySeconds, kSecondScale, &at);
	if (call) thread_call_enter_delayed(call, at);
	return true;
}
