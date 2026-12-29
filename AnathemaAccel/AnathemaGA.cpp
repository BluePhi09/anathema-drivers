// AnathemaGA: a software IOGraphicsAccelerator2 for an unaccelerated framebuffer (QEMU -vga std), so that
// 27's IOPresentment can create a display pipe. Built with runtime vtables (RuntimeVT.h): only the vendor
// hooks below are ours. Slot numbers and hook names come from the family vtables in KDK 26B131 and Tahoe's
// Intel ICL driver (identical layouts). v1: every hook is a logging stub with the simplest plausible answer.
// Since then: one accelerator per GPU (virtio-gpu, std VGA/IONDRV, an NVIDIA card AnathemaNouveau drives), each with
// its own state, and a display pipe per framebuffer that talks to it through the AnaScanoutOps contract (AnaScanout.h).
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IORangeAllocator.h>
#include <pexpert/pexpert.h>
#include <sys/vnode.h>
#include <sys/proc.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include "RuntimeVT.h"
#include "metal_policy.h"
#include "../shared/radeon_desk.h"
#include "copywindow.h"
#include "dpframe.h"
#include "AnaScanout.h"
#include "../shared/screen_rights.h"

#define FAMILY_VT(sym, mangled) extern "C" const void *const sym[] asm(mangled);
FAMILY_VT(vt_IOGraphicsAccelerator2, "__ZTV22IOGraphicsAccelerator2")
FAMILY_VT(vt_IOAccelEventMachineFast2, "__ZTV24IOAccelEventMachineFast2")
FAMILY_VT(vt_IOAccelDisplayMachine, "__ZTV21IOAccelDisplayMachine")
FAMILY_VT(vt_IOAccelSurface, "__ZTV14IOAccelSurface")
FAMILY_VT(vt_IOAccelResource2, "__ZTV16IOAccelResource2")
FAMILY_VT(vt_IOAccelMemoryMap, "__ZTV16IOAccelMemoryMap")
FAMILY_VT(vt_IOAccelSysMemory, "__ZTV16IOAccelSysMemory")
FAMILY_VT(vt_IOAccelDisplayPipe, "__ZTV18IOAccelDisplayPipe")

// exported family methods called directly
extern "C" bool fam_IOAccelTask_init(void *task, void *accel, unsigned int options, void *allocators)
    asm("__ZN11IOAccelTask4initEP22IOGraphicsAccelerator2jPP16IORangeAllocator");
extern "C" IOFramebuffer *fam_pipe_getFramebuffer(const void *pipe) asm("__ZNK18IOAccelDisplayPipe14getFramebufferEv");
extern "C" IOReturn ndrv_getInformationForDisplayMode(void *fb, IODisplayModeID mode, IODisplayModeInformation *info)
    asm("__ZN17IONDRVFramebuffer28getInformationForDisplayModeEiP24IODisplayModeInformation");
extern "C" void fam_pipe_signalVBLInterrupt(void *pipe, void *ref) asm("__ZN18IOAccelDisplayPipe18signalVBLInterruptEPv");
extern "C" void fam_pipe_signalTransactionInterrupt(void *pipe, void *ref) asm("__ZN18IOAccelDisplayPipe26signalTransactionInterruptEPv");
// the family's memory object over any memory descriptor (gpu-cleanroom spec 09, section 2)
extern "C" void *fam_sysmem_withMemoryDescriptor(void *accel, void *resource, IOMemoryDescriptor *md)
    asm("__ZN16IOAccelSysMemory20withMemoryDescriptorEP22IOGraphicsAccelerator2P16IOAccelResource2P18IOMemoryDescriptor");
extern "C" void *fam_tx_getPlaneIOSurface(const void *tx, unsigned plane, unsigned index)
    asm("__ZNK30IOAccelDisplayPipeTransaction217getPlaneIOSurfaceEjj");
// IOSurface (IOSurface.kext) accessors
extern "C" IOMemoryDescriptor *sfc_getMemoryDescriptor(const void *s) asm("__ZNK9IOSurface19getMemoryDescriptorEv");
extern "C" uint32_t sfc_getWidth(const void *s) asm("__ZNK9IOSurface8getWidthEv");
extern "C" uint32_t sfc_getHeight(const void *s) asm("__ZNK9IOSurface9getHeightEv");
extern "C" uint32_t sfc_getBytesPerRow(const void *s) asm("__ZNK9IOSurface14getBytesPerRowEv");
extern "C" uint32_t sfc_getPixelFormat(const void *s) asm("__ZNK9IOSurface14getPixelFormatEv");
extern "C" uint32_t sfc_getBaseOffset(const void *s) asm("__ZNK9IOSurface13getBaseOffsetEv");
extern "C" uint32_t sfc_getSurfaceID(const void *s) asm("__ZNK9IOSurface12getSurfaceIDEv");
extern "C" uint8_t sfc_getPlaneAddressFormat(const void *s, uint32_t plane) asm("__ZNK9IOSurface21getPlaneAddressFormatEj");
extern "C" uint8_t sfc_getCompressionTypeOfPlane(const void *s, uint32_t plane) asm("__ZNK9IOSurface25getCompressionTypeOfPlaneEj");

ANA_FAMILY_CLASS(IOGraphicsAccelerator2, IOService, 0xdd8)
ANA_FAMILY_CLASS(IOAccelEventMachineFast2, OSObject, 0xd30)
ANA_FAMILY_CLASS(IOAccelDisplayMachine, OSObject, 0x178)
ANA_FAMILY_CLASS(IOAccelSurface, OSObject, 0x1338)
ANA_FAMILY_CLASS(IOAccelResource2, OSObject, 0x180)
ANA_FAMILY_CLASS(IOAccelMemoryMap, OSObject, 0x118)
ANA_FAMILY_CLASS(IOAccelSysMemory, OSObject, 0x198)
ANA_FAMILY_CLASS(IOAccelDisplayPipe, IOService, 0x318)

#define ANA_SUBCLASS(name, family)                                                                 \
	class name : public family {                                                               \
		OSDeclareDefaultStructors(name)                                                    \
	public:                                                                                    \
		void installVT();                                                                  \
	};
// The accelerator, one per GPU (PCI device). Everything that used to be a global of the one accelerator is here, so two
// GPUs (two AnathemaNouveau cards, or one next to virtio-gpu) each have their own. The family's part ends at 0xdd8.
struct GAState {
	IOPCIDevice *pci;
	uint32_t pciID;                 // vendor and device, as config space reads them
	// the Metal layer is offered here, as at start (metal_policy.h: by default on a 3D side, or anametal on a GPU with
	// the display path: virtio-gpu, an AnathemaNouveau card); metalOn() also follows the turn-off
	bool metal;
	// The GPU display path's pipes at start (pipesOn(): IOAccelDisplayPipeCapabilities, type-4 clients): virtio-gpu with
	// Metal on and anaiop not 0, an AnathemaNouveau card with Metal on and anaiop >= 1. A pipe makes CoreDisplay keep
	// IOPresentment on and present through it; until our pipe really scans out, that froze std VGA displays with
	// IOPresentment on (Metal team, std-iop A-E). Without a pipe CoreDisplay says "no display pipes are present" and goes
	// back to the framebuffer by itself.
	bool pipes;
	bool nouveau;                   // an NVIDIA card AnathemaNouveau drives
	bool intel;                     // an Intel GPU: AnathemaHSW's engine, AnathemaFB's screen
	bool metalOff;                  // "AnathemaMetalOff" seen on the PCI device: metal and pipes off from then on
	bool counted;                   // MetalApps counts this card as one with Metal
	volatile UInt32 left;           // MetalApps knows that this card has no Metal any more (metalLeft)
	bool layerLooked;               // the Metal layer was looked for (metal_policy.h anaPipeOpenLooksForLayer)
	IOBufferMemoryDescriptor *stamps;
	// the software VBL (framebuffers without a hardware 'vbl ') and the pipes' flip polls run on this loop
	IOWorkLoop *loop;
	IOTimerEventSource *vblTimer;
	void *vblPipe;                  // the pipe the software VBL signals (the first one without a hardware VBL)
	uint64_t vblTicks, vblPeriodNS, vblNext;
	uint32_t opened[64], refused[64];   // user clients by type (AnathemaGAClientOpens)
	volatile SInt32 wsPid;          // the WindowServer that has the pipes, since when, gFrames at that time, and how many
	uint64_t wsSince, wsFramesAt;   // before it failed (countWindowServers)
	uint32_t wsFailed;
};
class AnathemaGA : public IOGraphicsAccelerator2 {
	OSDeclareDefaultStructors(AnathemaGA)
public:
	void installVT();
	GAState st;
};
class AnaEventMachine : public IOAccelEventMachineFast2 {
	OSDeclareDefaultStructors(AnaEventMachine)
public:
	void installVT();
	IOBufferMemoryDescriptor *stampPage;    // this machine's stamps (one page set per accelerator, not shared)
};
ANA_SUBCLASS(AnaDisplayMachine, IOAccelDisplayMachine)
ANA_SUBCLASS(AnaSurface, IOAccelSurface)
ANA_SUBCLASS(AnaResource, IOAccelResource2)
ANA_SUBCLASS(AnaMemoryMap, IOAccelMemoryMap)
ANA_SUBCLASS(AnaSysMemory, IOAccelSysMemory)

// The display pipe's own state (one pipe per framebuffer, i.e. per head). The family's part ends at 0x318.
struct AnaScanout {
	IOMemoryMap *vram;
	uint8_t *base;
	uint32_t width, height, rowBytes, depthBytes;
	uint64_t size;                  // bytes mapped at base
};
struct DPState {
	AnathemaGA *ga;                 // the accelerator this pipe belongs to
	IOFramebuffer *fb;
	const AnaScanoutOps *ops;       // the framebuffer's contract (AnaScanout.h), or legacyOps for one without it
	bool contract;                  // ops came from the framebuffer
	AnaScanout sc;                  // CPU mapping of the scan-out memory, for frames the framebuffer does not take
	uint64_t flipSeq;               // the live transaction's frame, until the framebuffer says it is shown (0: none)
	uint64_t flipAt;                // when that frame was handed over
	bool flipWaited;                // it was not done yet when the family first asked
	uint64_t perfAt;                // performTransaction of the live transaction
	AnaHeld<OSObject> held;         // the live transaction's surface, held back while the GPU still draws it (dp_showHeld)
	IOLock *showLock;               // one thread at a time shows a frame here (null, no memory: no frame is held)
	uint64_t heldMark, heldAt;      // the newest submission into its surface when it came, and when
	IOWorkLoop *loop;               // the accelerator's, with a reference: the poll is taken off it at the end
	IOTimerEventSource *txPoll;     // asks done() until the frame is shown (on the accelerator's loop)
	thread_call_t announce;
	int announceTries;
	uint64_t hvBase, hvLen;         // virtio-gpu's host-visible region (asked once)
	bool hvAsked;
	uint64_t tpsStart, tpsCount;    // AnathemaPipeTransactionsPerSecond
	volatile bool remap;            // map the scan-out memory again before the next copy
};
class AnaDisplayPipe : public IOAccelDisplayPipe {
	OSDeclareDefaultStructors(AnaDisplayPipe)
public:
	void installVT();
	DPState st;
};
static inline DPState &dps(void *pipe) { return ((AnaDisplayPipe *)pipe)->st; }

// ---- the accelerator -----------------------------------------------------------------------------
static AnaVT gaVT = {vt_IOGraphicsAccelerator2, 351};
typedef bool (*start_fn)(void *, IOService *);

// Every accelerator, so the display machine and the AGDC service find the one of their PCI device.
static AnathemaGA *gAccels[8];
// An object's free() in its class's table (a virtual function's member pointer is 1 + its offset in the table)
typedef void (*dp_void_fn)(void *);
struct AnaFree : OSObject {
	static int slot()
	{
		union { void (OSObject::*f)(); uintptr_t p; } u;
		u.f = &AnaFree::free;
		return (u.p & 1) ? (int)((u.p - 1) / sizeof(void *)) : -1;
	}
};
// Until the first pipe client finds no Metal layer installed (metalOffWithoutLayer), or the layer's gate in WindowServer
// finds that it can't draw: no driver may be used, none works, or the Vulkan device is the host's CPU, none of which the
// kernel can see. The gate says so here (ga_setProperties, whatever the display's driver is). metalOffNow marks the PCI
// device "AnathemaMetalOff" and takes the plugin and the pipe capabilities off this accelerator. From then on it is as
// with anametal=0: WindowServer composites in software from its next start.
static bool metalTurnedOff(AnathemaGA *ga)
{
	if (!ga) return false;
	if (!ga->st.metalOff && ga->st.pci && ga->st.pci->getProperty("AnathemaMetalOff")) {
		ga->st.metalOff = true;
		IOLog("anathema-ga: Metal and display pipes off from now on: the Metal layer can't draw here\n");
	}
	return ga->st.metalOff;
}
static bool pipesOn(AnathemaGA *ga) { return ga && ga->st.pipes && !metalTurnedOff(ga); }
static bool metalOn(AnathemaGA *ga) { return ga && ga->st.metal && !metalTurnedOff(ga); }
// MetalApps.cpp: which service names the layer for programs drawn by the processor
void anathemaMetalCard(bool has);
void anathemaMetalDisplay(IOService *accel);
void anathemaMetalNoLayer();
void anathemaMetalGone(IOService *accel);
void anathemaMetalDecided(IOService *pci);
// A card's Metal is off, whoever turned it off (this kext, the gate, or the card's own driver, which only marks the PCI device
// and takes the names away): from here on this display is one without Metal, and its programs may still get the processor's.
// Once per card, from a thread that may sleep.
static void metalLeft(AnathemaGA *ga)
{
	uint32_t arg;
	if (!metalTurnedOff(ga) || !OSCompareAndSwap(0, 1, &ga->st.left)) return;
	if (!PE_parse_boot_argn("anametal", &arg, sizeof arg)) anathemaMetalDisplay((IOService *)ga);
	if (ga->st.counted) anathemaMetalCard(false);
}
// No other display (std VGA, the firmware's framebuffer) is offered a pipe. It used to be, and nothing presents through that
// one: on a disk with IOPresentment on (the cache and preference of `anathema-core --gpu`) CoreDisplay took it and the
// screen stayed at the boot text, with AnathemaFB and with IONDRVFramebuffer.
static bool pipesOffered(AnathemaGA *ga) { return pipesOn(ga); }

