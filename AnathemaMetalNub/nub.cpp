// SPDX-License-Identifier: MIT
// AnathemaMetalNub: an accelerator without a display that names the Metal layer (AnathemaMetal-MARK.bundle), for tests and
// single programs on a GPU whose display path does not offer Metal yet. Off unless the boot-arg anametal is 1.
//
// Metal.framework looks for services of the class IOAccelerator and loads the bundle their MetalPluginName names. The
// Metal layer itself works through Vulkan and asks this service for nothing, so it has no user clients. It has no
// display either: WindowServer pairs a display with the accelerator on the display's own PCI device, so the desktop
// goes on being drawn as without it, and the layer's own gate gives a device only to programs that opt in.
// An AnathemaGA that names the plugin is the better place for it: this one then stays away, or leaves.
#include <IOKit/IOLib.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>

static bool namesPlugin(IOService *s)
{
	OSString *p = OSDynamicCast(OSString, s->getProperty("MetalPluginName"));
	return p && !strncmp(p->getCStringNoCopy(), "AnathemaMetal", 13);
}

class AnathemaMetalNub : public IOAccelerator {
	OSDeclareDefaultStructors(AnathemaMetalNub)
	// An AnathemaGA that is already there is told of before addMatchingNotification returns, and stop() can run on another
	// thread before start() has kept the notifier: whoever comes second removes it, else it calls into freed memory later.
	static IONotifier *const kStopped;
	IONotifier *volatile notifier = nullptr;
	static bool gaPublished(void *target, void *, IOService *ga, IONotifier *);
public:
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
};
OSDefineMetaClassAndStructors(AnathemaMetalNub, IOAccelerator)
IONotifier *const AnathemaMetalNub::kStopped = (IONotifier *)1;

bool AnathemaMetalNub::start(IOService *provider)
{
	uint32_t metal = 0;
	// only 1: 2 (a device for every program) is for images whose display path composites with Metal
	if (!PE_parse_boot_argn("anametal", &metal, sizeof metal) || metal != 1) return false;
	// built against MacKernelSDK's headers, not this kernel's: with other sizes our fields would lie in the family's
	if (IOAccelerator::metaClass->getClassSize() != sizeof(IOAccelerator) || IOService::metaClass->getClassSize() != sizeof(IOService)) {
		IOLog("anathema-mnub: IOAccelerator is 0x%x bytes in this kernel, 0x%x in our headers: not starting\n",
		      IOAccelerator::metaClass->getClassSize(), (unsigned)sizeof(IOAccelerator));
		return false;
	}
	bool there = false;
	if (OSIterator *it = getMatchingServices(serviceMatching("AnathemaGA"))) {
		while (IOService *ga = OSDynamicCast(IOService, it->getNextObject())) there = there || namesPlugin(ga);
		it->release();
	}
	if (there) {
		IOLog("anathema-mnub: AnathemaGA names the Metal plugin: not needed\n");
		return false;
	}
	if (!IOAccelerator::start(provider)) return false;
	setProperty("MetalPluginName", "AnathemaMetal-" ANA_METAL_MARK);
	setProperty("MetalPluginClassName", "AnathemaMetalDevice");
	IOLog("anathema-mnub: Metal plugin AnathemaMetal named, no display, registry id 0x%llx\n", getRegistryEntryID());
	registerService();
	IONotifier *n = addMatchingNotification(gIOPublishNotification, serviceMatching("AnathemaGA"), gaPublished, this, nullptr, 0);
	if (n && !__sync_bool_compare_and_swap(&notifier, nullptr, n)) n->remove();
	return true;
}

void AnathemaMetalNub::stop(IOService *provider)
{
	IONotifier *n = __sync_lock_test_and_set(&notifier, kStopped);
	if (n && n != kStopped) n->remove();
	IOAccelerator::stop(provider);
}

bool AnathemaMetalNub::gaPublished(void *target, void *, IOService *ga, IONotifier *)
{
	AnathemaMetalNub *me = (AnathemaMetalNub *)target;
	if (namesPlugin(ga)) {
		IOLog("anathema-mnub: %s names the Metal plugin: leaving\n", ga->getName());
		me->removeProperty("MetalPluginName");
		me->removeProperty("MetalPluginClassName");
		me->terminate();
	}
	return true;
}
