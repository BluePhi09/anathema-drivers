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
		*(uint32_t *)(o + 0x24) = 0x8086;	// IOPresentment special-cases Intel (0x8086) and Apple (0x106b)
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
	case 0x711: { // display pipeline capabilities: 6508-byte table query {u32 stream; u32 table type; u32 count}.
	              // IOPresentment asks per table type (0x10 first, 0x8 scaler, 0x4, ...); the reply's count at
	              // +8 must be 1..8. v2: one zeroed entry per table.
		if (!o || osz < 12) return kIOReturnBadArgument;
		uint32_t q[3] = {0, 0, 0};
		if (in && inSize >= 12) memcpy(q, in, 12);
		bzero(o, osz);
		*(uint32_t *)(o + 0) = q[0];
		*(uint32_t *)(o + 4) = q[1];
		*(uint32_t *)(o + 8) = 1;
		if (q[1] == 0x10 && osz >= 0xc + 0x32c) {
			// table 0x10 describes planes, 0x32c bytes each from +0xc: flags @0, blend type @4, a u64 count
			// of 32-byte format records @0x1c, records from @0x24 with a pixel format mask at +0x10.
			// One plane with one format record: mask bit 0 (32-bit ARGB/BGRA, which the VGA framebuffer is)
			uint8_t *plane = o + 0xc;
			*(uint64_t *)(plane + 0x1c) = 1;
			*(uint32_t *)(plane + 0x24 + 0x10) = 0x1;
		}
		if (q[1] == 0x40 && osz >= 0xc + 0x32c) {
			// table 0x40 is the inline buffer (IB). IOPresentment only builds InlineBufferDictionary from an
			// entry with nonzero max height/width, and CoreDisplay calls the capabilities MALFORMED (0x2004,
			// missing key) without it. Entry: flags @0, activation/deactivation latency floats @4/@8,
			// max height @0xc, max width @0x10, AGDC pixel format @0x14.
			uint8_t *ib = o + 0xc;
			*(uint32_t *)(ib + 0x0) = 1;
			*(uint32_t *)(ib + 0xc) = 4096;
			*(uint32_t *)(ib + 0x10) = 4096;
			*(uint32_t *)(ib + 0x14) = 0x1;
		}
		static int logged;
		if (logged++ < 24) IOLog("anathema-agdc: 0x711 table type 0x%x (asked %u entries)\n", q[1], q[2]);
		return kIOReturnSuccess;
	}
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