static AnathemaGA *gaFor(IOService *pci)
{
	for (AnathemaGA *ga : gAccels)
		if (ga && pci && ga->st.pci == pci) return ga;
	return nullptr;
}
static void gaRegister(AnathemaGA *ga)
{
	if (anaListAdd(gAccels, ga)) return;
	IOLog("anathema-ga: more than 8 accelerators: %p is not listed\n", ga);
}
// Is any accelerator's display pipe on? The memory-map hooks have no way to their accelerator; every accelerator here has
// pipes on, or every one off (both follow metal_policy.h and anaiop, and a GPU without the display path gets no
// accelerator with anametal), so "any" is the answer of each.
static bool anyPipesOn()
{
	for (AnathemaGA *ga : gAccels)
		if (pipesOn(ga)) return true;
	return false;
}
bool anathemaVMwareWithout3D(IOPCIDevice *pci)       // for the AGDC service
{
	uint32_t v = 0;
	const uint32_t id = pci->configRead32(kIOPCIConfigVendorID);
	return id == kAnaVMwarePCI && !anaVMware3D(id, PE_parse_boot_argn(kAnaVMwareArg, &v, sizeof v), v);
}
bool anathemaDisplayPipesOn(IOService *pci)          // for the AGDC service (AnathemaAccel.cpp)
{
	return pipesOn(gaFor(pci));
}

// NVClean (NVCleanFB) follows the same rules with its one framebuffer, but only when it offers its display (its
// boot-arg nvc_pipe=1): then, and only then, the PCI device has "AnathemaHeads". Without it the card is refused at
// once, as before.
// Otherwise an NVIDIA card is ours only when AnathemaNouveau drives it: its framebuffers (AnathemaNouveauFB, one per head) are
// children of the PCI device, and once all of them exist head 0 names their number in the PCI device's "AnathemaHeads"
// (and registers the device again, which is what matches our NVIDIA personalities: they want that property). A card
// without an AnathemaNouveauFB (NVClean's Turing cards, IONDRV) is refused at once, without waiting. With the
// framebuffer there but the heads not complete, wait at most waitMs: the display machine and the AGDC list only the
// framebuffers that exist when they start (gpu-cleanroom specs 07, 19).
bool anathemaNouveauCard(IOService *provider, uint32_t waitMs)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x10de) return false;
	uint64_t start = mach_absolute_time(), waited = 0;
	for (;;) {
		uint32_t fbs = 0;
		bool nvclean = false;
		if (OSIterator *it = pci->getChildIterator(gIOServicePlane)) {
			while (OSObject *o = it->getNextObject())
				if (IOService *s = OSDynamicCast(IOService, o)) {
					if (s->metaCast("AnathemaNouveauFB")) fbs++;
					else if (s->metaCast("NVCleanFB")) { fbs++; nvclean = true; }
				}
			it->release();
		}
		OSNumber *heads = OSDynamicCast(OSNumber, pci->getProperty("AnathemaHeads"));
		if (!fbs || (nvclean && !heads)) return false;
		// the start ended without a display (no heads, nvkm down): AnathemaNouveau says so, nothing to wait for
		if (OSBoolean *ready = OSDynamicCast(OSBoolean, pci->getProperty("AnathemaDisplayReady")))
			if (!ready->isTrue()) {
				IOLog("anathema-ga: AnathemaNouveau card without a working display: not taking it\n");
				return false;
			}
		if (heads && fbs >= heads->unsigned32BitValue()) {
			if (waited) IOLog("anathema-ga: AnathemaNouveau's %u head(s) there after %llu ms\n", fbs, waited);
			return true;
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - start, &waited);
		waited /= 1000000;
		if (waited >= waitMs) {
			IOLog("anathema-ga: AnathemaNouveau card, but its heads were not complete within %u ms (%u framebuffer(s), "
			      "AnathemaHeads %d): not taking it\n", waitMs, fbs, heads ? (int)heads->unsigned32BitValue() : -1);
			return false;
		}
		IOSleep(50);
	}
}

// Our state sits right after the family's part of the accelerator, event machine and display pipe objects (the stand-in
// sizes above). A running family whose objects are larger would write over it: no accelerator then. Smaller is only
// logged (nothing overlaps; the old builds ran that way).
static bool familySizesFit()
{
	static const struct { const char *name; unsigned ours; } c[] = {
		{"IOGraphicsAccelerator2", sizeof(IOGraphicsAccelerator2)},
		{"IOAccelEventMachineFast2", sizeof(IOAccelEventMachineFast2)},
		{"IOAccelDisplayPipe", sizeof(IOAccelDisplayPipe)},
	};
	bool ok = true;
	for (auto &k : c) {
		const OSSymbol *s = OSSymbol::withCString(k.name);
		const OSMetaClass *m = s ? OSMetaClass::getMetaClassWithName(s) : nullptr;
		OSSafeReleaseNULL(s);
		unsigned real = m ? m->getClassSize() : 0;
		if (!m || real == k.ours) continue;
		IOLog("anathema-ga: %s is 0x%x bytes in this kernel, 0x%x in our build%s\n", k.name, real, k.ours,
		      real > k.ours ? ": our state would overlap it" : "");
		if (real > k.ours) ok = false;
	}
	return ok;
}

// Is there a working 3D side under this PCI device: a service with kAnaGPU3DKey (AnathemaVirtGPU, published by
// AnathemaFB's start)? AnathemaFB's personality outranks ours, so it has normally started by now; where it takes the
// device with 3D (its own policy) but has not published yet, it is waited for, briefly.
// VMware's 3D service (AnathemaFB/svga3d.cpp) carries no key: it is known by its class.
static bool gpu3DUnder(IOService *pci, bool expected, const char *service = nullptr)
{
	if (!pci) return false;
	// NVClean says it on the device itself, before the card is up: WindowServer waits for the start's end, and what does not
	// work out is taken back (AnathemaMetalOff). The search below finds only services published under the device.
	if (pci->getProperty(kAnaGPU3DKey) == kOSBooleanTrue) return true;
	const OSSymbol *key = service ? nullptr : OSSymbol::withCString(kAnaGPU3DKey);
	OSDictionary *m = service ? IOService::serviceMatching(service) : key ? IOService::propertyMatching(key, kOSBooleanTrue) : nullptr;
	OSSafeReleaseNULL(key);
	if (!m) return false;
	bool found = false;
	for (int pass = 0; pass < 2 && !found; pass++) {
		if (pass == 1) {
			if (!expected) break;
			if (IOService *w = IOService::waitForMatchingService(m, 3000ull * 1000 * 1000)) w->release();
		}
		if (OSIterator *it = IOService::getMatchingServices(m)) {
			while (OSObject *o = it->getNextObject()) {
				IOService *s = OSDynamicCast(IOService, o);
				for (IORegistryEntry *e = s; e && !found; e = e->getParentEntry(gIOServicePlane))
					found = e == pci;
				if (found) break;
			}
			it->release();
		}
	}
	m->release();
	return found;
}

// An Intel GPU is ours when AnathemaFB shows its picture: the pipe's frames go to the screen through it. Both start on the
// same device at about the same time, so it is waited for, unless Apple's framebuffer has the device.
static bool intelWithOurScreen(IOService *pci, uint32_t waitMs)
{
	for (uint32_t t = 0;; t += 50) {
		bool ours = false, other = false, starting = false;
		if (OSIterator *it = pci->getChildIterator(gIOServicePlane)) {
			while (OSObject *o = it->getNextObject())
				if (IOFramebuffer *f = OSDynamicCast(IOFramebuffer, o)) {
					// one for each output, the first says it when all have started: populateAccelConfig counts them once
					if (f->metaCast("AnathemaFB")) (f->getProperty(kAnaScanoutVersionKey) ? ours : starting) = true;
					else other = true;
				}
			it->release();
		}
		ours = ours && !starting;
		if (ours || other || t >= waitMs) {
			if (!ours) IOLog("anathema-ga: GPU with a screen, but its picture is not AnathemaFB's: no accelerator from us\n");
			return ours;
		}
		IOSleep(50);
	}
}

// MetalApps.cpp: an accelerator with Metal of its own came or went; a display whose accelerator has none; the layer is not on the disk
static uintptr_t startOn(void *self, uintptr_t provider)
{
#ifdef ANA_TEST_GA_DELAY        // a test build: the order that hid the card's accelerator behind MetalApps.cpp's service
	IOSleep(ANA_TEST_GA_DELAY);
#endif
	AnathemaGA *ga = (AnathemaGA *)self;
	GAState &st = ga->st;
	IOLog("anathema-ga: start on %s\n", ((IOService *)provider)->getName());
	if (!familySizesFit()) {
		IOLog("anathema-ga: IOAcceleratorFamily2 differs from the one this build was made for: no accelerator\n");
		return false;
	}
	// The Metal layer is offered by default where the device has a working 3D side, anametal=0 off (metal_policy.h);
	// anametal also turns it on for the GPUs with the display path (virtio-gpu, an NVIDIA card AnathemaNouveau drives).
	// A device with none of these gets no accelerator at all with anametal, so it stays on the software path that
	// works there: an accelerator with a display pipe but no working Metal device is what CoreDisplay must never see.
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (IOService *)provider);
	const uint32_t pciID = pci ? pci->configRead32(kIOPCIConfigVendorID) : 0;
	const bool virtio = pciID == 0x10501af4;
	// NVIDIA: only a card AnathemaNouveau drives, and only once every head's framebuffer exists (the display machine
	// walks the framebuffers there are when this start runs). NVClean's cards and IONDRV's get nothing from us.
	const bool nvidia = (pciID & 0xffff) == 0x10de;
	// ... except a card without outputs that NVClean runs for GPU work only (NVCleanRender): the Metal layer, no pipes
	const bool render = nvidia && pci->getProperty(kAnaRenderKey);
	const bool nouveau = nvidia && !render && anathemaNouveauCard((IOService *)provider, 60000);
	if (nvidia && !nouveau && !render) {
		IOLog("anathema-ga: NVIDIA %08x is not an AnathemaNouveau card: no accelerator from us\n", pciID);
		return false;
	}
	const bool intel = (pciID & 0xffff) == 0x8086;
	if (intel && !(pci->getProperty(kAnaIntelKey) && intelWithOurScreen(pci, 10000))) return false;
	// a Radeon whose programs may use it (radeonapps=1): on a chip whose panel AnathemaFB can show only with that picture, on any other without pipes
	const bool radeonPanel = radeonPanelChip(pciID & 0xffff, pciID >> 16);
	const bool radeon = (pciID & 0xffff) == 0x1002 && pci->getProperty(kRadeonGPUKey) && (!radeonPanel || intelWithOurScreen(pci, 10000));
	const bool path = virtio || nouveau;
	uint32_t anametal = 0, anaiop = 0, anvgpu3d = 0, ansvga3d = 0;
	// VMware's display: Metal for programs with ansvga3d=1, and the pipes AnathemaFB implements for it (svgaFlipShow); else no accelerator, as before
	const bool vmware = pciID == kAnaVMwarePCI;
	if (vmware && !anaVMware3D(pciID, PE_parse_boot_argn(kAnaVMwareArg, &ansvga3d, sizeof ansvga3d), ansvga3d)) return false;
	const bool hasMetal = PE_parse_boot_argn("anametal", &anametal, sizeof anametal);
	const bool hasIop = PE_parse_boot_argn("anaiop", &anaiop, sizeof anaiop);
	// on virtio-gpu AnathemaFB publishes the 3D side unless anvgpu3d=0 (or anfb=0, which costs this wait)
	const bool has3DArg = PE_parse_boot_argn("anvgpu3d", &anvgpu3d, sizeof anvgpu3d);
	const bool has3D = !(hasMetal && anametal == 0) && gpu3DUnder(pci, render || intel || radeon || vmware || (virtio && !(has3DArg && anvgpu3d == 0)),
	                                                                 vmware ? "AnathemaSVGA3D" : nullptr);
	// anametal works on every display-path GPU without a 3D check, as it did on virtio-gpu before metal_policy.h
	const AnaMetalWay way = anaMetalWay(hasMetal, anametal, has3D, path);
	const bool metal = anaMetalOn(way);
	IOLog("anathema-ga: Metal %s (PCI %08x%s, 3D side %s, anametal %s%u)\n", anaMetalWhy(way), pciID,
	      nouveau ? ", AnathemaNouveau" : "", has3D ? "yes" : "no", hasMetal ? "" : "unset ", anametal);
	if (way == kAnaMetalNoAccel || ((render || intel || radeon || vmware) && !metal)) return false;     // nothing to accelerate but Metal's work
	// AnathemaFB takes WindowServer's accelerated state by this mark (metalOn)
	if (pci) pci->setProperty("AnathemaMetal", metal);
	st.pci = pci;
	st.pciID = pciID;
	st.nouveau = nouveau;
	st.intel = intel;
	st.metal = metal;
	// virtio-gpu, Intel, and a card whose driver asks for it (kAnaPipesKey, NVClean): per metal_policy.h (anaiop=0 off); an
	// AnathemaNouveau card's pipes stay opt-in (anaiop non-zero)
	st.pipes = anaPipesOn(metal, virtio || intel || (radeon && radeonPanel) || vmware || (nouveau && pci->getProperty(kAnaPipesKey)), hasIop, anaiop) || (metal && nouveau && hasIop && anaiop);
	st.vblPeriodNS = 16666667;
	gaRegister(ga);     // before the family's start: its display machine looks the accelerator up per framebuffer
	IOLog("anathema-ga: display pipes %s (PCI %08x%s, Metal %s, anaiop %s%u)\n",
	      pipesOn(ga) ? "on" : "off", pciID,
	      nouveau ? ", AnathemaNouveau" : "", metal ? "on" : "off", hasIop ? "" : "unset ", anaiop);
	bool ok = ((start_fn)gaVT.family[2 + 184])(self, (IOService *)provider);
	IOLog("anathema-ga: IOGraphicsAccelerator2::start -> %d, IOAccelIndex %s\n", ok,
	      ((IOService *)self)->getProperty("IOAccelIndex") ? "set" : "missing");
	if (ok) {
		if (!pipesOffered(ga)) ((IOService *)self)->removeProperty("IOAccelDisplayPipeCapabilities");
		// GPUWrangler pairs a GPU with its accelerator through IOAccelIndex on a registered IOAccelerator
		if (!((IOService *)self)->getProperty("IOAccelIndex"))
			((IOService *)self)->setProperty("IOAccelIndex", (unsigned long long)0, 32);
		// WindowServer composites with Metal only on a display's own accelerator: GPUWrangler pairs the display with
		// this one, so the Metal device (the Metal layer's plugin, which works through Vulkan and only takes this
		// accelerator's registry ID) is named here, where metal_policy.h says Metal is on; else nothing changes.
		if (metalOn(ga)) {
			IOService *svc = (IOService *)self;
			// what Metal and CoreDisplay read on an accelerator (spec 03, step 6): a revision number (>= 2 adds a
			// capability bit), and none of the marks that make Metal skip a device
			if (!svc->getProperty("IOAccelRevision")) svc->setProperty("IOAccelRevision", 2ull, 32);
			svc->removeProperty("Removable");
			svc->removeProperty("SafeEjectRequested");
			svc->setProperty(kAnaMetalSwitchKey, kAnaMetalSwitchVersion, 32);
			svc->setProperty("MetalPluginName", kAnaMetalPlugin);
			svc->setProperty("MetalPluginClassName", "AnathemaMetalDevice");
			st.counted = true;
			anathemaMetalCard(true);
			// the memory figures display accelerators carry: the virtio-gpu host-visible region where there is one
			// (AnathemaVirtGPU's "hostmem"), a real card's VRAM ("AnathemaVRAMBytes" on its PCI device, from its
			// driver), else 1 GiB as the Metal layer's probe says
			uint64_t vram = 1ull << 30;
			if (virtio) {
				if (IOService *v = IOService::copyMatchingService(IOService::serviceMatching("AnathemaVirtGPU"))) {
					if (OSNumber *n = OSDynamicCast(OSNumber, v->getProperty("hostmem")))
						if (n->unsigned64BitValue()) vram = n->unsigned64BitValue();
					v->release();
				}
			} else if (OSNumber *n = OSDynamicCast(OSNumber, pci->getProperty("AnathemaVRAMBytes"))) {
				if (n->unsigned64BitValue()) vram = n->unsigned64BitValue();
			}
			svc->setProperty("VRAM,totalMB", vram >> 20, 32);
			// the family keeps its own PerformanceStatistics: the two VRAM figures are added to what is there
			OSDictionary *old = OSDynamicCast(OSDictionary, svc->getProperty("PerformanceStatistics"));
			OSDictionary *stats = old ? OSDictionary::withDictionary(old) : OSDictionary::withCapacity(2);
			if (stats) {
				OSNumber *used = OSNumber::withNumber(0ull, 64), *avail = OSNumber::withNumber(vram, 64);
				if (used && avail) {
					stats->setObject("vramUsedBytes", used);
					stats->setObject("vramFreeBytes", avail);
					svc->setProperty("PerformanceStatistics", stats);
				}
				OSSafeReleaseNULL(used);
				OSSafeReleaseNULL(avail);
				stats->release();
			}
			IOLog("anathema-ga: Metal plugin " kAnaMetalPlugin " (AnathemaMetalDevice) on this accelerator, %llu MiB\n", vram >> 20);
			if (metalTurnedOff(ga)) {       // the card's driver took it back meanwhile
				svc->removeProperty("MetalPluginName");
				svc->removeProperty("MetalPluginClassName");
				svc->removeProperty("IOAccelDisplayPipeCapabilities");
			}
		}
		((IOService *)self)->registerService();
		if (way == kAnaMetalApps) anathemaMetalDisplay((IOService *)self);
		metalLeft(ga);
	}
	return ok;
}

