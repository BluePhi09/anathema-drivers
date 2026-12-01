// AnathemaAccel: stage 1 of a display path for macOS 27 on an unaccelerated framebuffer (QEMU -vga std).
// 27's WindowServer presents only through IOPresentment, whose device map needs an IOAccelerator for the GPU
// (GPUWrangler reports acc=0 for the VGA device and the map fails). This stage only publishes an IOAccelerator
// on the VGA PCI device, to see what GPUWrangler and IOPresentment ask for next.
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/graphics/IOAccelerator.h>

class AnathemaAccel : public IOAccelerator {
	OSDeclareDefaultStructors(AnathemaAccel)
public:
	bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(AnathemaAccel, IOAccelerator)

bool AnathemaAccel::start(IOService *provider)
{
	if (!IOAccelerator::start(provider))
		return false;
	IOAccelID id = 0;
	IOReturn r = IOAccelerator::createAccelID(0, &id);
	setProperty("IOAccelIndex", (unsigned long long)0, 32);
	setProperty("IOAccelRevision", (unsigned long long)2, 32);
	setProperty("IOAccelTypes", "IOService:/AnathemaAccel");
	IOLog("anathema-accel: start on %s, accel id %d (0x%x)\n", provider->getName(), (int)id, r);
	registerService();
	return true;
}

// ---- stage 2: an AGDC service for the GPU, so IOPresentment's device map finds one. The vendor hook logs
// every attribute it is asked for and answers unsupported, to learn what IOPresentment needs.
#include "AGDC.h"

class AnathemaAGDC : public AppleGraphicsDeviceControl {
	OSDeclareDefaultStructors(AnathemaAGDC)
public:
	bool start(IOService *provider) override;
	IOReturn vendorDeviceAttribute(uint32_t attribute, unsigned long *in, unsigned long inSize, unsigned long *out,
	                               unsigned long *outSize, void *task) override;
};

OSDefineMetaClassAndStructors(AnathemaAGDC, AppleGraphicsDeviceControl)

bool AnathemaAGDC::start(IOService *provider)
{
	bool ok = AppleGraphicsDeviceControl::start(provider);
	IOLog("anathema-agdc: start on %s -> %d\n", provider->getName(), ok);
	return ok;
}

// the framebuffer that IONDRVFramebuffer drives on the same PCI device
static IOService *siblingFramebuffer(IOService *pci)
{
	IOService *fb = nullptr;
	OSIterator *it = pci->getChildIterator(gIOServicePlane);
	if (it) {
		while (OSObject *o = it->getNextObject()) {
			IOService *s = OSDynamicCast(IOService, o);
			if (s && s->metaCast("IOFramebuffer")) { fb = s; break; }
		}
		it->release();
	}
	return fb;
}

IOReturn AnathemaAGDC::vendorDeviceAttribute(uint32_t attribute, unsigned long *in, unsigned long inSize,
                                             unsigned long *out, unsigned long *outSize, void *task)
{
	unsigned long osz = outSize ? *outSize : 0;
	IOLog("anathema-agdc: attribute 0x%x in %p/%lu (first %lx) out %p/%lu\n", attribute, in, inSize,
	      (in && inSize >= 8) ? in[0] : 0UL, out, osz);
	uint8_t *o = (uint8_t *)out;
	switch (attribute) {
	case 0x1: // kAGDCVendorInfo: {u32 version; char vendor[32]; u32 id @0x24; u32 type @0x28}. type 2: no platform-ID check
		if (!o || osz < 44) return kIOReturnBadArgument;
		bzero(o, osz);
		*(uint32_t *)(o + 0x0) = 1;
		strlcpy((char *)o + 4, "Anathema", 32);
		*(uint32_t *)(o + 0x24) = 0x1234;
		*(uint32_t *)(o + 0x28) = 2;
		*outSize = 44;
		return kIOReturnSuccess;
	case 0x980: { // kAGDCGPUCapability: framebuffer count @0x30, then the framebuffers from @0x3c as IOService
	              // pointers; AGDC turns them into registry IDs for user space (a registry ID here panics it)
		IOService *fb = siblingFramebuffer(getProvider());
		IOLog("anathema-agdc: gpu capability, framebuffer %s id 0x%llx\n", fb ? fb->getName() : "none",
		      fb ? fb->getRegistryEntryID() : 0ULL);
		if (!o || osz < 0x44 || !fb) return kIOReturnBadArgument;
		bzero(o, osz);
		*(uint32_t *)(o + 0x30) = 1;
		*(uint64_t *)(o + 0x3c) = (uint64_t)(uintptr_t)fb;
		return kIOReturnSuccess;
	}
	case 0x2001:
		return kIOReturnSuccess;
	case 0x921: // logical device capabilities, 176 bytes in/out (u32 device/stream id first). v1: keep the id,
	            // report nothing else; bit 0 of byte 8 would ask IOPresentment to gather link capabilities
		if (!o || osz < 0xb0) return kIOReturnBadArgument;
		{
			uint32_t id = (in && inSize >= 4) ? *(uint32_t *)in : 0;
			bzero(o, 0xb0);
			*(uint32_t *)o = id;
		}
		*outSize = 0xb0;
		return kIOReturnSuccess;
	default:
		return kIOReturnUnsupported;
	}
}
