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
#include "AnaScanout.h"
#include <IOKit/graphics/IOFramebuffer.h>
// AnathemaGA.cpp
bool anathemaDisplayPipesOn(IOService *pci);
bool anathemaNouveauCard(IOService *pci, uint32_t waitMs);
bool anathemaScanoutTiming(IOService *fb, AnaScanoutTiming *t);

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
	// NVIDIA: only a card AnathemaNouveau drives, once all its heads exist (0x980 lists them when this start asks, and
	// IOPresentment never asks again; gpu-cleanroom spec 19 section 8). NVClean's cards and IONDRV's: not ours.
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (pci && pci->configRead16(kIOPCIConfigVendorID) == 0x10de && !anathemaNouveauCard(provider, 60000)) {
		IOLog("anathema-agdc: NVIDIA card on %s is not AnathemaNouveau's: no AGDC from us\n", provider->getName());
		return false;
	}
	// the Zenbook's Radeon (1002:150e): only with the display path opted in, as AnathemaGA.cpp does
	uint32_t anametal = 0;
	if (pci && pci->configRead32(kIOPCIConfigVendorID) == 0x150e1002 &&
	    (!PE_parse_boot_argn("anametal", &anametal, sizeof anametal) || anametal != 1))
		return false;
	bool ok = AppleGraphicsDeviceControl::start(provider);
	IOLog("anathema-agdc: start on %s -> %d\n", provider->getName(), ok);
	return ok;
}

// the framebuffers on the same PCI device (IONDRVFramebuffer's one, AnathemaFB's, one per output on virtio-gpu, or
// AnathemaNouveau's, one per head), ordered by their AnathemaFBHead property (AnathemaFB's output 0 has none). The
// order is fixed for the driver's life: a position is the stream id and the display-pipe index (spec 19 4.2).
static uint32_t siblingFramebuffers(IOService *pci, IOService **out, uint32_t max)
{
	uint32_t n = 0;
	OSIterator *it = pci->getChildIterator(gIOServicePlane);
	if (it) {
		while (OSObject *o = it->getNextObject()) {
			IOService *s = OSDynamicCast(IOService, o);
			if (s && s->metaCast("IOFramebuffer") && n < max) out[n++] = s;
		}
		it->release();
	}
	auto headOf = [](IOService *s) -> uint32_t {
		OSNumber *h = OSDynamicCast(OSNumber, s->getProperty("AnathemaFBHead"));
		return h ? h->unsigned32BitValue() : 0;
	};
	for (uint32_t i = 1; i < n; i++)
		for (uint32_t j = i; j > 0 && headOf(out[j]) < headOf(out[j - 1]); j--) {
			IOService *t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
		}
	return n;
}