static uintptr_t ga_start(void *self, uintptr_t provider, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	const uintptr_t ok = startOn(self, provider);
	anathemaMetalDecided((IOService *)provider);
	return ok;
}

static uintptr_t ga_getStampMemory(void *self, uintptr_t outIndex, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	IOBufferMemoryDescriptor *&stamps = ((AnathemaGA *)self)->st.stamps;
	if (!stamps) {
		stamps = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryKernelUserShared, 4 * 4096, 4096);
		if (stamps)
			bzero(stamps->getBytesNoCopy(), 4 * 4096);
	}
	if (outIndex)
		*(unsigned int *)outIndex = 0;
	IOLog("anathema-ga: getStampMemory -> %p\n", stamps);
	return (uintptr_t)stamps;
}

// GPU tasks (the per-client ones and the kernel's): with display pipes on, each gets its own GPU virtual-address
// allocator. The family gives the framebuffer resource's mapping a GPU address when the pipe becomes active
// (IOAccelMemoryMap::allocGPUVirtualAddress through the task's allocator 0), and a task made with none panics there
// (gpu-cleanroom spec 10). The addresses are bookkeeping for a GPU that has none: a page-aligned range from 4 GiB,
// 64 GiB long, one allocator per task, which the task keeps (our reference is dropped).
static uintptr_t ga_newTask(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	OSObject *t = OSMetaClass::allocClassWithName("IOAccelTask");
	IORangeAllocator *va = nullptr;
	if (pipesOn((AnathemaGA *)self)) {
		va = IORangeAllocator::withRange(0, PAGE_SIZE, 0, IORangeAllocator::kLocking);
		if (va) va->deallocate(4ull << 30, 64ull << 30);
	}
	IORangeAllocator *vas[1] = {va};
	bool ok = t && fam_IOAccelTask_init(t, self, va ? 1 : 0, va ? vas : nullptr);
	static int logged;
	if (logged++ < 12)
		IOLog("anathema-ga: new GPU task %p init %d, GPU addresses %s\n", t, ok, va ? "4 GiB + 64 GiB" : "none");
	OSSafeReleaseNULL(va);
	if (!ok && t) {
		t->release();
		t = nullptr;
	}
	return (uintptr_t)t;
}

template <class T> static uintptr_t ga_new(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	T *o = new T;
	IOLog("anathema-ga: new %s %p\n", o ? o->getMetaClass()->getClassName() : "?", o);
	return (uintptr_t)o;
}

typedef void *(*ga_cdp_fn)(void *, void *, unsigned int);
typedef void *(*ga_ndp_fn)(void *);
static uintptr_t ga_createDisplayPipe(void *self, uintptr_t fb, uintptr_t index, uintptr_t, uintptr_t, uintptr_t)
{
	void *pipe = ((ga_cdp_fn)gaVT.family[2 + 289])(self, (void *)fb, (unsigned int)index);
	IOService *f = (IOService *)fb;
	IOLog("anathema-ga: createDisplayPipe(%s, %lu) -> %p, framebuffer %s id 0x%llx\n", f ? f->getName() : "null", index,
	      pipe, f ? f->getMetaClass()->getClassName() : "-", f ? f->getRegistryEntryID() : 0);
	// CoreDisplay finds a display's pipe by the framebuffer's registry entry ID (spec 03, step 3): named on the
	// pipe so the pairing can be checked from ioreg
	if (metalOn((AnathemaGA *)self) && pipe && f) {
		((IOService *)pipe)->setProperty("AnathemaPipeFramebufferID", f->getRegistryEntryID(), 64);
		((IOService *)pipe)->setProperty("AnathemaPipeFramebufferClass", f->getMetaClass()->getClassName());
		// the pipes are not in the registry: the accelerator lists the framebuffers it made pipes for
		IOService *ga = (IOService *)self;
		OSArray *old = OSDynamicCast(OSArray, ga->getProperty("AnathemaDisplayPipeFramebuffers"));
		OSArray *ids = old ? OSArray::withArray(old) : OSArray::withCapacity(1);
		OSNumber *id = OSNumber::withNumber(f->getRegistryEntryID(), 64);
		if (ids && id) {
			ids->setObject(id);
			ga->setProperty("AnathemaDisplayPipeFramebuffers", ids);
		}
		OSSafeReleaseNULL(id);
		OSSafeReleaseNULL(ids);
	}
	return (uintptr_t)pipe;
}
static uintptr_t ga_newDisplayPipe(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	void *pipe = new AnaDisplayPipe;
	IOLog("anathema-ga: newDisplayPipe -> %p\n", pipe);
	return (uintptr_t)pipe;
}
// Metal and pipes off for the rest of the boot. The mark is on the PCI device, so AnathemaFB, the AGDC service and a later
// WindowServer all see the same; this accelerator loses the plugin's name and the pipe capabilities.
static void metalOffNow(AnathemaGA *ga, const char *why, bool layer = true)
{
	if (IOService *pci = ga->st.pci) {
		if (layer && !pci->getProperty("AnathemaMetalOff")) pci->setProperty("AnathemaMetalOffWhy", why);      // a failure: AnathemaHSW writes it into its record
		pci->setProperty("AnathemaMetalOff", true);
		pci->setProperty("AnathemaMetal", false);
	}
	ga->st.metalOff = true;
	IOService *svc = (IOService *)ga;
	svc->removeProperty("MetalPluginName");
	svc->removeProperty("MetalPluginClassName");
	svc->removeProperty("IOAccelDisplayPipeCapabilities");
	svc->setProperty(kAnaMetalOffWhyKey, why);
	IOLog("anathema-ga: the screen is drawn in software until the next start: %.700s\n", why);
	if (!layer) anathemaMetalNoLayer();     // then the processor's isn't there either
	metalLeft(ga);
}

// Frames shown through pipes, on all cards together: a WindowServer that draws on one card is fine, also for the card whose
// screen shows nothing (two quick logouts would count as failures there).
static volatile SInt64 gFrames;

// A display-pipe client is about to be opened: is it a new WindowServer, and how did the one before it do?
static void countWindowServers(AnathemaGA *ga)
{
	GAState &st = ga->st;
	char name[32] = "";
	proc_selfname(name, sizeof name);
	const SInt32 pid = proc_selfpid(), before = st.wsPid;
	if (strcmp(name, "WindowServer") || !anaWindowServerUser(kauth_cred_getuid(kauth_cred_get())) || pid == before) return;
	// it may open two pipes at the same time, one display each: only the first counts
	if (!OSCompareAndSwap((UInt32)before, (UInt32)pid, (volatile UInt32 *)&st.wsPid)) return;
	uint64_t now, ns;
	clock_get_uptime(&now);
	absolutetime_to_nanoseconds(now, &ns);
	const uint64_t frames = (uint64_t)gFrames;
	if (before) {
		const uint64_t lived = (ns - st.wsSince) / 1000000000ull, shown = frames - st.wsFramesAt;
		st.wsFailed = anaPipeClientsFailed(st.wsFailed, shown, lived);
		IOLog("anathema-ga: WindowServer %d has ended after %llu s and %llu frames, the next one is %d (failures %u)\n", before, lived, shown, pid, st.wsFailed);
	}
	st.wsSince = ns;
	st.wsFramesAt = frames;
	if (anaMetalGivenUp(st.wsFailed))
		metalOffNow(ga, "WindowServer ended several times in a row while it drew through the Metal layer (its crash reports are in "
		                "/Library/Logs/DiagnosticReports; the Metal layer, its drivers in " kAnaMetalDriverDir " and AnathemaAccel have to "
		                "come from the same build of Anathema: install them again)");
}

// The Metal layer's gate says from WindowServer that it can't draw here (metal_switch.h). Only the WindowServer that holds the
// pipes may; everything else is the family's.
typedef IOReturn (*ga_setprops_fn)(void *, OSObject *);
static int setPropertiesSlot()
{
	union { IOReturn (IORegistryEntry::*f)(OSObject *); uintptr_t p; } u;
	u.f = &IORegistryEntry::setProperties;       // a virtual function's member pointer is 1 + its offset in the table
	return (u.p & 1) ? (int)((u.p - 1) / sizeof(void *)) : -1;
}
static uintptr_t ga_setProperties(void *self, uintptr_t properties, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	AnathemaGA *ga = (AnathemaGA *)self;
	OSDictionary *d = OSDynamicCast(OSDictionary, (OSObject *)properties);
	OSObject *off = d ? d->getObject(kAnaMetalOffKey) : nullptr;
	if (!off)
		return ((ga_setprops_fn)gaVT.family[2 + setPropertiesSlot()])(self, (OSObject *)properties);
	const uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (!anaMetalSwitchAllowed(uid, proc_selfpid(), ga->st.wsPid)) return kIOReturnNotPrivileged;
	OSString *why = OSDynamicCast(OSString, d->getObject(kAnaMetalOffWhyKey));
	if (off == kOSBooleanTrue && !metalTurnedOff(ga))
		metalOffNow(ga, why ? why->getCStringNoCopy() : "the Metal layer can't draw");
	metalLeft(ga);  // the card's driver was first
	return kIOReturnSuccess;
}

// No Metal layer on the root volume (metal_policy.h kAnaMetalLayerPath): off for the boot.
static bool onDisk(const char *path)
{
	vfs_context_t ctx = vfs_context_create(nullptr);
	vnode_t vp = NULLVP;
	const int err = ctx ? vnode_lookup(path, 0, &vp, ctx) : ENOMEM;
	if (!err) vnode_put(vp);
	if (ctx) vfs_context_rele(ctx);
	return !err;
}
static void metalOffWithoutLayer(AnathemaGA *ga)
{
	if (const char *why = anaMetalLayerMissing(onDisk(kAnaMetalLayerPath), onDisk(kAnaMetalDriverDir))) metalOffNow(ga, why, false);
	else IOLog("anathema-ga: Metal layer found (%s)\n", kAnaMetalPlugin);
}

typedef IOReturn (*ga_nuc_fn)(void *, task_t, void *, UInt32, IOUserClient **);
static uintptr_t ga_newUserClient(void *self, uintptr_t task, uintptr_t sec, uintptr_t type, uintptr_t handler, uintptr_t)
{
	if (type == 4 && !anaScreenAllowed("display pipe")) return kIOReturnNotPrivileged;
	if (anaPipeOpenLooksForLayer((uint32_t)type, pipesOn((AnathemaGA *)self), ((AnathemaGA *)self)->st.layerLooked)) {
		((AnathemaGA *)self)->st.layerLooked = true;
		metalOffWithoutLayer((AnathemaGA *)self);
	}
	if (type == 4 && pipesOn((AnathemaGA *)self)) countWindowServers((AnathemaGA *)self);
	metalLeft((AnathemaGA *)self);  // the card's driver may have turned it off since the last open
	// populateAccelConfig let type 4 in at start; after the CPU turn-off the family would still open it (metal_policy.h)
	IOReturn r = anaPipeClientRefused((uint32_t)type, pipesOffered((AnathemaGA *)self))
	                 ? kIOReturnUnsupported
	                 : ((ga_nuc_fn)gaVT.family[2 + 239])(self, (task_t)task, (void *)sec, (UInt32)type, (IOUserClient **)handler);
	static uint32_t calls;
	if (anaLogNow(calls++))
		IOLog("anathema-ga: newUserClient(type %lu) -> 0x%x %s\n", type, r,
		      (!r && handler && *(IOUserClient **)handler) ? (*(IOUserClient **)handler)->getMetaClass()->getClassName() : "");
	// opens per type and outcome, for the display-path checks (spec 03, step 5): "type N" = opened, "type N
	// refused" = an error, in the property AnathemaGAClientOpens
	GAState &st = ((AnathemaGA *)self)->st;
	if (metalOn((AnathemaGA *)self) && type < 64) {
		uint32_t *opened = st.opened, *refused = st.refused;
		(r ? refused : opened)[type]++;
		OSDictionary *d = OSDictionary::withCapacity(8);
		if (d) {
			for (int t = 0; t < 64; t++) {
				char key[24];
				if (opened[t]) {
					snprintf(key, sizeof key, "type %d", t);
					if (OSNumber *n = OSNumber::withNumber(opened[t], 32)) { d->setObject(key, n); n->release(); }
				}
				if (refused[t]) {
					snprintf(key, sizeof key, "type %d refused", t);
					if (OSNumber *n = OSNumber::withNumber(refused[t], 32)) { d->setObject(key, n); n->release(); }
				}
			}
			((IOService *)self)->setProperty("AnathemaGAClientOpens", d);
			d->release();
		}
	}
	return r;
}
// IOAccelConfig lives in the accelerator at +0xc88 (defaults from initializeConfigStructure). Byte 0x47 gates
// display pipe user clients (newUserClient type 4); the values are the ones Intel's driver sets.
static uintptr_t ga_populateAccelConfig(void *self, uintptr_t config, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	uint8_t *c = (uint8_t *)config;
	IOLog("anathema-ga: populateAccelConfig(config at self+0x%lx)\n", (unsigned long)(c - (uint8_t *)self));
	*(uint32_t *)(c + 0x38) = 0x200000;
	c[0x45] = 0;
	c[0x47] = pipesOffered((AnathemaGA *)self) ? 1 : 0;      // display-pipe user clients (type 4) only where there are pipes
	*(uint64_t *)(c + 0x48) = 0xf;
	// How many framebuffers may have a display pipe; the family's own value is 1, and found_framebuffer then refuses the second
	// output: its monitor stays black as soon as Metal is on. (Found by trying: 1 -> 2 at 0x28 gives the second one its pipe.)
	uint32_t outputs = 0;
	if (OSIterator *it = ((AnathemaGA *)self)->st.pci ? ((AnathemaGA *)self)->st.pci->getChildIterator(gIOServicePlane) : nullptr) {
		while (OSObject *o = it->getNextObject()) outputs += OSDynamicCast(IOFramebuffer, o) != nullptr;
		it->release();
	}
	uint32_t *pipes = (uint32_t *)(c + 0x28);
	if (pipesOffered((AnathemaGA *)self) && outputs > 1 && *pipes == 1) *pipes = outputs;
	IOLog("anathema-ga: %u outputs, display pipes for up to %u\n", outputs, *pipes);
	return 0;
}
ANA_STUB(ga_configureDevice, "configureDevice", 1)
ANA_STUB(ga_teardownDevice, "teardownDevice", 0)
ANA_STUB(ga_newGLContext, "newGLContext", 0)
ANA_STUB(ga_newCLContext, "newCLContext", 0)
ANA_STUB(ga_new2DContext, "new2DContext", 0)
ANA_STUB(ga_newVideoContext, "newVideoContext", 0)
// resource type for an IOSurface (slot 288): with display pipes on, always 0x80 "system memory only". The family's
// own answer for WindowServer's surfaces is 0xC0, whose 0x40 bit asks for a video-memory copy (slot 333, we have no
// VRAM) and fails the surface's first transaction with "no deviceCache" (gpu-cleanroom specs 12/13). With 0x80 the
// resource's only memory is the surface's own pages. Pipes off: the family's answer, as before.
typedef uintptr_t (*ga_rtype_fn)(void *, void *);
static uintptr_t ga_resourceTypeForIOSurface(void *self, uintptr_t surface, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	if (!pipesOn((AnathemaGA *)self)) return ((ga_rtype_fn)gaVT.family[2 + 288])(self, (void *)surface);
	static int calls;
	if (calls++ < 3) IOLog("anathema-ga: resourceTypeForIOSurface -> 0x80 (system memory only)\n");
	return 0x80;
}
ANA_STUB(ga_newVidMemory, "newVidMemory", 0)

// The accelerator goes (its card is gone, or its start failed): nothing finds it any more, and its timer is off the loop.
// (Its stamp memory stays: the family may still hold it.)
static uintptr_t ga_free(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	AnathemaGA *ga = (AnathemaGA *)self;
	GAState &st = ga->st;
	anaListRemove(gAccels, ga);
	anathemaMetalGone((IOService *)self);
	if (st.counted && OSCompareAndSwap(0, 1, &st.left)) anathemaMetalCard(false);
	if (st.vblTimer) {
		st.vblTimer->cancelTimeout();
		st.loop->removeEventSource(st.vblTimer);
	}
	OSSafeReleaseNULL(st.vblTimer);
	OSSafeReleaseNULL(st.loop);
	IOLog("anathema-ga: accelerator %p ends\n", self);
	((dp_void_fn)gaVT.family[2 + AnaFree::slot()])(self);
	return 0;
}
void AnathemaGA::installVT()
{
	bzero(&st, sizeof st);
	const int slots[] = {setPropertiesSlot(), 239, 289, 329, 184, 271, 273, 307, 310, 312, 313, 314, 320, 324, 325, 326, 327, 328, 332, 333, 334, 337, 288, AnaFree::slot()};
	static void *const fns[] = {(void *)ga_setProperties, (void *)ga_newUserClient, (void *)ga_createDisplayPipe, (void *)ga_newDisplayPipe, (void *)ga_start, (void *)ga_getStampMemory, (void *)ga_new<AnaEventMachine>,
		(void *)ga_newTask, (void *)ga_populateAccelConfig, (void *)ga_configureDevice, (void *)ga_teardownDevice,
		(void *)ga_newTask, (void *)ga_new<AnaDisplayMachine>, (void *)ga_newGLContext, (void *)ga_newCLContext,
		(void *)ga_new<AnaSurface>, (void *)ga_new2DContext, (void *)ga_newVideoContext, (void *)ga_new<AnaSysMemory>,
		(void *)ga_newVidMemory, (void *)ga_new<AnaResource>, (void *)ga_new<AnaMemoryMap>, (void *)ga_resourceTypeForIOSurface, (void *)ga_free};
	anaInstallVT(this, gaVT, slots, fns, sizeof(slots) / sizeof(slots[0]));
}
ANA_DEFINE_CLASS(AnathemaGA, IOGraphicsAccelerator2)

// ---- event machine: no GPU, so every command completes the moment its stamp is written ----------------
// IOAccelEventMachine2 keeps one 32-bit stamp per channel (channel count at +0x30, pointers to each stamp at
// +0x28, filled by setStampBaseAddress from getStampOffset). A GPU would write a stamp when work finishes;
// here writeStamp stores it at once, so checkGPUProgress sees everything done.
static AnaVT emVT = {vt_IOAccelEventMachineFast2, 96};
typedef bool (*em_init_fn)(void *, void *, unsigned int, int);
typedef void (*em_setbase_fn)(void *, volatile unsigned int *);

static uintptr_t em_init(void *self, uintptr_t accel, uintptr_t channels, uintptr_t arg, uintptr_t, uintptr_t)
{
	const bool ok = ((em_init_fn)emVT.family[2 + 35])(self, (void *)accel, (unsigned int)channels, (int)arg);
	IOBufferMemoryDescriptor *&stampPage = ((AnaEventMachine *)self)->stampPage;
	if (ok && !stampPage) {
		stampPage = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, 16 * 4096, 4096);
		if (stampPage)
			bzero(stampPage->getBytesNoCopy(), 16 * 4096);
	}
	if (ok && stampPage) {
		void **vt = *(void ***)self;
		((em_setbase_fn)vt[38])(self, (volatile unsigned int *)stampPage->getBytesNoCopy());
	}
	IOLog("anathema-ga: em.init(channels %lu, %ld) -> %d, %d stamp channels\n", channels, (long)arg, ok,
	      *(int *)((char *)self + 0x30));
	return anaStampsReady(ok, stampPage);
}

static uintptr_t em_writeStamp(void *self, uintptr_t channel, uintptr_t cmd, uintptr_t value, uintptr_t, uintptr_t)
{
	volatile unsigned int **stamps = *(volatile unsigned int ***)((char *)self + 0x28);
	int count = *(int *)((char *)self + 0x30);
	static int calls;
	if (calls++ < 4)
		IOLog("anathema-ga: em.writeStamp(%d, %lx, %lu)\n", (int)channel, cmd, value);
	if (stamps && (int)channel >= 0 && (int)channel < count && stamps[channel])
		*stamps[channel] = (unsigned int)value;
	return 0;
}
ANA_STUB(em_prepareBarrier, "em.prepareBarrier", 0)
ANA_STUB(em_completeBarrier, "em.completeBarrier", 0)
ANA_STUB(em_writeBarrierElement, "em.writeBarrierElement", 0)
void AnaEventMachine::installVT()
{
	stampPage = nullptr;
	static const int slots[] = {35, 84, 85, 86, 87};
	static void *const fns[] = {(void *)em_init, (void *)em_writeStamp, (void *)em_prepareBarrier,
		(void *)em_completeBarrier, (void *)em_writeBarrierElement};
	anaInstallVT(this, emVT, slots, fns, 5);
}
ANA_DEFINE_CLASS(AnaEventMachine, IOAccelEventMachineFast2)

// ---- display machine ------------------------------------------------------------------------------
static AnaVT dmVT = {vt_IOAccelDisplayMachine, 285};
typedef bool (*dm_found_fn)(void *, void *);
static uintptr_t dm_foundFramebuffer(void *self, uintptr_t fb, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	IOLog("anathema-ga: dm.found_framebuffer(%s) pipes %d\n", fb ? ((IOService *)fb)->getName() : "null",
	      *(int *)((char *)self + 0x108));
	// the accelerator of this framebuffer's GPU (they share the PCI device)
	AnathemaGA *ga = fb ? gaFor(((IOService *)fb)->getProvider()) : nullptr;
	if (!pipesOffered(ga)) {
		IOLog("anathema-ga: no display pipe for %s (pipes off%s)\n", fb ? ((IOService *)fb)->getName() : "null",
		      ga ? "" : ", no accelerator of ours on its PCI device");
		return true;
	}
	bool ok = ((dm_found_fn)dmVT.family[2 + 283])(self, (void *)fb);
	IOLog("anathema-ga: dm.found_framebuffer -> %d\n", ok);
	return ok;
}
ANA_STUB(dm_modeWillChange, "dm.displayModeWillChange", 1)
ANA_STUB(dm_modeDidChange, "dm.displayModeDidChange", 1)  // bool: false panics the family
void AnaDisplayMachine::installVT()
{
	static const int slots[] = {269, 270, 283};
	static void *const fns[] = {(void *)dm_modeWillChange, (void *)dm_modeDidChange, (void *)dm_foundFramebuffer};
	anaInstallVT(this, dmVT, slots, fns, 3);
}
ANA_DEFINE_CLASS(AnaDisplayMachine, IOAccelDisplayMachine)

// ---- surface (legacy GL surfaces; WindowServer's software compositor should not need these) ----------
static AnaVT sfVT = {vt_IOAccelSurface, 328};
ANA_STUB(sf_copyFromBuffer, "sf.copyFromBuffer", kIOReturnUnsupported)
ANA_STUB(sf_copyToBuffer, "sf.copyToBuffer", kIOReturnUnsupported)
ANA_STUB(sf_submitSwapCopy, "sf.submitSwapCopy", kIOReturnUnsupported)
ANA_STUB(sf_shapeSurface, "sf.shapeSurface", kIOReturnUnsupported)
ANA_STUB(sf_dirtyBits, "sf.getDirtyBufferBitsFromPrivateModeBits", 0)
void AnaSurface::installVT()
{
	static const int slots[] = {300, 301, 302, 306, 307};
	static void *const fns[] = {(void *)sf_copyFromBuffer, (void *)sf_copyToBuffer, (void *)sf_submitSwapCopy,
		(void *)sf_shapeSurface, (void *)sf_dirtyBits};
	anaInstallVT(this, sfVT, slots, fns, 5);
}
ANA_DEFINE_CLASS(AnaSurface, IOAccelSurface)

// ---- resource: system memory only, no aperture, no device cache --------------------------------------
static AnaVT rsVT = {vt_IOAccelResource2, 80};
ANA_STUB(rs_rebuildPagingBuffer, "rs.rebuildPagingBuffer", 0)
static uintptr_t rs_levelOffset(void *, uintptr_t level, uintptr_t face, uintptr_t out, uintptr_t, uintptr_t)
{
	if (out)
		*(int *)out = 0;
	return 0;
}
static uintptr_t rs_cacheBytes(void *, uintptr_t a, uintptr_t b, uintptr_t, uintptr_t, uintptr_t)
{
	static int calls;
	if (calls++ < 3) IOLog("anathema-ga: rs.slot62(%lx, %lx)\n", a, b);
	if (a)
		*(uint64_t *)a = 0;
	if (b)
		*(uint64_t *)b = 0;
	return 0;
}
ANA_STUB(rs_addToAperture, "rs.addToAperture", 0)
ANA_STUB(rs_removeFromAperture, "rs.removeFromAperture", 0)
ANA_STUB(rs_apertureMD, "rs.getApertureMemoryDescriptor", 0)
void AnaResource::installVT()
{
	static const int slots[] = {58, 60, 61, 62, 63, 64, 65};
	static void *const fns[] = {(void *)rs_rebuildPagingBuffer, (void *)rs_levelOffset, (void *)rs_levelOffset,
		(void *)rs_cacheBytes, (void *)rs_addToAperture, (void *)rs_removeFromAperture, (void *)rs_apertureMD};
	anaInstallVT(this, rsVT, slots, fns, 7);
}
ANA_DEFINE_CLASS(AnaResource, IOAccelResource2)

// ---- memory map: no GPU page tables ----------------------------------------------------------------
static AnaVT mmVT = {vt_IOAccelMemoryMap, 58};
// GPU page tables: we have none, so a mapping is "committed" as it is (gpu-cleanroom spec 11: the family reads 0 as
// failure and then cannot wire the display pipe's framebuffer resource). With display pipes on only; the other
// builds keep the old answers.
#define MM_HOOK(fn, label)                                                                         \
	static uintptr_t fn(void *, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t, uintptr_t)       \
	{                                                                                              \
		static int calls;                                                                          \
		uintptr_t r = anyPipesOn() ? 1 : 0;                                                        \
		if (calls++ < 6)                                                                           \
			IOLog("anathema-ga: %s(%lx, %lx, %lx) -> %lu\n", label, a, b, c, r);                  \
		return r;                                                                                  \
	}