IOReturn AnathemaAGDC::vendorDeviceAttribute(uint32_t attribute, unsigned long *in, unsigned long inSize,
                                             unsigned long *out, unsigned long *outSize, void *task)
{
	unsigned long osz = outSize ? *outSize : 0;
	IOLog("anathema-agdc: attribute 0x%x in %p/%lu (first %lx) out %p/%lu\n", attribute, in, inSize,
	      (in && inSize >= 8) ? in[0] : 0UL, out, osz);
	uint8_t *o = (uint8_t *)out;
	// An NVIDIA card (AnathemaNouveau's: start let no other through) gets spec 19's answers in full. virtio-gpu and Bochs
	// keep the ones their boot tests were made with (vendor 0x8086; 0x3, 0x5 and 0x713 unsupported) until someone
	// boots them with the full set.
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, getProvider());
	const bool nvidia = pci && pci->configRead16(kIOPCIConfigVendorID) == 0x10de;
	switch (attribute) {
	case 0x1: // kAGDCVendorInfo: {u32 version; char vendor[32]; u32 id @0x24; u32 type @0x28}. type 2: no platform-ID check
		if (!o || osz < 44) return kIOReturnBadArgument;
		bzero(o, osz);
		*(uint32_t *)(o + 0x0) = 1;     // never 0x10000 with type 1: CoreDisplay's "integrated Intel" (spec 19 4.1)
		strlcpy((char *)o + 4, "Anathema", 32);
		// only 0x106B (Apple) is checked by IOPresentment; any other id is just logged (spec 19 4.1)
		*(uint32_t *)(o + 0x24) = nvidia ? 0x10de : 0x8086;
		*(uint32_t *)(o + 0x28) = 2;
		*outSize = 44;
		return kIOReturnSuccess;
	case 0x3: // GPU state flags (spec 19 4.6): get = bits 0 and 1, so AppleGPUWrangler adopts this AGDC; set (its init
	          // flags, normally 7) accepted
		if (!nvidia) return kIOReturnUnsupported;
		if (o && osz >= 4) {
			*(uint32_t *)o = 3;
			*outSize = 4;
		} else if (in && inSize >= 4) {
			IOLog("anathema-agdc: GPUWrangler init flags 0x%x\n", *(uint32_t *)in);
		}
		return kIOReturnSuccess;
	case 0x5:   // set, no data, from AppleGPUWrangler for an adopted AGDC (spec 19 4.7)
	case 0x713: // SDP / HDR metadata packet (spec 19 4.5): its result is ignored; nothing to send it to yet
		return nvidia ? kIOReturnSuccess : kIOReturnUnsupported;
	case 0x980: { // kAGDCGPUCapability: framebuffer count @0x30, then the framebuffers from @0x3c as IOService
	              // pointers; AGDC turns them into registry IDs for user space (a registry ID here panics it)
		IOService *fbs[8];
		uint32_t n = siblingFramebuffers(getProvider(), fbs, 8);
		IOLog("anathema-agdc: gpu capability, %u framebuffer(s), first %s id 0x%llx\n", n,
		      n ? fbs[0]->getName() : "none", n ? fbs[0]->getRegistryEntryID() : 0ULL);
		if (!o || osz < 0x44 || !n) return kIOReturnBadArgument;
		if (osz < 0x3c + 8ul * n) n = (uint32_t)((osz - 0x3c) / 8);    // what fits in the reply (osz >= 0x44: n >= 1)
		bzero(o, osz);
		*(uint32_t *)(o + 0x30) = n;
		for (uint32_t i = 0; i < n; i++) *(uint64_t *)(o + 0x3c + 8 * i) = (uint64_t)(uintptr_t)fbs[i];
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
		if (q[1] == 0x02 && osz >= 0xc + 0x32c && anathemaDisplayPipesOn(getProvider())) {
			// table 0x02 is gamma (gpu-cleanroom spec 15): one linear table for plane 0 (plane mask @4), type
			// 0x200 @0x10, values 0.0..1.0 @0x20/@0x24 (floats, as bits), 256 points @0x28. With no entry for plane
			// 0, CoreDisplay logged "Attempting to get capabilities from plane with no gamma"; the tables it now
			// sends with transactions are ignored (identity, the pixels go out unchanged)
			uint8_t *gm = o + 0xc;
			*(uint64_t *)(gm + 0x04) = 1;
			*(uint32_t *)(gm + 0x10) = 0x200;
			*(uint32_t *)(gm + 0x20) = 0x00000000;   // 0.0f
			*(uint32_t *)(gm + 0x24) = 0x3f800000;   // 1.0f
			*(uint64_t *)(gm + 0x28) = 256;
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
	case 0x921: { // logical device capabilities, 176 bytes in/out (u32 device/stream id first). The endpoint
	              // (gpu-cleanroom spec 14): IOPresentment's EndPointDictionary comes only from this reply, and
	              // CoreDisplay skips every display-pipe commit while its active width or height is 0 ("Invalid end
	              // point size"). Filled from the framebuffer's current mode; bit 0 of +8 (gather link capabilities)
	              // stays 0.
		if (!o || osz < 0xb0) return kIOReturnBadArgument;
		uint32_t id = (in && inSize >= 4) ? *(uint32_t *)in : 0;
		bzero(o, 0xb0);
		*(uint32_t *)o = id;
		if (!anathemaDisplayPipesOn(getProvider())) {    // no display pipes (std VGA, IONDRV, switches off): the id only, as before
			*outSize = 0xb0;
			return kIOReturnSuccess;
		}
		IOService *fbs[8];
		uint32_t n = siblingFramebuffers(getProvider(), fbs, 8);
		IOFramebuffer *fb = n ? OSDynamicCast(IOFramebuffer, fbs[id < n ? id : 0]) : nullptr;
		IODisplayModeID mode = 0;
		IOIndex depth = 0;
		IOTimingInformation t;
		IOPixelInformation px;
		bzero(&t, sizeof t);
		bzero(&px, sizeof px);
		bool haveMode = fb && fb->getCurrentDisplayMode(&mode, &depth) == kIOReturnSuccess;
		bool haveTiming = haveMode && fb->getTimingInfoForDisplayMode(mode, &t) == kIOReturnSuccess &&
		                  (t.flags & kIODetailedTimingValid) && t.detailedInfo.v2.pixelClock &&
		                  t.detailedInfo.v2.horizontalActive && t.detailedInfo.v2.verticalActive &&
		                  !(t.flags & kIOScalingInfoValid);
		bool havePixels = haveMode && fb->getPixelInformation(mode, depth, kIOFBSystemAperture, &px) == kIOReturnSuccess;
		const IODetailedTimingInformationV2 &d = t.detailedInfo.v2;
		uint32_t w = 0, h = 0;
		// the head's live timing from its framebuffer's contract where it has one (AnathemaNouveau), read in one go
		// with its mode (spec 14: answered again with the current mode at every capability refresh)
		AnaScanoutTiming st;
		const bool haveOp = fb && anathemaScanoutTiming(fb, &st);
		if (haveOp) {
			w = st.width;
			h = st.height;
			if (st.pixelClock && w && h) {
				*(uint64_t *)(o + 0x2c) = st.pixelClock;
				*(uint64_t *)(o + 0x34) = st.pixelClock;
				*(uint64_t *)(o + 0x3c) = st.pixelClock;
				*(uint32_t *)(o + 0x48) = st.hBlank;
				*(uint32_t *)(o + 0x4c) = st.hSyncOffset;
				*(uint32_t *)(o + 0x50) = st.hSyncWidth;
				*(uint32_t *)(o + 0x58) = st.vBlank;
				*(uint32_t *)(o + 0x5c) = st.vSyncOffset;
				*(uint32_t *)(o + 0x60) = st.vSyncWidth;
			}
		} else if (haveTiming) {
			// a full timing: clock, active and blanking together, so the derived refresh is the real one
			w = d.horizontalActive;
			h = d.verticalActive;
			*(uint64_t *)(o + 0x2c) = d.pixelClock;
			*(uint64_t *)(o + 0x34) = d.minPixelClock ? d.minPixelClock : d.pixelClock;
			*(uint64_t *)(o + 0x3c) = d.maxPixelClock ? d.maxPixelClock : d.pixelClock;
			*(uint32_t *)(o + 0x48) = d.horizontalBlanking;
			*(uint32_t *)(o + 0x4c) = d.horizontalSyncOffset;
			*(uint32_t *)(o + 0x50) = d.horizontalSyncPulseWidth;
			*(uint32_t *)(o + 0x58) = d.verticalBlanking;
			*(uint32_t *)(o + 0x5c) = d.verticalSyncOffset;
			*(uint32_t *)(o + 0x60) = d.verticalSyncPulseWidth;
		} else if (havePixels) {
			// no usable timing (IONDRV, a scaled mode): the active size only, clock and blanking 0, so
			// IOPresentment keeps its 60 Hz default instead of deriving 0 Hz
			w = (uint32_t)px.activeWidth;
			h = (uint32_t)px.activeHeight;
		}
		*(uint32_t *)(o + 0x44) = w;
		*(uint32_t *)(o + 0x54) = h;
		*outSize = 0xb0;
		static int logged;
		if (logged++ < 8)
			IOLog("anathema-agdc: logical device %u: %s mode %d: endpoint %ux%u, %s, clock %llu Hz, blanking %u/%u\n", id,
			      fb ? fb->getName() : "no framebuffer", (int)mode, w, h,
			      haveOp ? (st.flags & kAnaTimingOnline ? "head timing" : "head timing (offline)")
			             : haveTiming ? "timing" : havePixels ? "active size only" : "nothing",
			      haveOp ? st.pixelClock : haveTiming ? d.pixelClock : 0ull,
			      haveOp ? st.hBlank : haveTiming ? d.horizontalBlanking : 0, haveOp ? st.vBlank : haveTiming ? d.verticalBlanking : 0);
		return kIOReturnSuccess;
	}
	default:
		return kIOReturnUnsupported;
	}
}