MM_HOOK(mm_commit, "mm.commitIntoGPUPageTable")
MM_HOOK(mm_release, "mm.releaseFromGPUPageTable")
MM_HOOK(mm_update, "mm.updateGPUPageTable")
void AnaMemoryMap::installVT()
{
	static const int slots[] = {46, 47, 48};
	static void *const fns[] = {(void *)mm_commit, (void *)mm_release, (void *)mm_update};
	anaInstallVT(this, mmVT, slots, fns, 3);
}
ANA_DEFINE_CLASS(AnaMemoryMap, IOAccelMemoryMap)

// ---- system memory: the family class is abstract only in its metaclass ------------------------------
static AnaVT smVT = {vt_IOAccelSysMemory, 67};
void AnaSysMemory::installVT() { anaInstallVT(this, smVT, nullptr, nullptr, 0); }
ANA_DEFINE_CLASS(AnaSysMemory, IOAccelSysMemory)

// ---- display pipe: software scanout ------------------------------------------------------------------
// The family runs a transaction like this (IOAccelDisplayPipe::event_interrupt_gated): once the GPU events a
// transaction waits on have passed, it makes it the live transaction (+0x248), calls performTransaction to
// program the hardware, then asks isTransactionComplete and completes it. The base class answers
// unsupported / never. Here performTransaction hands the transaction's plane-0 IOSurface to the framebuffer
// (AnaScanout.h: a flip, or the framebuffer's own copy), or copies it into the framebuffer's scan-out memory
// itself; the transaction is complete when the framebuffer says the frame is shown.
static AnaVT dpVT = {vt_IOAccelDisplayPipe, 306};

// ---- the framebuffer contract (AnaScanout.h) ----------------------------------------------------------
// Symbols made on first use (no guard variables in the kernel); a lost race releases the extra one.
static const OSSymbol *anaSym(const OSSymbol *volatile *slot, const char *name)
{
	const OSSymbol *s = *slot;
	if (s) return s;
	s = OSSymbol::withCStringNoCopy(name);
	if (s && !OSCompareAndSwapPtr(nullptr, (void *)s, (void *volatile *)slot)) {
		s->release();
		s = *slot;
	}
	return s;
}
#define ANA_SYM(name) ({ static const OSSymbol *volatile sym_; anaSym(&sym_, name); })

// A framebuffer without the contract (an older AnathemaFB, IONDRV, anything else): the "AnathemaFB*" platform functions
// the accelerator called before the contract, unchanged. A framebuffer that answers none of them gets
// kIOReturnUnsupported everywhere, as before, and its frames are copied into its aperture.
static IOReturn lg_call(IOService *fb, const OSSymbol *s, void *p1, void *p2)
{
	return s ? fb->callPlatformFunction(s, false, p1, p2, nullptr, nullptr) : kIOReturnNoMemory;
}
static IOReturn lg_scanoutMemory(IOService *fb, IOMemoryDescriptor **md)
{
	return lg_call(fb, ANA_SYM("AnathemaFBScanoutMemory"), md, nullptr);
}
static IOReturn lg_show(IOService *fb, AnaScanoutFrame *f) { return lg_call(fb, ANA_SYM("AnathemaFBPipeShow"), f, nullptr); }
static bool lg_done(IOService *fb, uint64_t seq)
{
	const OSSymbol *s = ANA_SYM("AnathemaFBPipeDone");
	return !s || lg_call(fb, s, &seq, nullptr) == kIOReturnSuccess;
}
static void lg_release(IOService *fb) { lg_call(fb, ANA_SYM("AnathemaFBPipeRelease"), nullptr, nullptr); }
static IOReturn lg_announceMode(IOService *fb) { return lg_call(fb, ANA_SYM("AnathemaFBAnnounceMode"), nullptr, nullptr); }
static void lg_copyBegin(IOService *fb) { lg_call(fb, ANA_SYM("AnathemaFBPipeCopy"), nullptr, nullptr); }
static IOReturn lg_flush(IOService *fb) { return lg_call(fb, ANA_SYM("AnathemaFBFlush"), nullptr, nullptr); }
static IOReturn lg_hostVisible(IOService *fb, uint64_t *base, uint64_t *len)
{
	return lg_call(fb, ANA_SYM("AnathemaFBHostVisible"), base, len);
}
static const AnaScanoutOps legacyOps = {
	kAnaScanoutMagic, 1, sizeof(AnaScanoutOps), 0,
	lg_scanoutMemory, lg_show, lg_done, lg_release, lg_announceMode, nullptr, lg_copyBegin, lg_flush, lg_hostVisible, nullptr,
};

// The framebuffer's table, or legacyOps (*contract false) when it has none or one this build cannot read.
static const AnaScanoutOps *anaScanoutOpsOf(IOService *fb, bool *contract)
{
	const AnaScanoutOps *ops = nullptr;
	uint32_t version = 0;
	const OSSymbol *s = ANA_SYM(kAnaScanoutGetOps);
	bool ok = fb && s && fb->callPlatformFunction(s, false, &ops, &version, nullptr, nullptr) == kIOReturnSuccess;
	if (ok && !anaScanoutOpsValid(ops)) {
		IOLog("anathema-dp: %s has a scan-out contract this build cannot use (magic %08x version %u size %u)\n",
		      fb->getName(), ops ? ops->magic : 0, ops ? ops->version : 0, ops ? ops->size : 0);
		ok = false;
	}
	if (contract) *contract = ok;
	return ok ? ops : &legacyOps;
}

// For the AGDC service (0x921): the head's live timing from its framebuffer's contract. false: no timing op there (the
// caller asks the IOFramebuffer).
bool anathemaScanoutTiming(IOService *fb, AnaScanoutTiming *t)
{
	bool contract = false;
	const AnaScanoutOps *ops = anaScanoutOpsOf(fb, &contract);
	if (!contract || !ops->timing || !t) return false;
	bzero(t, sizeof *t);
	return ops->timing(fb, t) == kIOReturnSuccess;
}

// The CPU mapping of the framebuffer's scan-out memory, for frames the framebuffer does not take itself.
static bool dp_mapVRAM(DPState &p)
{
	IOFramebuffer *fb = p.fb;
	AnaScanout *sc = &p.sc;
	IODisplayModeID mode = 0;
	IOIndex depth = 0;
	IOPixelInformation info;
	bzero(&info, sizeof info);
	if (fb->getCurrentDisplayMode(&mode, &depth) != kIOReturnSuccess ||
	    fb->getPixelInformation(mode, depth, kIOFBSystemAperture, &info) != kIOReturnSuccess)
		return false;
	// (remap: the framebuffer resource was destroyed, i.e. a mode change: the scan-out memory may be another now even
	// at the same size, as on AnathemaNouveau, which gives every mode set a fresh surface)
	if (p.remap || info.activeWidth != sc->width || info.activeHeight != sc->height || info.bytesPerRow != sc->rowBytes) {
		p.remap = false;
		if (sc->vram) {
			sc->vram->release();
			sc->vram = nullptr;
		}
	}
	if (!sc->vram) {
		// AnathemaFB on virtio-gpu scans out ordinary guest pages: a cached mapping of them copies faster than the
		// write-combining aperture mapping (boot-arg anapipewc=1 keeps the aperture, for comparison). Scan-out memory
		// that is device memory (VRAM behind a BAR): write-combining. Other framebuffers: the aperture, write-combining.
		uint32_t wc = 0;
		PE_parse_boot_argn("anapipewc", &wc, sizeof wc);
		IOMemoryDescriptor *pages = nullptr;
		bool cached = false, device = p.ops->flags & kAnaScanoutDeviceMemory;
		if (!wc && p.ops->scanoutMemory && p.ops->scanoutMemory(fb, &pages) == kIOReturnSuccess && pages) {
			sc->vram = device ? pages->map(kIOMapWriteCombineCache) : pages->map();
			cached = sc->vram != nullptr && !device;
			pages->release();
		}
		if (!sc->vram) {
			IODeviceMemory *aperture = fb->getApertureRange(kIOFBSystemAperture);
			if (!aperture)
				return false;
			sc->vram = aperture->map(kIOMapWriteCombineCache);
			aperture->release();
			device = false;
		}
		if (!sc->vram)
			return false;
		sc->base = (uint8_t *)sc->vram->getVirtualAddress();
		sc->width = info.activeWidth;
		sc->height = info.activeHeight;
		sc->rowBytes = info.bytesPerRow;
		sc->depthBytes = info.bitsPerPixel / 8;
		sc->size = sc->vram->getLength();
		IOLog("anathema-dp: scanout %ux%u, %u bytes/row, %u bpp, %s %p (%llu bytes)\n", sc->width,
		      sc->height, sc->rowBytes, (unsigned)info.bitsPerPixel,
		      cached ? "framebuffer pages (cached)" : device ? "scan-out memory (write-combining)" : "aperture (write-combining)",
		      sc->base, (unsigned long long)sc->vram->getLength());
	}
	return sc->base != nullptr;
}

// What the pipe shows, uncapped but rate-limited (the per-call logs stop after the first few transactions):
// each surface's first appearance and every change of its look (black, or a sample of its pixels), and, with boot-arg
// anapipelog=2 (or 1, below), a summary every 5 s while transactions flow: count, surfaces seen, and where the time goes (submit to perform, which
// includes the family's prepare; mapping the surface; copying it; flushing to the host).
struct DPSeen { uint32_t id, w, h, fmt, sample; bool black; };
static DPSeen gSeen[16];
static uint32_t gSeenN, gLooks;
static void dp_noteSurface(uint32_t id, uint32_t w, uint32_t h, uint32_t fmt, const uint8_t *src, uint32_t bpr, uint64_t len)
{
	// 64 pixels on an 8x8 grid: all zero (in colour) is "black"; the sum is the look
	uint32_t sum = 0;
	bool black = true;
	for (uint32_t gy = 0; gy < 8; gy++)
		for (uint32_t gx = 0; gx < 8; gx++) {
			uint64_t o = (uint64_t)(h * (2 * gy + 1) / 16) * bpr + (uint64_t)(w * (2 * gx + 1) / 16) * 4;
			if (o + 4 > len) continue;
			uint32_t px = *(const uint32_t *)(src + o) & 0x00ffffffu;
			if (px) black = false;
			sum = sum * 31 + px;
		}
	DPSeen *e = nullptr;
	for (uint32_t i = 0; i < gSeenN && i < 16; i++)
		if (gSeen[i].id == id) e = &gSeen[i];
	if (!e) {
		e = &gSeen[gSeenN++ % 16];
		*e = DPSeen{id, w, h, fmt, sum, black};
		IOLog("anathema-dp: new surface %u: %ux%u '%c%c%c%c' %u bytes/row, %s\n", id, w, h, (char)(fmt >> 24),
		      (char)(fmt >> 16), (char)(fmt >> 8), (char)fmt, bpr, black ? "black" : "has a picture");
		return;
	}
	if (e->sample == sum) return;
	bool was = e->black;
	e->sample = sum;
	e->black = black;
	if (++gLooks <= 20 || was != black)
		IOLog("anathema-dp: surface %u changed: %s\n", id, black ? "black" : "has a picture");
}
// boot-arg anapipelog=1: what each surface held at each presentation, summed up every 5 s. The log above only prints changes,
// so one surface with the Dock and two black ones taking turns (a strobe on screen) left no line at all. Also whether a
// surface's pages changed after presentation while nobody should draw into it (its drawing landed late: looked at again
// when the next frame comes), and whether anybody else wrote the framebuffer between two of the pipe's frames.
struct DPLook { uint32_t sum, lit; uint8_t bands; };    // 64x64 samples: hash, how many not black, which eighths of the height
struct DPTrack { uint32_t id, shown, black, changes, checked, late; DPLook last; };
static DPTrack gTrack[8];
static uint32_t gPipeLog, gTrackPrev, gOutside;
static OSObject *gPrevSfc;          // the surface shown last, kept until it has been looked at again
static DPLook gFBLast;
static bool gFBLastOK;
static void dp_look(const uint8_t *p, uint32_t w, uint32_t h, uint32_t bpr, uint64_t len, DPLook *l)
{
	*l = DPLook{};
	for (uint32_t gy = 0; gy < 64; gy++)
		for (uint32_t gx = 0; gx < 64; gx++) {
			uint64_t o = (uint64_t)(h * (2 * gy + 1) / 128) * bpr + (uint64_t)(w * (2 * gx + 1) / 128) * 4;
			if (o + 4 > len) continue;
			uint32_t px = *(const volatile uint32_t *)(p + o) & 0x00ffffffu;
			l->sum = l->sum * 31 + px;
			if (px) { l->lit++; l->bands |= (uint8_t)(1u << gy / 8); }
		}
}
static DPTrack *dp_track(uint32_t id)
{
	DPTrack *e = nullptr;
	for (DPTrack &t : gTrack) {
		if (t.id == id) return &t;
		if (!e || t.shown < e->shown) e = &t;
	}
	*e = DPTrack{};
	e->id = id;
	return e;
}
// Take both samples through the same mapping and bounds checks, including the IOSurface's offset.
static bool dp_lookSurface(void *sfc, DPLook *look)
{
	IOMemoryDescriptor *md = sfc_getMemoryDescriptor(sfc);
	IOMemoryMap *m = md ? md->map() : nullptr;
	if (!m) return false;
	uint32_t off = sfc_getBaseOffset(sfc);
	bool valid = off < m->getLength();
	if (valid)
		dp_look((const uint8_t *)m->getVirtualAddress() + off, sfc_getWidth(sfc), sfc_getHeight(sfc),
		        sfc_getBytesPerRow(sfc), m->getLength() - off, look);
	m->release();
	return valid;
}
// Recheck the previous surface and, for a copy, the framebuffer too.
static void dp_logBefore(AnaScanout *sc)
{
	if (gPrevSfc) {
		DPLook l;
		if (dp_lookSurface(gPrevSfc, &l)) {
			DPTrack *t = dp_track(gTrackPrev);
			t->checked++;
			if (l.sum != t->last.sum) {
				static int logged;
				if (logged++ < 20)
					IOLog("anathema-dp: surface %u changed after it was copied or shown: %u of 4096 samples lit (bands %02x), were "
					      "%u (%02x)\n", gTrackPrev, l.lit, l.bands, t->last.lit, t->last.bands);
				t->late++;
			}
		}
		gPrevSfc->release();
		gPrevSfc = nullptr;
	}
	if (gFBLastOK) {
		DPLook l;
		dp_look(sc->base, sc->width, sc->height, sc->rowBytes, sc->size, &l);
		if (l.sum != gFBLast.sum && gOutside++ < 20)
			IOLog("anathema-dp: somebody else wrote the framebuffer since the pipe's last frame: %u samples lit (bands %02x), "
			      "were %u (%02x)\n", l.lit, l.bands, gFBLast.lit, gFBLast.bands);
	}
}
// after a copy: what went into the framebuffer (so a write while it was copied counts as a late one). After a flip
// (inPlace): what the surface's own pages hold, which is what the host shows; a late write then is drawing on screen.
static void dp_logAfter(AnaScanout *sc, void *sfc, bool inPlace)
{
	DPTrack *t = dp_track(sfc_getSurfaceID(sfc));
	gFBLastOK = !inPlace;
	if (inPlace) {
		if (!dp_lookSurface(sfc, &gFBLast)) return;
	} else
		dp_look(sc->base, sc->width, sc->height, sc->rowBytes, sc->size, &gFBLast);
	if (t->shown && t->last.sum != gFBLast.sum) t->changes++;
	t->last = gFBLast;
	t->shown++;
	if (!gFBLast.lit) t->black++;
	// comparable only where the copy is one to one
	if ((inPlace || sfc_getPixelFormat(sfc) == 'BGRA') && sfc_getWidth(sfc) == sc->width && sfc_getHeight(sfc) == sc->height) {
		gPrevSfc = (OSObject *)sfc;
		gPrevSfc->retain();
		gTrackPrev = t->id;
	}
}
static void dp_logSummary()
{
	for (DPTrack &t : gTrack) {
		if (!t.shown && !t.checked) continue;
		IOLog("anathema-dp: surface %u: shown %u times, %u of them black, %u changes, %u late writes in %u checks; now %u of 4096 "
		      "samples lit (bands %02x, bit 0 = top)\n", t.id, t.shown, t.black, t.changes, t.late, t.checked, t.last.lit, t.last.bands);
		t.shown = t.black = t.changes = t.checked = t.late = 0;
	}
	if (gOutside) IOLog("anathema-dp: %u writes to the framebuffer by somebody else so far\n", gOutside);
}
static const uint64_t dpCopyWindow = 1024 * 1024;        // bytes of a frame mapped at a time (dp_show)
static uint64_t gSubmitAt, gTxCount, gSumQ, gSumMap, gSumCopy, gSumFlush, gWinStart, gFlips, gFlipNs;

// Zero copy: a plane-0 surface whose pixels are a virtio-gpu blob (made over a blob's mapping in the host-visible
// region, or the surface's own pages as a guest blob) is scanned out as the blob by AnathemaFB; nothing is copied.
// A framebuffer with kAnaScanoutShowCopies (AnathemaNouveau) takes every linear frame and copies or flips it itself.
// Anything else returns false and is copied here.
// Content readiness: the family's wait before perform covers only IOAccel channels' writes (gpu-cleanroom spec 15 2.2),
// and nothing here waits for the GPU either. A framebuffer with its own GPU waits in show(), on its own worker
// (AnathemaNouveau: the surface fence registry, docs/proposal-surface-write-fence.md); virtio-gpu's zero-copy flip is
// ordered behind the 3D submissions on the host's queue. The copy below cannot wait: it runs inside the family's
// transaction handling.
static void dp_summary(uint64_t t3);
static uint64_t gFlipWaits, gFlipWaitNs;
// from performTransaction to the family being told that the transaction is complete: the same measure for frames copied
// and shown in place (WindowServer owns the pipe, so nothing outside can time it there); all pipes together
static uint64_t gDoneN, gDoneSum, gDoneMax;
// frames held for the GPU (dp_performTransaction); of them at the bound, longer than 100 ms; completions over 300 ms
static uint64_t gHeld, gHeldNs, gHeldOut, gHeldLimit, gHeldLong, gSlow;
static bool dp_flip(DPState &p, void *sfc, IOMemoryDescriptor *md, uint32_t off, uint32_t w, uint32_t h, uint32_t bpr,
                    bool *inBlob)
{
	IOFramebuffer *fb = p.fb;
	AnaScanout *sc = &p.sc;
	if (!p.ops->show) return false;
	uint32_t fmt = sfc_getPixelFormat(sfc);
	const uint8_t af = sfc_getPlaneAddressFormat(sfc, 0), comp = sfc_getCompressionTypeOfPlane(sfc, 0);
	// only linear, uncompressed pixels can go to the host or the display engine as they are (as Apple's paravirtual
	// mapper: plane 0's address format and compression type both 0, gpu-cleanroom spec 17); anything else is copied
	bool linear = af == 0 && comp == 0;
	bool fits = (p.ops->flags & kAnaScanoutShowCopies)
	                ? linear        // the framebuffer decides on size and format (Unsupported: copied here)
	                : linear && w == sc->width && h == sc->height && (fmt == 'BGRA' || fmt == 'BGRX');
	uint64_t t0 = mach_absolute_time();
	if (!p.hvAsked) {
		p.hvAsked = true;
		if (!p.ops->hostVisible || p.ops->hostVisible(fb, &p.hvBase, &p.hvLen) != kIOReturnSuccess)
			p.hvBase = p.hvLen = 0;
	}
	if (!anaSurfaceInside(off, w, h, bpr, md->getLength())) return false;   // the hardware would read past the surface
	AnaScanoutFrame f;
	bzero(&f, sizeof f);
	f.need = (uint64_t)bpr * (h - 1) + (uint64_t)w * 4;
	f.sid = sfc_getSurfaceID(sfc);
	f.w = w;
	f.h = h;
	f.stride = bpr;
	f.format = fmt;
	f.surface = (OSObject *)sfc;
	f.md = md;
	f.mdOffset = off;
	f.addressFormat = af;
	f.compression = comp;
	// where the surface's pages are: only worth walking when they start in the host-visible region
	if (p.hvLen && md->prepare() == kIOReturnSuccess) {
		IOByteCount seg = 0;
		addr64_t pa = md->getPhysicalSegment(off, &seg, kIOMemoryMapperNone);
		if (pa >= p.hvBase && pa < p.hvBase + p.hvLen) {
			uint64_t done = seg, expect = pa + seg;
			while (seg && done < f.need) {
				addr64_t p2 = md->getPhysicalSegment(off + done, &seg, kIOMemoryMapperNone);
				if (p2 != expect || !seg) break;
				done += seg;
				expect += seg;
			}
			if (done >= f.need) f.pa = pa;
			*inBlob = true;
		}
		md->complete();
	}
	if (!fits) return false;
	IOReturn r = p.ops->show(fb, &f);
	static uint32_t logged;
	if ((logged < 8 || (r == kIOReturnSuccess) != (gFlips > 0)) && anaLogNow(logged++)) {
		IOLog("anathema-dp: surface %u: %s (pages %s the host-visible region) -> 0x%x\n", f.sid,
		      r == kIOReturnSuccess ? ((p.ops->flags & kAnaScanoutShowCopies) ? "handed to the framebuffer" : "scanned out in place")
		                            : "copied", f.pa ? "in" : "not in", r);
	}
	if (r != kIOReturnSuccess) return false;
	// the transaction completes once the framebuffer says the frame is shown (virtio: the host has taken the flip, its
	// fenced flush answered; NVIDIA: the display engine latched it): until then the buffer it replaces may still be
	// read, and CoreDisplay would draw into it again (isTransactionComplete)
	p.flipAt = mach_absolute_time();
	p.flipWaited = false;
	p.flipSeq = f.seq;
	gFlips++;
	uint64_t t1 = mach_absolute_time();
	gFlipNs += t1 - t0;
	dp_summary(t1);
	return true;
}
static void dp_noteTiming(uint64_t t0, uint64_t t1, uint64_t t2, uint64_t t3)
{
	if (gSubmitAt && t0 > gSubmitAt) gSumQ += t0 - gSubmitAt;
	gSumMap += t1 - t0;
	gSumCopy += t2 - t1;
	gSumFlush += t3 - t2;
	gTxCount++;
	dp_summary(t3);
}
// The display path waits while a log line goes out, on a serial port 87 us a character: only with anapipelog
static void dp_logTimes(uint64_t ns)
{
	uint64_t q = 0, m = 0, c = 0, f = 0, n = gTxCount ? gTxCount : 1;
	absolutetime_to_nanoseconds(gSumQ / n, &q);
	absolutetime_to_nanoseconds(gSumMap / n, &m);
	absolutetime_to_nanoseconds(gSumCopy / n, &c);
	absolutetime_to_nanoseconds(gSumFlush / n, &f);
	uint64_t fl = 0;
	if (gFlips) absolutetime_to_nanoseconds(gFlipNs / gFlips, &fl);
	IOLog("anathema-dp: %llu transactions copied in %llu ms, %u surfaces seen; each: submit to perform %llu us, map %llu us, "
	      "copy %llu us, flush %llu us; %llu flipped (scanned out in place), %llu us each, %llu waited for the host "
	      "(%llu us each)\n", gTxCount, ns / 1000000, gSeenN, q / 1000, m / 1000, c / 1000, f / 1000, gFlips, fl / 1000,
	      gFlipWaits, gFlipWaits ? gFlipWaitNs / gFlipWaits / 1000 : 0);
	uint64_t da = 0, dm = 0;
	if (gDoneN) absolutetime_to_nanoseconds(gDoneSum / gDoneN, &da);
	absolutetime_to_nanoseconds(gDoneMax, &dm);
	IOLog("anathema-dp: start to completion: %llu us each, worst %llu us (%llu transactions, %llu over 300 ms); %llu held "
	      "for the GPU, %llu us each, %llu over 100 ms, %llu at the 250 ms bound\n", da / 1000, dm / 1000, gDoneN, gSlow,
	      gHeld, gHeld ? gHeldNs / gHeld / 1000 : 0, gHeldLong, gHeldLimit);
}
static void dp_summary(uint64_t t3)
{
	uint64_t ns = 0;
	if (!gWinStart) gWinStart = t3;
	absolutetime_to_nanoseconds(t3 - gWinStart, &ns);
	if (ns < 5000000000ull) return;
	if (gPipeLog) dp_logTimes(ns);
	gDoneN = gDoneSum = gDoneMax = 0;
	gHeld = gHeldNs = gHeldLimit = gHeldLong = gSlow = 0;
	gTxCount = gSumQ = gSumMap = gSumCopy = gSumFlush = gFlips = gFlipNs = gFlipWaits = gFlipWaitNs = 0;
	gWinStart = t3;
	if (gPipeLog & 1) dp_logSummary();
}
static void dp_show(void *self, void *sfc)         // the pipe's surface for plane 0, with the pipe's showLock
{
	static int calls;
	bool log = calls++ < 6;
	DPState &p = dps(self);
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	if (!fb || !sfc || !p.ops) {
		if (log)
			IOLog("anathema-dp: transaction %d: fb %p surface %p, nothing to show\n", calls, fb, sfc);
		return;
	}
	if (fb != p.fb) {       // (the family's pipe keeps its framebuffer; this would be a new one)
		fb->retain();
		if (p.contract && p.ops->setEvents) p.ops->setEvents(p.fb, nullptr, nullptr);
		if (p.fb) p.fb->release();
		p.fb = fb;
		p.ops = anaScanoutOpsOf(fb, &p.contract);
		p.remap = true;
		p.hvAsked = false;
	}
	AnaScanout *sc = &p.sc;
	if (!dp_mapVRAM(p)) {
		if (log)
			IOLog("anathema-dp: transaction %d: no VRAM mapping\n", calls);
		return;
	}
	IOMemoryDescriptor *md = sfc_getMemoryDescriptor(sfc);
	uint32_t w = sfc_getWidth(sfc), h = sfc_getHeight(sfc), bpr = sfc_getBytesPerRow(sfc), off = sfc_getBaseOffset(sfc);
	if (log)
		IOLog("anathema-dp: transaction %d: surface %u %ux%u bpr %u fmt %08x off %u md %p\n", calls,
		      sfc_getSurfaceID(sfc), w, h, bpr, sfc_getPixelFormat(sfc), off, md);
	if (!md)
		return;
	bool inBlob = false;
	const bool track = (gPipeLog & 1) && sc->depthBytes == 4;
	if (track) dp_logBefore(sc);
	if (dp_flip(p, sfc, md, off, w, h, bpr, &inBlob)) {
		if (track && !inBlob) dp_logAfter(sc, sfc, true);       // (a host blob's pages are far too slow to read)
		return;
	}
	if (inBlob) {
		// the surface's pages are a blob in the host-visible region, which the processor reads at a few MB/s
		// (uncached device memory): a copy of a frame would take seconds. Not shown; the output keeps its picture.
		static int skipped;
		if (skipped++ < 4) IOLog("anathema-dp: surface %u is a blob the output could not show: not copied\n", sfc_getSurfaceID(sfc));
		return;
	}
	const uint64_t t0 = mach_absolute_time(), srcLen = md->getLength();
	if (off >= srcLen) return;
	const uint32_t px = w < sc->width ? w : sc->width;
	const uint32_t rows = anaRowsInside(h < sc->height ? h : sc->height, (uint64_t)px * 4, sc->rowBytes, sc->size);
	// the surface's pixels as the framebuffer's 32-bit xRGB: 8-bit BGRA copies as it is; 10-bit ARGB2101010
	// ('l10r', 'w30r': CoreDisplay's BGR10A2 surfaces) keeps the top 8 bits of each channel; anything else (half
	// float 'RGhA', 8- or 16-bit formats) is not shown rather than shown wrong
	const uint32_t fmt = sfc_getPixelFormat(sfc), spp = w ? bpr / w : 0;
	const bool ten = fmt == 'l10r' || fmt == 'w30r';
	const bool ok = sc->depthBytes == 4 && spp >= 4 && (ten || fmt == 'BGRA' || fmt == 0 || spp == 4);
	if (!ok) {
		static uint32_t lastBad, changes;
		if (fmt != lastBad && anaLogNow(changes++)) {
			lastBad = fmt;
			IOLog("anathema-dp: surface format %08x (%u bytes/pixel) is not shown on this %u-byte framebuffer\n",
			      fmt, spp, sc->depthBytes);
		}
		return;
	}
	// The pages of a mapping are entered when it is made (kIOMapPrefault, which wants them wired). A plain mapping gets
	// them one by one, by a page fault each in the copy, and that was most of its time: 18 to 21 ms for the 2025 pages of
	// 1920x1080 in a VM on a Ryzen 5900HS, 4.4 on an i7-4790K; the same bytes again through the same mapping took 1.0
	// and 1.4. A window at a time: a page WindowServer has mapped as well takes an entry from a small reserve of the
	// kernel for every further mapping, and the kernel panics when that runs out (xnu, pmap_enter: "Mapping alias chain
	// exhaustion"; at least 2000 entries, a 4K frame has 8100 pages).
	const bool wired = md->prepare() == kIOReturnSuccess;
	uint64_t mapping = 0;
	// (AnathemaFB's own writes check must not take this copy for somebody else's)
	if (p.ops->copyBegin) p.ops->copyBegin(fb);
	for (uint32_t y = 0; y < rows;) {
		const uint64_t at = off + (uint64_t)y * bpr;
		uint64_t start, len;
		const uint32_t n = anaCopyWindow(at, (uint64_t)px * 4, bpr, rows - y, srcLen, dpCopyWindow, &start, &len);
		if (!n) break;                                       // (rows past the end of the surface's memory are left out)
		const uint64_t m0 = mach_absolute_time();
		const IOOptionBits opt = kIOMapAnywhere | kIOMapReadOnly;
		IOMemoryMap *map = wired ? md->createMappingInTask(kernel_task, 0, opt | kIOMapPrefault, start, len) : nullptr;
		if (!map) map = md->createMappingInTask(kernel_task, 0, opt, start, len);
		if (!map) break;
		const uint64_t m1 = mach_absolute_time();
		const uint8_t *src = (const uint8_t *)map->getVirtualAddress() + (at - start);
		for (uint32_t k = 0; k < n; k++, y++) {
			uint8_t *dst = sc->base + (size_t)y * sc->rowBytes;
			const uint8_t *line = src + (size_t)k * bpr;
			if (!ten) {
				memcpy(dst, line, (size_t)px * 4);
				continue;
			}
			const uint32_t *s32 = (const uint32_t *)line;
			uint32_t *d32 = (uint32_t *)dst;
			for (uint32_t x = 0; x < px; x++) {
				uint32_t v = s32[x];
				d32[x] = 0xff000000u | (((v >> 22) & 0xff) << 16) | (((v >> 12) & 0xff) << 8) | ((v >> 2) & 0xff);
			}
		}
		const uint64_t m2 = mach_absolute_time();
		map->release();
		mapping += m1 - m0 + (mach_absolute_time() - m2);
	}
	if (wired) md->complete();
	const uint64_t t2 = mach_absolute_time(), t1 = t0 + mapping;
	dp_noteSurface(sfc_getSurfaceID(sfc), px, rows, fmt, sc->base, sc->rowBytes, sc->size);
	if (track) dp_logAfter(sc, sfc, false);
	// transactions per second as a property of the pipe (the display path's screen rate)
	if (metalOn(p.ga)) {
		uint64_t now = mach_absolute_time(), ns = 0;
		p.tpsCount++;
		absolutetime_to_nanoseconds(now - p.tpsStart, &ns);
		if (ns >= 1000000000ull) {
			((IOService *)self)->setProperty("AnathemaPipeTransactionsPerSecond", p.tpsCount * 1000000000ull / ns, 32);
			p.tpsStart = now;
			p.tpsCount = 0;
		}
	}
	// a framebuffer whose scanout lives in guest memory (AnathemaFB on virtio-gpu) pushes it to the host now;
	// the others answer success or unsupported and nothing happens
	if (p.ops->flush) p.ops->flush(fb);
	dp_noteTiming(t0, t1, t2, mach_absolute_time());
	return;
}
// A frame whose surface the display server's GPU still draws ("AnathemaFBSurfaceBusy": its Metal reported "scheduled" at
// submission, AnaBusyMarks.h) is held, and shown once the drawing submitted before it is done, at most 250 ms later
// (under the family's 300 ms watchdog; a lost IDLE ends after 1 s in the framebuffer anyway): showing it now would put a
// half-drawn or old picture on the screen. The transaction stays live meanwhile, so the family sends no other on this
// pipe. The poll shows it as soon as it may go, and the family's isTransactionComplete if it asks first: an extra round
// trip through the family before the flip cost time, and an interrupt signalled before any flip was sometimes lost
// (300 ms completions, the family's watchdog). AnathemaFB on virtio-gpu and on VMware's card answers; other framebuffers
// are never busy (their Metal waits for the GPU before it says "scheduled").
static const uint64_t kHoldMaxNs = 250000000ull;
static const OSSymbol *gBusySym;
// *mark 0 in: takes the newest submission outstanding for the surface; else whether one <= *mark still is
static bool dp_surfaceBusy(IOFramebuffer *fb, void *sfc, uint64_t *mark)
{
	if (!fb || !sfc) return false;
	if (!gBusySym) gBusySym = OSSymbol::withCStringNoCopy("AnathemaFBSurfaceBusy");
	uint32_t sid = sfc_getSurfaceID(sfc);
	return gBusySym && fb->callPlatformFunction(gBusySym, false, &sid, mark, nullptr, nullptr) == kIOReturnBusy;
}
// (dpframe.h) what the pipe's frames need: its lock, and whether a held one may go now (its surface is done, or the bound is over)
struct DPEnv {
	void *pipe;
	DPState &p;
	bool still = false;     // it was shown although busy
	uint64_t ns = 0;        // how long it was held
	void lock() { if (p.showLock) IOLockLock(p.showLock); }
	bool tryLock() { return !p.showLock || IOLockTryLock(p.showLock); }
	void unlock() { if (p.showLock) IOLockUnlock(p.showLock); }
	void show(OSObject *sfc) { dp_show(pipe, sfc); }
	bool ready(OSObject *sfc)
	{
		absolutetime_to_nanoseconds(mach_absolute_time() - p.heldAt, &ns);
		uint64_t mark = p.heldMark;
		still = mark && dp_surfaceBusy(fam_pipe_getFramebuffer(pipe), sfc, &mark);
		return !still || ns >= kHoldMaxNs;
	}
};
static uintptr_t dp_performTransaction(void *self, uintptr_t tx, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	DPState &p = dps(self);
	p.perfAt = mach_absolute_time();
	OSObject *sfc = (OSObject *)fam_tx_getPlaneIOSurface((void *)tx, 0, 0);
	if (sfc && p.ga) OSIncrementAtomic64(&gFrames);
	uint64_t mark = 0;      // (only work submitted before this frame holds it, not the next frames' into the same surface)
	DPEnv env{self, p};
	const bool hold = p.ops && p.showLock && dp_surfaceBusy(fam_pipe_getFramebuffer(self), sfc, &mark) && mark;
	if (hold) {
		p.heldAt = p.perfAt;
		p.heldMark = mark;
		__sync_synchronize();
	}
	anaFrameComes(p.held, env, sfc, hold);
	if (hold && p.txPoll) p.txPoll->setTimeoutUS(500);
	return kIOReturnSuccess;
}
// true once no frame is held on this pipe any more (the held one handed over, here or on the other thread: the poll's
// or the family's, whoever comes first takes it)
static bool dp_showHeld(void *pipe)
{
	DPState &p = dps(pipe);
	DPEnv env{pipe, p};
	const bool held = p.held.surface != nullptr;
	if (!anaFrameTry(p.held, env)) return false;
	if (!held || !env.ns) return true;      // (nothing was held, or the other thread has shown it)
	gHeld++;
	gHeldNs += env.ns;
	if (env.ns > 100000000ull) gHeldLong++;
	if (env.still) gHeldLimit++;
	if (env.still && gHeldOut++ < 8) IOLog("anathema-dp: a surface was still busy after 250 ms: shown anyway\n");
	return true;
}
// complete when nothing is pending, or the framebuffer says the live transaction's frame is shown; otherwise the family
// waits (watchdog 300 ms) for signalTransactionInterrupt, which the framebuffer's frame-done event or the poll below
// gives once the answer is there
static bool dp_flipDone(DPState &p)
{
	uint64_t seq = p.flipSeq;
	if (!seq || !p.fb) return true;
	// (AnathemaFB says done as well when the host leaves the flip unanswered for 400 ms: vgPipeDone; AnathemaNouveau
	// when the display engine has not latched it in 500 ms)
	if (p.ops->done && !p.ops->done(p.fb, seq)) {
		uint64_t now, at;
		absolutetime_to_nanoseconds(mach_absolute_time(), &now);
		absolutetime_to_nanoseconds(p.flipAt, &at);
		if (!anaFlipOver(false, now, at)) return false;
		static int never;
		if (never++ < 8) IOLog("anathema-dp: %s never said that frame %llu is shown: given up\n", p.fb->getName(), seq);
	}
	// the family and the poll ask on different threads: only this flip is cleared, not one sent meanwhile
	if (OSCompareAndSwap64(seq, 0, &p.flipSeq) && p.flipWaited) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - p.flipAt, &ns);
		gFlipWaits++;
		gFlipWaitNs += ns;
	}
	return true;
}
static uintptr_t dp_isTransactionComplete(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	DPState &p = dps(self);
	if (dp_showHeld(self) && dp_flipDone(p)) {
		if (uint64_t at = p.perfAt) {
			uint64_t d = mach_absolute_time() - at;
			p.perfAt = 0;
			gDoneN++;
			gDoneSum += d;
			if (d > gDoneMax) gDoneMax = d;
			uint64_t dn = 0;
			absolutetime_to_nanoseconds(d, &dn);
			if (dn > 300000000ull) gSlow++;
		}
		return 1;
	}
	p.flipWaited = true;
	if (p.txPoll) p.txPoll->setTimeoutUS(500);
	return 0;
}
static void dp_txPoll(OSObject *pipe, IOTimerEventSource *t)
{
	// asks until the framebuffer says the frame is shown, or anaFlipOver gives it up. The limit counts from the flip: the
	// family asks again every few ms (its watchdog, once 300 ms have passed), and a count started over on each never ran out
	if (!dp_showHeld(pipe)) t->setTimeoutUS(500);   // still held (or the family is handing it over)
	else if (!dp_flipDone(dps(pipe))) t->setTimeoutUS(500);
	else fam_pipe_signalTransactionInterrupt(pipe, pipe);
}
// The framebuffer's frame-done event (kAnaScanoutDoneEvents): the family asks isTransactionComplete again at once
// instead of at the next poll. The family's handler is made for interrupt context; any thread may call it.
static void dp_frameEvent(void *pipe, uint32_t event, uint64_t seq)
{
	if (event != kAnaScanoutEventFrameDone || !pipe) return;
	uint64_t live = dps(pipe).flipSeq;
	if (live && seq >= live) fam_pipe_signalTransactionInterrupt(pipe, pipe);
}
typedef uintptr_t (*dp_tx_fn)(void *, uintptr_t);
static uintptr_t dp_validateTransaction(void *self, uintptr_t tx, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	uintptr_t r = ((dp_tx_fn)dpVT.family[2 + 276])(self, tx);
	static int calls;
	if (calls++ < 6)
		IOLog("anathema-dp: validateTransaction(%p) surface %p -> 0x%lx\n", (void *)tx,
		      tx ? fam_tx_getPlaneIOSurface((void *)tx, 0, 0) : nullptr, r);
	return r;
}
static uintptr_t dp_submitTransaction(void *self, uintptr_t tx, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	gSubmitAt = mach_absolute_time();
	uintptr_t r = ((dp_tx_fn)dpVT.family[2 + 279])(self, tx);
	static int calls;
	if (calls++ < 6)
		IOLog("anathema-dp: submitTransaction(%p) -> 0x%lx\n", (void *)tx, r);
	return r;
}
static uintptr_t dp_beginTransaction(void *self, uintptr_t ev, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	static int calls;
	if (calls++ < 6)
		IOLog("anathema-dp: beginTransaction(%p)\n", (void *)ev);
	return ((dp_tx_fn)dpVT.family[2 + 283])(self, ev);
}
// VBL: the family's enableVBLInterrupt only arms the framebuffer's hardware VBL interrupt. A framebuffer that raises
// it from its display engine says so (kAnaScanoutHardwareVBL: AnathemaNouveau) and gets nothing more from us. QEMU's VGA
// and virtio-gpu never raise it, so VBL notify requests from WindowServer would never complete there: a timer on the
// accelerator's work loop stands in for the interrupt and calls the family's signalVBLInterrupt (normally run from
// the primary interrupt), which wakes the pipe's gated VBL handler. One per accelerator, for its first such pipe (as
// before: one accelerator had one). Pipe fields (KDK 26B131): +0x2a8 VBL enable count, +0x2a0 pending VBL notifies,
// +0x281 transaction interrupt enabled.
#define DP_FIELD(p, off, type) (*(volatile type *)((uint8_t *)(p) + (off)))
// The software VBL runs at the current mode's refresh (pixel clock / (htotal x vtotal)), the same rate the
// framebuffer and the AGDC endpoint (0x921) report, so CoreDisplay's frame pacing matches the VBLs it gets.
// 60 Hz when the framebuffer has no usable timing.
static uint64_t vblPeriodNS(IOFramebuffer *fb, uint64_t current)
{
	IODisplayModeID mode = 0;
	IOIndex depth = 0;
	IOTimingInformation t;
	bzero(&t, sizeof t);
	uint64_t ns = 16666667;
	if (fb && fb->getCurrentDisplayMode(&mode, &depth) == kIOReturnSuccess &&
	    fb->getTimingInfoForDisplayMode(mode, &t) == kIOReturnSuccess && (t.flags & kIODetailedTimingValid)) {
		const IODetailedTimingInformationV2 &d = t.detailedInfo.v2;
		uint64_t total = (uint64_t)(d.horizontalActive + d.horizontalBlanking) * (d.verticalActive + d.verticalBlanking);
		if (d.pixelClock && total) {
			uint64_t p = total * 1000000000ull / d.pixelClock;
			if (p >= 1800000 && p <= 50000000) ns = p;    // 20..540 Hz, else keep 60
		}
	}
	if (ns != current)
		IOLog("anathema-dp: software vbl at %llu.%03llu Hz (mode %d)\n", 1000000000000ull / ns / 1000,
		      1000000000000ull / ns % 1000, (int)mode);
	return ns;
}
static void dp_vblTick(OSObject *owner, IOTimerEventSource *t)
{
	GAState &st = ((AnathemaGA *)owner)->st;
	void *pipe = st.vblPipe;
	if (pipe) {
		fam_pipe_signalVBLInterrupt(pipe, pipe);
		st.vblTicks++;
		if (st.vblTicks == 60 || st.vblTicks == 600 || st.vblTicks == 3600 || st.vblTicks % 36000 == 0)
			IOLog("anathema-dp: vbl tick %llu: enable %d notifies %d txint %d\n", st.vblTicks,
			      DP_FIELD(pipe, 0x2a8, int), DP_FIELD(pipe, 0x2a0, int), DP_FIELD(pipe, 0x281, uint8_t));
	}
	// the next tick on a fixed grid (relative timeouts drift by the handler's latency every frame); after a stall,
	// start the grid again from now instead of firing a burst of late ticks
	if (st.vblTicks % 60 == 0) st.vblPeriodNS = vblPeriodNS(pipe ? fam_pipe_getFramebuffer(pipe) : nullptr, st.vblPeriodNS);
	uint64_t now = mach_absolute_time(), period;
	nanoseconds_to_absolutetime(st.vblPeriodNS, &period);
	st.vblNext += period;
	if (st.vblNext <= now) st.vblNext = now + period;
	t->wakeAtTime(st.vblNext);
}
// 0 Hz: IONDRV's boot-display mode has no timing, so its getInformationForDisplayMode reports a refresh rate of
// 0 and WindowServer's display mode is 1280x800 at 0 Hz. Give the framebuffer object a copy of its vtable whose
// getInformationForDisplayMode answers 60 Hz when IONDRV says 0. The slot is found by scanning for IONDRV's
// exported implementation, so no IOFramebuffer slot number is hardcoded.
#define FB_VT_COPY 1024
static void *gFbVT[FB_VT_COPY];
static IOReturn fb_getInformationForDisplayMode(void *fb, IODisplayModeID mode, IODisplayModeInformation *info)
{
	IOReturn r = ndrv_getInformationForDisplayMode(fb, mode, info);
	static int calls;
	if (r == kIOReturnSuccess && info && info->refreshRate == 0)
		info->refreshRate = 60 << 16;
	if (calls++ < 6)
		IOLog("anathema-fb: mode %d info -> 0x%x %ux%u refresh 0x%x\n", mode, r, info ? info->nominalWidth : 0,
		      info ? info->nominalHeight : 0, info ? info->refreshRate : 0);
	return r;
}
static void fb_install60Hz(IOFramebuffer *fb)
{
	if (!fb || !anaSixtyHzClass(fb->getMetaClass()->getClassName()) || *(void ***)fb == &gFbVT[2])
		return;
	void **orig = *(void ***)fb;
	int slot = -1;
	for (int i = 0; i < FB_VT_COPY; i++)
		if (orig[i] == (void *)ndrv_getInformationForDisplayMode) {
			slot = i;
			break;
		}
	if (slot < 0) {
		IOLog("anathema-fb: %s: getInformationForDisplayMode not in its vtable, leaving it\n", fb->getMetaClass()->getClassName());
		return;
	}
	// the vtable pointer points past offset-to-top and typeinfo; copy those too
	void **origFull = orig - 2;
	for (int i = 0; i < FB_VT_COPY; i++)
		gFbVT[i] = origFull[i];
	gFbVT[2 + slot] = (void *)fb_getInformationForDisplayMode;
	*(void ***)fb = &gFbVT[2];
	IOLog("anathema-fb: %s slot %d: refresh 0 now reads as 60 Hz\n", fb->getMetaClass()->getClassName(), slot);
}

extern "C" boolean_t PE_parse_boot_argn(const char *, void *, int);
// The pipe is active (transactions accepted) once the family has a memory object for its framebuffer resource:
// slot 267, initFramebufferResource(index, resource), must return a NEW IOAccelMemory (the family takes the
// reference and releases it itself) covering the current scan-out (spec 09). Ours: the family's IOAccelSysMemory
// over the framebuffer's scan-out memory (AnaScanoutOps.scanoutMemory: on virtio-gpu AnathemaFB's framebuffer in guest
// memory, which the pipe copies plane 0 into; on AnathemaNouveau the head's console surface in VRAM, a physical range
// behind BAR1, which spec 11 section 4 says the family's wiring accepts as well). The accelerator's system-memory
// factory (slot 332) already makes AnaSysMemory objects.
static uintptr_t dp_initFramebufferResource(void *self, uintptr_t index, uintptr_t resource, uintptr_t, uintptr_t, uintptr_t)
{
	DPState &p = dps(self);
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	IOMemoryDescriptor *md = nullptr;
	if (fb && p.ops && p.ops->scanoutMemory && p.ops->scanoutMemory(fb, &md) != kIOReturnSuccess) md = nullptr;
	// (only with anametal, as before: a legacy pipe never becomes active)
	void *mem = (md && p.ga && p.ga->st.metal) ? fam_sysmem_withMemoryDescriptor(p.ga, (void *)resource, md) : nullptr;
	IOLog("anathema-dp: initFramebufferResource(%lu, %p): framebuffer memory %llu bytes -> memory %p\n", index,
	      (void *)resource, md ? (unsigned long long)md->getLength() : 0, mem);
	OSSafeReleaseNULL(md);         // the memory object keeps its own reference
	return (uintptr_t)mem;
}
// the family has already released the memory object (spec 09): nothing of ours to drop
static uintptr_t dp_destroyFramebufferResource(void *self, uintptr_t index, uintptr_t resource, uintptr_t, uintptr_t, uintptr_t)
{
	IOLog("anathema-dp: destroyFramebufferResource(%lu, %p)\n", index, (void *)resource);
	// the pipe's framebuffer goes (mode change, WindowServer leaving): a frame it flipped to is not shown any more, and
	// the scan-out memory may be another one after the mode change (mapped again before the next copy)
	DPState &p = dps(self);
	p.remap = true;
	DPEnv env{self, p};
	anaFrameDrop(p.held, env);
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	if (fb && p.ops && p.ops->release) p.ops->release(fb);
	return 0;
}

// with anametal: a second after the pipe exists, the framebuffer announces its current mode (AnaScanoutOps.announceMode),
// so the accelerator is enabled and the pipe active without waiting for a mode set. One per pipe.
// The call that waits or runs holds the pipe, its accelerator and its framebuffer.
static void dp_announceLater(void *pipe, uint32_t seconds)
{
	DPState &p = dps(pipe);
	uint64_t deadline;
	clock_interval_to_deadline(seconds, kSecondScale, &deadline);
	IOFramebuffer *fb = p.fb;
	AnathemaGA *ga = p.ga;
	fb->retain();
	((OSObject *)ga)->retain();
	((OSObject *)pipe)->retain();
	if (thread_call_enter_delayed(p.announce, deadline)) {  // it was waiting already, with its own references
		((OSObject *)pipe)->release();
		((OSObject *)ga)->release();
		fb->release();
	}
}
static void dp_announceOnce(void *pipe)
{
	DPState &p = dps(pipe);
	if (((IOService *)pipe)->isInactive() || p.fb->isInactive()) return;
	IOReturn r = p.fb && p.ops && p.ops->announceMode ? p.ops->announceMode(p.fb) : kIOReturnUnsupported;
	p.announceTries++;
	// the framebuffer has no work loop until it is first opened: try again every 2 s for a minute
	if (r == kIOReturnNotReady && p.announceTries < 30 && p.announce) {
		dp_announceLater(pipe, 2);
		if (p.announceTries == 1) IOLog("anathema-dp: mode announce: framebuffer not open yet, trying again\n");
		return;
	}
	IOLog("anathema-dp: mode announce for %s (try %d) -> 0x%x\n", p.fb ? p.fb->getName() : "?", p.announceTries, r);
}
static void dp_announce(thread_call_param_t pipe, thread_call_param_t)
{
	IOFramebuffer *fb = dps(pipe).fb;
	OSObject *ga = (OSObject *)dps(pipe).ga;
	dp_announceOnce(pipe);
	((OSObject *)pipe)->release();
	ga->release();
	fb->release();
}

typedef uintptr_t (*dp_init_fn)(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static uintptr_t dp_init(void *self, uintptr_t accel, uintptr_t dm, uintptr_t fb, uintptr_t index, uintptr_t)
{
	const uintptr_t r = ((dp_init_fn)dpVT.family[2 + 266])(self, accel, dm, fb, index);
	const bool ok = anaFamilyBool(r);       // a pipe that failed is dropped: nothing of ours may be started for it
	IOLog("anathema-dp: init(fb %p, index %lu) -> %d\n", (void *)fb, index, ok);
	DPState &p = dps(self);
	AnathemaGA *ga = OSDynamicCast(AnathemaGA, (OSObject *)accel);
	p.ga = ga;
	p.fb = (IOFramebuffer *)fb;
	if (p.fb) p.fb->retain();       // (until dp_free: its events are turned off there)
	if (!p.showLock) p.showLock = IOLockAlloc();
	p.ops = fb ? anaScanoutOpsOf(p.fb, &p.contract) : &legacyOps;
	if (fb)
		IOLog("anathema-dp: pipe %lu on %s: %s, flags 0x%x\n", index, p.fb->getName(),
		      p.contract ? "framebuffer contract" : "no contract (platform functions)", p.ops->flags);
	if (ok && metalOn(ga) && fb) {
		if (!p.announce) p.announce = thread_call_allocate(dp_announce, (thread_call_param_t)self);
		if (p.announce) dp_announceLater(self, 1);
	}
	if (ok)
		fb_install60Hz((IOFramebuffer *)fb);
	PE_parse_boot_argn("anapipelog", &gPipeLog, sizeof gPipeLog);
	uint32_t anvbl = 1;
	PE_parse_boot_argn("anvbl", &anvbl, sizeof(anvbl));      // anvbl=0: no software vbl timer (SMP bisect)
	if (ok && ga) {
		GAState &st = ga->st;
		if (!st.loop) st.loop = IOWorkLoop::workLoop();
		// this pipe's own poll of its frames (before: one poll, for the first pipe only)
		if (st.loop && !p.txPoll) {
			p.loop = st.loop;
			p.loop->retain();
			p.txPoll = IOTimerEventSource::timerEventSource((OSObject *)self, dp_txPoll);
			if (p.txPoll && st.loop->addEventSource(p.txPoll) != kIOReturnSuccess) OSSafeReleaseNULL(p.txPoll);
		}
		if (p.contract && (p.ops->flags & kAnaScanoutDoneEvents) && p.ops->setEvents)
			p.ops->setEvents(p.fb, dp_frameEvent, self);
		if (p.contract && (p.ops->flags & kAnaScanoutHardwareVBL)) {
			IOLog("anathema-dp: pipe %lu: vbl from the framebuffer's display engine, no software vbl\n", index);
		} else if (!st.vblPipe && anvbl && st.loop) {
			if (!st.vblTimer) {
				st.vblTimer = IOTimerEventSource::timerEventSource((OSObject *)ga, dp_vblTick);
				if (st.vblTimer && st.loop->addEventSource(st.vblTimer) != kIOReturnSuccess) OSSafeReleaseNULL(st.vblTimer);
			}
			if (st.vblTimer) {
				st.vblPipe = self;
				st.vblPeriodNS = vblPeriodNS((IOFramebuffer *)fb, st.vblPeriodNS);
				IOLog("anathema-dp: software vbl started, %llu ns a frame\n", st.vblPeriodNS);
				uint64_t period;
				nanoseconds_to_absolutetime(st.vblPeriodNS, &period);
				st.vblNext = mach_absolute_time() + period;
				st.vblTimer->wakeAtTime(st.vblNext);
			} else
				IOLog("anathema-dp: no vbl timer\n");
		}
	}
	return r;
}
#define DP_LOGGED(fn, slot, label)                                                                  \
	static uintptr_t fn(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)    \
	{                                                                                         \
		static int calls;                                                                 \
		if (calls++ < 8)                                                                  \
			IOLog("anathema-dp: %s (enable %d notifies %d)\n", label, DP_FIELD(self, 0x2a8, int), \
			      DP_FIELD(self, 0x2a0, int));                                         \
		((dp_void_fn)dpVT.family[2 + slot])(self);                                         \
		return 0;                                                                         \
	}
DP_LOGGED(dp_enableVBL, 271, "enableVBLInterrupt")
DP_LOGGED(dp_disableVBL, 272, "disableVBLInterrupt")
DP_LOGGED(dp_enableTxInt, 273, "enableTransactionInterrupt")
DP_LOGGED(dp_disableTxInt, 274, "disableTransactionInterrupt")

static IOReturn dp_vblForget(OSObject *ga, void *pipe, void *, void *, void *)    // on the loop: no tick is running
{
	GAState &st = ((AnathemaGA *)ga)->st;
	if (st.vblPipe != pipe) return kIOReturnSuccess;
	st.vblPipe = nullptr;           // the accelerator's next pipe may take the timer
	if (st.vblTimer) st.vblTimer->cancelTimeout();
	return kIOReturnSuccess;
}
struct DPEnd {
	void *pipe;
	DPState &p;
	void eventsOff() { if (p.fb && p.contract && p.ops->setEvents) p.ops->setEvents(p.fb, nullptr, nullptr); }
	void vblOff() { if (p.loop && anaListHas(gAccels, p.ga)) p.loop->runAction(dp_vblForget, (OSObject *)p.ga, pipe); }
	void pollOff()
	{
		if (p.txPoll) {
			p.txPoll->cancelTimeout();
			p.loop->removeEventSource(p.txPoll);
		}
		OSSafeReleaseNULL(p.txPoll);
		OSSafeReleaseNULL(p.loop);
	}
	void frameOff()
	{
		DPEnv env{pipe, p};
		anaFrameDrop(p.held, env);
	}
	void unmap() { OSSafeReleaseNULL(p.sc.vram); }
};
static uintptr_t dp_free(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	DPState &p = dps(self);
	DPEnd end{self, p};
	anaPipeEnd(end);
	if (p.announce) thread_call_free(p.announce);   // (not waiting: that would hold a reference)
	if (p.showLock) IOLockFree(p.showLock);
	OSSafeReleaseNULL(p.fb);
	IOLog("anathema-dp: AnaDisplayPipe %p ends\n", self);
	((dp_void_fn)dpVT.family[2 + AnaFree::slot()])(self);
	return 0;
}

void AnaDisplayPipe::installVT()
{
	bzero(&st, sizeof st);
	const int slots[] = {277, 278, 276, 279, 283, 266, 271, 272, 273, 274, 267, 268, AnaFree::slot()};
	static void *const fns[] = {(void *)dp_performTransaction, (void *)dp_isTransactionComplete,
		(void *)dp_validateTransaction, (void *)dp_submitTransaction, (void *)dp_beginTransaction, (void *)dp_init,
		(void *)dp_enableVBL, (void *)dp_disableVBL, (void *)dp_enableTxInt, (void *)dp_disableTxInt,
		(void *)dp_initFramebufferResource, (void *)dp_destroyFramebufferResource, (void *)dp_free};
	// the framebuffer resource hooks (spec 09) too: a pipe exists only where its accelerator offers pipes
	// (dm_foundFramebuffer), which is where they were installed before as well
	anaInstallVT(this, dpVT, slots, fns, 13);
	IOLog("anathema-dp: AnaDisplayPipe %p\n", this);
}
ANA_DEFINE_CLASS(AnaDisplayPipe, IOAccelDisplayPipe)
