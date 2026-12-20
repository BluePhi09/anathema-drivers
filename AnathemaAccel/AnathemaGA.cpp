// AnathemaGA: a software IOGraphicsAccelerator2 for an unaccelerated framebuffer (QEMU -vga std), so that
// 27's IOPresentment can create a display pipe. Built with runtime vtables (RuntimeVT.h): only the vendor
// hooks below are ours. Slot numbers and hook names come from the family vtables in KDK 26B131 and Tahoe's
// Intel ICL driver (identical layouts). v1: every hook is a logging stub with the simplest plausible answer.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IORangeAllocator.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include "RuntimeVT.h"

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
ANA_SUBCLASS(AnathemaGA, IOGraphicsAccelerator2)
ANA_SUBCLASS(AnaEventMachine, IOAccelEventMachineFast2)
ANA_SUBCLASS(AnaDisplayMachine, IOAccelDisplayMachine)
ANA_SUBCLASS(AnaSurface, IOAccelSurface)
ANA_SUBCLASS(AnaResource, IOAccelResource2)
ANA_SUBCLASS(AnaMemoryMap, IOAccelMemoryMap)
ANA_SUBCLASS(AnaSysMemory, IOAccelSysMemory)
ANA_SUBCLASS(AnaDisplayPipe, IOAccelDisplayPipe)

// ---- the accelerator -----------------------------------------------------------------------------
static AnaVT gaVT = {vt_IOGraphicsAccelerator2, 351};
typedef bool (*start_fn)(void *, IOService *);

static bool gAnametal;            // boot-arg anametal non-zero: the display path WindowServer composites through
// The GPU display path's pipes (gPipes: IOAccelDisplayPipeCapabilities, type-4 clients) only for virtio-gpu with anametal >= 1 and
// anaiop >= 1. A pipe makes CoreDisplay keep IOPresentment on and present through it; until our pipe really
// scans out, that froze std VGA displays with IOPresentment on (Metal team, std-iop A-E). Without a pipe CoreDisplay
// says "no display pipes are present" and goes back to the framebuffer by itself.
static bool gPipes;
static bool gRealScreen;   // the framebuffer is a real panel's memory (Radeon), not virtio-gpu's guest pages
// Any other display with anametal unset (std VGA, IONDRV, real hardware: main's default path) keeps the display pipe the
// accelerator always offered there: capabilities, type-4 clients, a pipe per framebuffer. CoreDisplay does not use it
// while IOPresentment is off (fix39/fix40 on release disks). gPipes alone decides what is new (endpoint, gamma, flips).
static bool gLegacyPipes;
static bool pipesOffered() { return gPipes || gLegacyPipes; }
bool anathemaDisplayPipesOn() { return gPipes; }     // for the AGDC service (AnathemaAccel.cpp)
static IOService *gGA;             // the accelerator (one per PCI device)

static uintptr_t ga_start(void *self, uintptr_t provider, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	IOLog("anathema-ga: start on %s\n", ((IOService *)provider)->getName());
	// The Metal display path (anametal) is for virtio-gpu only. Any other display (QEMU's std VGA, real hardware)
	// gets no accelerator at all with anametal, so it stays on the software path that works there: an accelerator
	// with a display pipe but no working Metal device is what CoreDisplay must never see.
	uint32_t anametal = 0;
	bool metal = PE_parse_boot_argn("anametal", &anametal, sizeof anametal) && anametal;
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, (IOService *)provider);
	const uint32_t pciID = pci ? pci->configRead32(kIOPCIConfigVendorID) : 0;
	// Or the Strix Point Radeon, whose Vulkan driver (RADV over AnathemaRadeon.kext) the Metal layer runs on: anametal=1
	// only, so just WindowServer (with anaiop, below) and the programs that ask get the device. The display pipe copies
	// each frame into the firmware's framebuffer, whoever drives it.
	const bool radeon = pciID == 0x150e1002 && anametal == 1;
	if (metal && pciID != 0x10501af4 && !radeon) {
		IOLog("anathema-ga: anametal=%u on PCI %08x (not virtio-gpu, not a Radeon with anametal=1): no accelerator here\n", anametal, pciID);
		return false;
	}
	uint32_t anaiop = 0;
	gRealScreen = radeon;
	gPipes = metal && (pciID == 0x10501af4 || radeon) && PE_parse_boot_argn("anaiop", &anaiop, sizeof anaiop) && anaiop;
	gLegacyPipes = !metal && pciID != 0x10501af4;
	IOLog("anathema-ga: display pipes %s (PCI %08x, anametal %u, anaiop %u)\n",
	      gPipes ? "on" : gLegacyPipes ? "as before (not used while IOPresentment is off)" : "off", pciID,
	      anametal, anaiop);
	bool ok = ((start_fn)gaVT.family[2 + 184])(self, (IOService *)provider);
	IOLog("anathema-ga: IOGraphicsAccelerator2::start -> %d, IOAccelIndex %s\n", ok,
	      ((IOService *)self)->getProperty("IOAccelIndex") ? "set" : "missing");
	if (ok) {
		if (!pipesOffered()) ((IOService *)self)->removeProperty("IOAccelDisplayPipeCapabilities");
		// GPUWrangler pairs a GPU with its accelerator through IOAccelIndex on a registered IOAccelerator
		if (!((IOService *)self)->getProperty("IOAccelIndex"))
			((IOService *)self)->setProperty("IOAccelIndex", (unsigned long long)0, 32);
		// WindowServer composites with Metal only on a display's own accelerator: GPUWrangler pairs the display with
		// this one, so the Metal device (the Metal layer's plugin, which works through Vulkan and only takes this
		// accelerator's registry ID) is named here. Only with the boot-arg anametal non-zero; else nothing changes.
		if (metal) {
			IOService *ga = (IOService *)self;
			gAnametal = true;
			gGA = ga;
			// what Metal and CoreDisplay read on an accelerator (spec 03, step 6): a revision number (>= 2 adds a
			// capability bit), and none of the marks that make Metal skip a device
			if (!ga->getProperty("IOAccelRevision")) ga->setProperty("IOAccelRevision", 2ull, 32);
			ga->removeProperty("Removable");
			ga->removeProperty("SafeEjectRequested");
			ga->setProperty("MetalPluginName", "AnathemaMetal");
			ga->setProperty("MetalPluginClassName", "AnathemaMetalDevice");
			// the memory figures display accelerators carry: the virtio-gpu host-visible region where there is one
			// (AnathemaVirtGPU's "hostmem"), else 1 GiB as the Metal layer's probe says
			uint64_t vram = 1ull << 30;
			if (IOService *v = IOService::copyMatchingService(IOService::serviceMatching("AnathemaVirtGPU"))) {
				if (OSNumber *n = OSDynamicCast(OSNumber, v->getProperty("hostmem")))
					if (n->unsigned64BitValue()) vram = n->unsigned64BitValue();
				v->release();
			}
			ga->setProperty("VRAM,totalMB", vram >> 20, 32);
			// the family keeps its own PerformanceStatistics: the two VRAM figures are added to what is there
			OSDictionary *old = OSDynamicCast(OSDictionary, ga->getProperty("PerformanceStatistics"));
			OSDictionary *stats = old ? OSDictionary::withDictionary(old) : OSDictionary::withCapacity(2);
			if (stats) {
				OSNumber *used = OSNumber::withNumber(0ull, 64), *avail = OSNumber::withNumber(vram, 64);
				if (used && avail) {
					stats->setObject("vramUsedBytes", used);
					stats->setObject("vramFreeBytes", avail);
					ga->setProperty("PerformanceStatistics", stats);
				}
				OSSafeReleaseNULL(used);
				OSSafeReleaseNULL(avail);
				stats->release();
			}
			IOLog("anathema-ga: anametal=%u: Metal plugin AnathemaMetal (AnathemaMetalDevice) on this accelerator, %llu MiB\n",
			      anametal, vram >> 20);
		}
		((IOService *)self)->registerService();
	}
	return ok;
}

static uintptr_t ga_getStampMemory(void *self, uintptr_t outIndex, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	static IOBufferMemoryDescriptor *stamps;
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
	if (gPipes) {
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
	if (gAnametal && pipe && f) {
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
typedef IOReturn (*ga_nuc_fn)(void *, task_t, void *, UInt32, IOUserClient **);
static uintptr_t ga_newUserClient(void *self, uintptr_t task, uintptr_t sec, uintptr_t type, uintptr_t handler, uintptr_t)
{
	IOReturn r = ((ga_nuc_fn)gaVT.family[2 + 239])(self, (task_t)task, (void *)sec, (UInt32)type, (IOUserClient **)handler);
	static int calls;
	if (calls++ < 40 || r)
		IOLog("anathema-ga: newUserClient(type %lu) -> 0x%x %s\n", type, r,
		      (!r && handler && *(IOUserClient **)handler) ? (*(IOUserClient **)handler)->getMetaClass()->getClassName() : "");
	// opens per type and outcome, for the display-path checks (spec 03, step 5): "type N" = opened, "type N
	// refused" = an error, in the property AnathemaGAClientOpens
	if (gAnametal && type < 64) {
		static uint32_t opened[64], refused[64];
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
	c[0x47] = pipesOffered() ? 1 : 0;      // display-pipe user clients (type 4) only where there are pipes
	*(uint64_t *)(c + 0x48) = 0xf;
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
	if (!gPipes) return ((ga_rtype_fn)gaVT.family[2 + 288])(self, (void *)surface);
	static int calls;
	if (calls++ < 3) IOLog("anathema-ga: resourceTypeForIOSurface -> 0x80 (system memory only)\n");
	return 0x80;
}
ANA_STUB(ga_newVidMemory, "newVidMemory", 0)

void AnathemaGA::installVT()
{
	static const int slots[] = {239, 289, 329, 184, 271, 273, 307, 310, 312, 313, 314, 320, 324, 325, 326, 327, 328, 332, 333, 334, 337, 288};
	static void *const fns[] = {(void *)ga_newUserClient, (void *)ga_createDisplayPipe, (void *)ga_newDisplayPipe, (void *)ga_start, (void *)ga_getStampMemory, (void *)ga_new<AnaEventMachine>,
		(void *)ga_newTask, (void *)ga_populateAccelConfig, (void *)ga_configureDevice, (void *)ga_teardownDevice,
		(void *)ga_newTask, (void *)ga_new<AnaDisplayMachine>, (void *)ga_newGLContext, (void *)ga_newCLContext,
		(void *)ga_new<AnaSurface>, (void *)ga_new2DContext, (void *)ga_newVideoContext, (void *)ga_new<AnaSysMemory>,
		(void *)ga_newVidMemory, (void *)ga_new<AnaResource>, (void *)ga_new<AnaMemoryMap>, (void *)ga_resourceTypeForIOSurface};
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
	bool ok = ((em_init_fn)emVT.family[2 + 35])(self, (void *)accel, (unsigned int)channels, (int)arg);
	static IOBufferMemoryDescriptor *stampPage;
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
	return ok;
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
	if (!pipesOffered()) {
		IOLog("anathema-ga: no display pipe for %s (pipes off)\n", fb ? ((IOService *)fb)->getName() : "null");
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
		uintptr_t r = gPipes ? 1 : 0;                                                              \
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
// unsupported / never. Here there is no hardware: performTransaction copies the transaction's plane-0
// IOSurface into the framebuffer's VRAM, and the transaction is complete as soon as that returns.
static AnaVT dpVT = {vt_IOAccelDisplayPipe, 306};

struct AnaScanout {
	IOMemoryMap *vram;
	uint8_t *base;
	uint32_t width, height, rowBytes, depthBytes;
};
// one per framebuffer (AnathemaFB gives each virtio-gpu output its own), found by the framebuffer pointer
static AnaScanout gScanouts[8];
static IOFramebuffer *gScanoutFB[8];
static AnaScanout *scanoutFor(IOFramebuffer *fb)
{
	for (int i = 0; i < 8; i++)
		if (gScanoutFB[i] == fb) return &gScanouts[i];
	for (int i = 0; i < 8; i++)
		if (!gScanoutFB[i]) { gScanoutFB[i] = fb; return &gScanouts[i]; }
	return nullptr;
}
static const OSSymbol *gFlushSym;   // "AnathemaFBFlush", made on first use (no guard variables in the kernel)

// ---- the real panel's frame by the GPU's copy engine ---------------------------------------------------------
// AnathemaRadeon (radeonpresent=1) copies a whole surface to the panel. Its first frames are checked here against the
// surface, through the processor; one wrong pixel or one failure and the processor copies every frame again.
static IOService *gPresenter;
static bool gPresentOff;
static uint32_t gPresented;
static bool dp_present(AnaScanout *sc, IOMemoryDescriptor *md, uint32_t off, uint32_t w, uint32_t h, uint32_t bpr)
{
	static const OSSymbol *sym;
	static uint32_t asked;
	if (gPresentOff || w != sc->width || h != sc->height || bpr != sc->rowBytes) return false;
	if (!gPresenter) {
		uint32_t on = 0;
		if (!PE_parse_boot_argn("radeonpresent", &on, sizeof on) || !on) {
			gPresentOff = true;
			return false;
		}
		if (asked++ % 30) return false;         // not attached yet: now and then
		OSDictionary *match = IOService::serviceMatching("AnathemaRadeon");
		if (match) {
			gPresenter = IOService::copyMatchingService(match);
			match->release();
		}
		if (!gPresenter) return false;
	}
	if (!sym) sym = OSSymbol::withCStringNoCopy("AnathemaRadeonPresent");
	if (!sym) return false;
	uint64_t t0 = mach_absolute_time();
	IOReturn r = gPresenter->callPlatformFunction(sym, true, md, (void *)(uintptr_t)off, (void *)(uintptr_t)bpr,
	                                              (void *)(((uintptr_t)h << 32) | w));
	uint64_t t1 = mach_absolute_time(), ns;
	if (r == kIOReturnNotReady) return false;   // the GPU is still coming up
	if (r != kIOReturnSuccess) {
		gPresentOff = true;
		IOLog("anathema-dp: gpu copy refused (0x%x): the processor copies\n", r);
		return false;
	}
	absolutetime_to_nanoseconds(t1 - t0, &ns);
	if (gPresented < 4) {
		IOMemoryMap *map = md->map(kIOMapReadOnly);
		uint32_t bad = 0, seen = 0, nonzero = 0;
		if (map && off + (uint64_t)bpr * h <= map->getLength()) {
			const uint8_t *src = (const uint8_t *)map->getVirtualAddress() + off;
			for (uint32_t y = 0; y < 32; y++)
				for (uint32_t x = 0; x < 32; x++) {
					size_t at = (size_t)((uint64_t)(h - 1) * y / 31) * bpr + (size_t)((uint64_t)(w - 1) * x / 31) * 4;
					uint32_t a = *(const volatile uint32_t *)(src + at), b = *(const volatile uint32_t *)(sc->base + at);
					seen++;
					nonzero += (a & 0xffffff) != 0;
					bad += ((a ^ b) & 0xffffff) != 0;       // (the panel ignores the top byte)
				}
		}
		if (map) map->release();
		IOLog("anathema-dp: gpu copy %u: %llu us, %u of %u pixels checked differ (%u not black)\n", gPresented + 1,
		      ns / 1000, bad, seen, nonzero);
		if (!seen || bad) {
			gPresentOff = true;
			IOLog("anathema-dp: gpu copy not trusted: the processor copies\n");
			return false;
		}
	}
	gPresented++;
	return true;
}

// ---- the real panel's copy -------------------------------------------------------------------------------
// A surface whose memory the processor does not cache (write-combined, as display surfaces often are) reads at some
// tens of MB/s with memcpy. SSE4.1's streaming load reads such memory a cache line at a time. The kernel is built
// without SSE, so the four registers used are saved and put back here, with interrupts off so that nothing runs in
// between (a kernel thread's registers are not kept across a switch).
extern "C" boolean_t ml_set_interrupts_enabled(boolean_t);
static void streamBlocks(uint8_t *dst, const uint8_t *src, size_t blocks)   // 64 bytes each, src 16-byte aligned
{
	uint8_t save[64];
	__asm__ volatile(
	    "movdqu %%xmm0, 0(%3)\n\t movdqu %%xmm1, 16(%3)\n\t movdqu %%xmm2, 32(%3)\n\t movdqu %%xmm3, 48(%3)\n"
	    "1:\n\t movntdqa 0(%1), %%xmm0\n\t movntdqa 16(%1), %%xmm1\n\t movntdqa 32(%1), %%xmm2\n\t movntdqa 48(%1), %%xmm3\n\t"
	    "movdqu %%xmm0, 0(%0)\n\t movdqu %%xmm1, 16(%0)\n\t movdqu %%xmm2, 32(%0)\n\t movdqu %%xmm3, 48(%0)\n\t"
	    "add $64, %0\n\t add $64, %1\n\t dec %2\n\t jnz 1b\n\t"
	    "movdqu 0(%3), %%xmm0\n\t movdqu 16(%3), %%xmm1\n\t movdqu 32(%3), %%xmm2\n\t movdqu 48(%3), %%xmm3\n\t mfence"
	    : "+r"(dst), "+r"(src), "+r"(blocks)
	    : "r"(save)
	    : "memory", "cc");
}
static void streamCopy(uint8_t *dst, const uint8_t *src, size_t n)
{
	if ((uintptr_t)src & 15) {
		memcpy(dst, src, n);
		return;
	}
	while (n >= 64) {
		size_t part = n > 4096 ? 4096 : n & ~(size_t)63;   // interrupts stay off for a page at most
		boolean_t was = ml_set_interrupts_enabled(FALSE);
		streamBlocks(dst, src, part / 64);
		ml_set_interrupts_enabled(was);
		dst += part;
		src += part;
		n -= part;
	}
	if (n) memcpy(dst, src, n);
}
// which side of the copy is slow, measured once on 1 MiB of the first frame, and which read is the faster one
static bool gStream;
static void probeCopy(uint8_t *dst, const uint8_t *src, size_t len)
{
	const size_t n = 1u << 20;
	static bool done;
	if (done || len < n) return;
	done = true;
	uint8_t *tmp = (uint8_t *)IOMallocAligned(n, 64);
	if (!tmp) return;
	uint64_t t0 = mach_absolute_time();
	memcpy(tmp, src, n);
	uint64_t t1 = mach_absolute_time();
	streamCopy(tmp, src, n);
	uint64_t t2 = mach_absolute_time();
	memcpy(dst, tmp, n);
	uint64_t t3 = mach_absolute_time();
	uint64_t plain, stream, write;
	absolutetime_to_nanoseconds(t1 - t0, &plain);
	absolutetime_to_nanoseconds(t2 - t1, &stream);
	absolutetime_to_nanoseconds(t3 - t2, &write);
	IOFreeAligned(tmp, n);
	gStream = stream * 2 < plain;
	IOLog("anathema-dp: 1 MiB probe: surface read %llu us (memcpy), %llu us (streaming), panel write %llu us -> %s\n",
	      plain / 1000, stream / 1000, write / 1000, gStream ? "streaming reads" : "memcpy");
}

static bool dp_mapVRAM(IOFramebuffer *fb, AnaScanout *sc)
{
	IODisplayModeID mode = 0;
	IOIndex depth = 0;
	IOPixelInformation info;
	bzero(&info, sizeof info);
	if (fb->getCurrentDisplayMode(&mode, &depth) != kIOReturnSuccess ||
	    fb->getPixelInformation(mode, depth, kIOFBSystemAperture, &info) != kIOReturnSuccess)
		return false;
	if (info.activeWidth != sc->width || info.activeHeight != sc->height || info.bytesPerRow != sc->rowBytes) {
		if (sc->vram) {
			sc->vram->release();
			sc->vram = nullptr;
		}
	}
	if (!sc->vram) {
		// AnathemaFB on virtio-gpu scans out ordinary guest pages: a cached mapping of them copies faster than the
		// write-combining aperture mapping (boot-arg anapipewc=1 keeps the aperture, for comparison). Other
		// framebuffers: the aperture, write-combining.
		static const OSSymbol *memSym;
		uint32_t wc = 0;
		PE_parse_boot_argn("anapipewc", &wc, sizeof wc);
		if (!memSym) memSym = OSSymbol::withCStringNoCopy("AnathemaFBScanoutMemory");
		IOMemoryDescriptor *pages = nullptr;
		bool cached = false;
		if (!wc && memSym && fb->callPlatformFunction(memSym, false, &pages, nullptr, nullptr, nullptr) == kIOReturnSuccess && pages) {
			// a real screen's memory: the default mapping of it is uncached (337 ms a 2880x1800 frame on a Zenbook),
			// so take the write-combining aperture below instead. (IODeviceMemory::withRange() does not make an object
			// of that class, so the descriptor cannot be asked what it is.)
			sc->vram = gRealScreen ? nullptr : pages->map();
			cached = sc->vram != nullptr;
			pages->release();
		}
		if (!sc->vram) {
			IODeviceMemory *aperture = fb->getApertureRange(kIOFBSystemAperture);
			if (aperture) {
				sc->vram = aperture->map(kIOMapWriteCombineCache);
				aperture->release();
			}
			if (!sc->vram && gRealScreen && memSym) {
				pages = nullptr;
				if (fb->callPlatformFunction(memSym, false, &pages, nullptr, nullptr, nullptr) == kIOReturnSuccess && pages) {
					sc->vram = pages->map();
					pages->release();
					cached = sc->vram != nullptr;
				}
			}
		}
		if (!sc->vram)
			return false;
		if (!sc->vram->getVirtualAddress() || (uint64_t)info.bytesPerRow * info.activeHeight > sc->vram->getLength() ||
		    (uint64_t)info.activeWidth * (info.bitsPerPixel / 8) > info.bytesPerRow) {
			sc->vram->release();
			sc->vram = nullptr;
			return false;
		}
		sc->base = (uint8_t *)sc->vram->getVirtualAddress();
		sc->width = info.activeWidth;
		sc->height = info.activeHeight;
		sc->rowBytes = info.bytesPerRow;
		sc->depthBytes = info.bitsPerPixel / 8;
		IOLog("anathema-dp: scanout %ux%u, %u bytes/row, %u bpp, %s %p (%llu bytes)\n", sc->width,
		      sc->height, sc->rowBytes, (unsigned)info.bitsPerPixel, cached ? "framebuffer pages (default)" : "aperture (write-combining)", sc->base,
		      (unsigned long long)sc->vram->getLength());
	}
	return sc->base != nullptr;
}

// What the pipe shows, uncapped but rate-limited (the per-call logs stop after the first few transactions):
// each surface's first appearance and every change of its look (black, or a sample of its pixels), and a summary
// every 5 s while transactions flow: count, surfaces seen, and where the time goes (submit to perform, which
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
		dp_look(sc->base, sc->width, sc->height, sc->rowBytes, (uint64_t)sc->rowBytes * sc->height, &l);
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
		dp_look(sc->base, sc->width, sc->height, sc->rowBytes, (uint64_t)sc->rowBytes * sc->height, &gFBLast);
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
static uint64_t gSubmitAt, gTxCount, gSumQ, gSumMap, gSumCopy, gSumFlush, gWinStart, gFlips, gFlipNs;

// Zero copy: a plane-0 surface whose pixels are a virtio-gpu blob (made over a blob's mapping in the host-visible
// region, or the surface's own pages as a guest blob) is scanned out as the blob by AnathemaFB; nothing is copied.
// Anything else returns false and is copied. Same layout as AnathemaFB's VPipeFrame (virtio_gpu.h).
static void dp_summary(uint64_t t3);
static uint64_t gFlipSeq;           // the live transaction's flip, until the host has taken it (0: none)
static IOFramebuffer *gFlipFB;
static uint64_t gFlipAt;            // when that flip was sent
static bool gFlipWaited;            // it was not answered yet when the family first asked
static void *gVBLPipe;             // the pipe the software VBL (and the flip poll) signal
static uint64_t gFlipWaits, gFlipWaitNs;
// from performTransaction to the family being told that the transaction is complete: the same measure for frames copied
// and shown in place (WindowServer owns the pipe, so nothing outside can time it there)
static uint64_t gPerfAt, gDoneN, gDoneSum, gDoneMax;
struct DPFrame { uint64_t pa, need; uint32_t sid, w, h, stride, format; OSObject *surface; IOMemoryDescriptor *md;
                 uint64_t mdOffset; uint64_t seq; };
static const OSSymbol *gShowSym, *gHVSym, *gReleaseSym;
static uint64_t gHVBase, gHVLen;
static bool gHVAsked;
static bool dp_flip(IOFramebuffer *fb, AnaScanout *sc, void *sfc, IOMemoryDescriptor *md, uint32_t off, uint32_t w,
                    uint32_t h, uint32_t bpr, bool *inBlob)
{
	uint32_t fmt = sfc_getPixelFormat(sfc);
	// only linear, uncompressed pixels can go to the host as they are (as Apple's paravirtual mapper: plane 0's
	// address format and compression type both 0, gpu-cleanroom spec 17); anything else is copied
	bool linear = sfc_getPlaneAddressFormat(sfc, 0) == 0 && sfc_getCompressionTypeOfPlane(sfc, 0) == 0;
	bool fits = linear && w == sc->width && h == sc->height && bpr >= w * 4 && (fmt == 'BGRA' || fmt == 'BGRX');
	uint64_t t0 = mach_absolute_time();
	if (!gShowSym) gShowSym = OSSymbol::withCStringNoCopy("AnathemaFBPipeShow");
	if (!gHVSym) gHVSym = OSSymbol::withCStringNoCopy("AnathemaFBHostVisible");
	if (!gShowSym || !gHVSym) return false;
	if (!gHVAsked) {
		gHVAsked = true;
		if (fb->callPlatformFunction(gHVSym, false, &gHVBase, &gHVLen, nullptr, nullptr) != kIOReturnSuccess)
			gHVBase = gHVLen = 0;
	}
	if (!w || !h) return false;
	DPFrame f = {0, (uint64_t)bpr * (h - 1) + (uint64_t)w * 4, sfc_getSurfaceID(sfc), w, h, bpr, 0, (OSObject *)sfc, md, off, 0};
	// where the surface's pages are: only worth walking when they start in the host-visible region
	if (gHVLen && md->prepare() == kIOReturnSuccess) {
		IOByteCount seg = 0;
		addr64_t pa = md->getPhysicalSegment(off, &seg, kIOMemoryMapperNone);
		if (pa >= gHVBase && pa < gHVBase + gHVLen) {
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
	IOReturn r = fb->callPlatformFunction(gShowSym, false, &f, nullptr, nullptr, nullptr);
	static int logged;
	if (logged < 8 || (r == kIOReturnSuccess) != (gFlips > 0)) {
		logged++;
		IOLog("anathema-dp: surface %u: %s (pages %s the host-visible region) -> 0x%x\n", f.sid,
		      r == kIOReturnSuccess ? "scanned out in place" : "copied", f.pa ? "in" : "not in", r);
	}
	if (r != kIOReturnSuccess) return false;
	// the transaction completes once the host has taken the flip (its fenced flush answered): until then the buffer
	// it replaces may still be read by the host, and CoreDisplay would draw into it again (isTransactionComplete)
	gFlipFB = fb;
	gFlipAt = mach_absolute_time();
	gFlipWaited = false;
	gFlipSeq = f.seq;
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
static void dp_summary(uint64_t t3)
{
	uint64_t ns = 0;
	if (!gWinStart) gWinStart = t3;
	absolutetime_to_nanoseconds(t3 - gWinStart, &ns);
	if (ns < 5000000000ull) return;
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
	IOLog("anathema-dp: start to completion: %llu us each, worst %llu us (%llu transactions)\n", da / 1000, dm / 1000, gDoneN);
	gDoneN = gDoneSum = gDoneMax = 0;
	gTxCount = gSumQ = gSumMap = gSumCopy = gSumFlush = gFlips = gFlipNs = gFlipWaits = gFlipWaitNs = 0;
	gWinStart = t3;
	if (gPipeLog) dp_logSummary();
}
static uintptr_t dp_performTransaction(void *self, uintptr_t tx, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	static int calls;
	bool log = calls++ < 6;
	gPerfAt = mach_absolute_time();
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	void *sfc = fam_tx_getPlaneIOSurface((void *)tx, 0, 0);
	if (!fb || !sfc) {
		if (log)
			IOLog("anathema-dp: transaction %d: fb %p surface %p, nothing to show\n", calls, fb, sfc);
		return kIOReturnSuccess;
	}
	AnaScanout *sc = scanoutFor(fb);
	if (!sc || !dp_mapVRAM(fb, sc)) {
		if (log)
			IOLog("anathema-dp: transaction %d: no VRAM mapping\n", calls);
		return kIOReturnSuccess;
	}
	IOMemoryDescriptor *md = sfc_getMemoryDescriptor(sfc);
	uint32_t w = sfc_getWidth(sfc), h = sfc_getHeight(sfc), bpr = sfc_getBytesPerRow(sfc), off = sfc_getBaseOffset(sfc);
	if (log)
		IOLog("anathema-dp: transaction %d: surface %u %ux%u bpr %u fmt %08x off %u md %p\n", calls,
		      sfc_getSurfaceID(sfc), w, h, bpr, sfc_getPixelFormat(sfc), off, md);
	if (!md)
		return kIOReturnSuccess;
	bool inBlob = false;
	const bool track = gPipeLog && sc->depthBytes == 4;
	if (track) dp_logBefore(sc);
	if (dp_flip(fb, sc, sfc, md, off, w, h, bpr, &inBlob)) {
		if (track && !inBlob) dp_logAfter(sc, sfc, true);       // (a host blob's pages are far too slow to read)
		return kIOReturnSuccess;
	}
	if (inBlob) {
		// the surface's pages are a blob in the host-visible region, which the processor reads at a few MB/s
		// (uncached device memory): a copy of a frame would take seconds. Not shown; the output keeps its picture.
		static int skipped;
		if (skipped++ < 4) IOLog("anathema-dp: surface %u is a blob the output could not show: not copied\n", sfc_getSurfaceID(sfc));
		return kIOReturnSuccess;
	}
	uint64_t t0 = mach_absolute_time();
	IOMemoryMap *map = md->map();
	if (!map)
		return kIOReturnSuccess;
	if (off >= map->getLength()) {
		map->release();
		return kIOReturnSuccess;
	}
	uint64_t t1 = mach_absolute_time();
	const uint8_t *src = (const uint8_t *)map->getVirtualAddress() + off;
	uint64_t srcLen = map->getLength();
	uint32_t rows = h < sc->height ? h : sc->height;
	uint32_t px = w < sc->width ? w : sc->width;
	// the surface's pixels as the framebuffer's 32-bit xRGB: 8-bit BGRA copies as it is; 10-bit ARGB2101010
	// ('l10r', 'w30r': CoreDisplay's BGR10A2 surfaces) keeps the top 8 bits of each channel; anything else (half
	// float 'RGhA', 8- or 16-bit formats) is not shown rather than shown wrong
	const uint32_t fmt = sfc_getPixelFormat(sfc), spp = w ? bpr / w : 0;
	const bool ten = fmt == 'l10r' || fmt == 'w30r';
	const bool ok = sc->depthBytes == 4 && spp >= 4 && (ten || fmt == 'BGRA' || fmt == 0 || spp == 4);
	if (!ok) {
		static uint32_t lastBad;
		if (fmt != lastBad) {
			lastBad = fmt;
			IOLog("anathema-dp: surface format %08x (%u bytes/pixel) is not shown on this %u-byte framebuffer\n",
			      fmt, spp, sc->depthBytes);
		}
		map->release();
		return kIOReturnSuccess;
	}
	// (AnathemaFB's own writes check must not take this copy for somebody else's)
	static const OSSymbol *copySym;
	if (!copySym) copySym = OSSymbol::withCStringNoCopy("AnathemaFBPipeCopy");
	if (copySym) fb->callPlatformFunction(copySym, false, nullptr, nullptr, nullptr, nullptr);
	const bool byGPU = gRealScreen && !ten && dp_present(sc, md, off, w, h, bpr);
	if (gRealScreen && !ten && !byGPU && srcLen > off) probeCopy(sc->base, src, (size_t)(srcLen - off));
	for (uint32_t y = byGPU ? rows : 0; y < rows; y++) {
		if (off + (uint64_t)y * bpr + (uint64_t)px * 4 > srcLen)
			break;
		uint8_t *dst = sc->base + (size_t)y * sc->rowBytes;
		const uint8_t *line = src + (size_t)y * bpr;
		if (!ten) {
			if (gStream) streamCopy(dst, line, (size_t)px * 4);
			else memcpy(dst, line, (size_t)px * 4);
			continue;
		}
		const uint32_t *s32 = (const uint32_t *)line;
		uint32_t *d32 = (uint32_t *)dst;
		for (uint32_t x = 0; x < px; x++) {
			uint32_t v = s32[x];
			d32[x] = 0xff000000u | (((v >> 22) & 0xff) << 16) | (((v >> 12) & 0xff) << 8) | ((v >> 2) & 0xff);
		}
	}
	// Drain write-combined panel stores before reporting the copy complete.
	if (gRealScreen) __asm__ volatile("sfence" ::: "memory");
	uint64_t t2 = mach_absolute_time();
	if (gRealScreen && !gTxCount && !gWinStart) {
		uint64_t ns;
		absolutetime_to_nanoseconds(t2 - t1, &ns);
		IOLog("anathema-dp: first panel copy %llu us, %ux%u, fmt %08x, by the %s\n", ns / 1000, px, rows, fmt,
		      byGPU ? "gpu" : "processor");
	}
	dp_noteSurface(sfc_getSurfaceID(sfc), w, h, fmt, src, bpr, srcLen - off);
	if (track) dp_logAfter(sc, sfc, false);
	map->release();
	// transactions per second as a property of the pipe (the display path's screen rate)
	if (gAnametal) {
		static uint64_t windowStart, count;
		uint64_t now = mach_absolute_time(), ns = 0;
		count++;
		absolutetime_to_nanoseconds(now - windowStart, &ns);
		if (ns >= 1000000000ull) {
			((IOService *)self)->setProperty("AnathemaPipeTransactionsPerSecond", count * 1000000000ull / ns, 32);
			windowStart = now;
			count = 0;
		}
	}
	// a framebuffer whose scanout lives in guest memory (AnathemaFB on virtio-gpu) pushes it to the host now;
	// the others answer success or unsupported and nothing happens
	if (!gFlushSym) gFlushSym = OSSymbol::withCStringNoCopy("AnathemaFBFlush");
	if (gFlushSym) fb->callPlatformFunction(gFlushSym, false, nullptr, nullptr, nullptr, nullptr);
	dp_noteTiming(t0, t1, t2, mach_absolute_time());
	return kIOReturnSuccess;
}
// complete when nothing is pending, or the host has taken the live transaction's flip; otherwise the family waits
// (watchdog 300 ms) for signalTransactionInterrupt, which the poll below gives once the flip's answer is there
static const OSSymbol *gDoneSym;
static IOTimerEventSource *gTxPoll;
static bool dp_flipDone()
{
	uint64_t seq = gFlipSeq;
	if (!seq || !gFlipFB) return true;
	if (!gDoneSym) gDoneSym = OSSymbol::withCStringNoCopy("AnathemaFBPipeDone");
	// (AnathemaFB says done as well when the host leaves the flip unanswered for 400 ms: vgPipeDone)
	if (gDoneSym && gFlipFB->callPlatformFunction(gDoneSym, false, &seq, nullptr, nullptr, nullptr) != kIOReturnSuccess)
		return false;
	// the family and the poll ask on different threads: only this flip is cleared, not one sent meanwhile
	if (OSCompareAndSwap64(seq, 0, &gFlipSeq) && gFlipWaited) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - gFlipAt, &ns);
		gFlipWaits++;
		gFlipWaitNs += ns;
	}
	return true;
}
static uintptr_t dp_isTransactionComplete(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	if (dp_flipDone()) {
		if (uint64_t at = gPerfAt) {
			uint64_t d = mach_absolute_time() - at;
			gPerfAt = 0;
			gDoneN++;
			gDoneSum += d;
			if (d > gDoneMax) gDoneMax = d;
		}
		return 1;
	}
	gFlipWaited = true;
	if (gTxPoll) gTxPoll->setTimeoutUS(500);
	return 0;
}
static void dp_txPoll(OSObject *, IOTimerEventSource *t)
{
	// asks until AnathemaFB says the flip is done or given up. No limit of its own: the family asks again every few ms
	// (its watchdog, once 300 ms have passed), and a count started over on each of those never ran out
	if (!dp_flipDone()) t->setTimeoutUS(500);
	else if (gVBLPipe) fam_pipe_signalTransactionInterrupt(gVBLPipe, gVBLPipe);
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
// VBL: the family's enableVBLInterrupt only arms the framebuffer's hardware VBL interrupt, which QEMU's VGA
// never raises, so VBL notify requests from WindowServer would never complete. A 60 Hz timer on our own work
// loop stands in for the interrupt and calls the family's signalVBLInterrupt (normally run from the primary
// interrupt), which wakes the pipe's gated VBL handler. Pipe fields (KDK 26B131): +0x2a8 VBL enable count,
// +0x2a0 pending VBL notifies, +0x281 transaction interrupt enabled.
static IOWorkLoop *gVBLLoop;
static IOTimerEventSource *gVBLTimer;
static uint64_t gVBLTicks;
#define DP_FIELD(p, off, type) (*(volatile type *)((uint8_t *)(p) + (off)))
// The software VBL runs at the current mode's refresh (pixel clock / (htotal x vtotal)), the same rate the
// framebuffer and the AGDC endpoint (0x921) report, so CoreDisplay's frame pacing matches the VBLs it gets.
// 60 Hz when the framebuffer has no usable timing.
static uint64_t gVBLPeriodNS = 16666667, gVBLNext;
static uint64_t vblPeriodNS(IOFramebuffer *fb)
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
			if (p >= 4000000 && p <= 50000000) ns = p;    // 20..250 Hz, else keep 60
		}
	}
	if (ns != gVBLPeriodNS)
		IOLog("anathema-dp: software vbl at %llu.%03llu Hz (mode %d)\n", 1000000000000ull / ns / 1000,
		      1000000000000ull / ns % 1000, (int)mode);
	return ns;
}
static void dp_vblTick(OSObject *, IOTimerEventSource *t)
{
	void *pipe = gVBLPipe;
	if (pipe) {
		fam_pipe_signalVBLInterrupt(pipe, pipe);
		gVBLTicks++;
		if (gVBLTicks == 60 || gVBLTicks == 600 || gVBLTicks == 3600 || gVBLTicks % 36000 == 0)
			IOLog("anathema-dp: vbl tick %llu: enable %d notifies %d txint %d\n", gVBLTicks,
			      DP_FIELD(pipe, 0x2a8, int), DP_FIELD(pipe, 0x2a0, int), DP_FIELD(pipe, 0x281, uint8_t));
	}
	// the next tick on a fixed grid (relative timeouts drift by the handler's latency every frame); after a stall,
	// start the grid again from now instead of firing a burst of late ticks
	if (gVBLTicks % 60 == 0) gVBLPeriodNS = vblPeriodNS(pipe ? fam_pipe_getFramebuffer(pipe) : nullptr);
	uint64_t now = mach_absolute_time(), period;
	nanoseconds_to_absolutetime(gVBLPeriodNS, &period);
	gVBLNext += period;
	if (gVBLNext <= now) gVBLNext = now + period;
	t->wakeAtTime(gVBLNext);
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
	if (!fb || gFbVT[0])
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
// over the framebuffer's aperture (on virtio-gpu, AnathemaFB's framebuffer in guest memory, which the pipe copies
// plane 0 into). The accelerator's system-memory factory (slot 332) already makes AnaSysMemory objects.
static uintptr_t dp_initFramebufferResource(void *self, uintptr_t index, uintptr_t resource, uintptr_t, uintptr_t, uintptr_t)
{
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	// the framebuffer's own pages (AnathemaFB on virtio-gpu): the family wires and maps them for the resource
	IOMemoryDescriptor *md = nullptr;
	const OSSymbol *sym = OSSymbol::withCStringNoCopy("AnathemaFBScanoutMemory");
	if (fb && sym) fb->callPlatformFunction(sym, false, &md, nullptr, nullptr, nullptr);
	OSSafeReleaseNULL(sym);
	void *mem = (md && gGA) ? fam_sysmem_withMemoryDescriptor(gGA, (void *)resource, md) : nullptr;
	IOLog("anathema-dp: initFramebufferResource(%lu, %p): framebuffer memory %llu bytes -> memory %p\n", index,
	      (void *)resource, md ? (unsigned long long)md->getLength() : 0, mem);
	OSSafeReleaseNULL(md);         // the memory object keeps its own reference
	return (uintptr_t)mem;
}
// the family has already released the memory object (spec 09): nothing of ours to drop
static uintptr_t dp_destroyFramebufferResource(void *self, uintptr_t index, uintptr_t resource, uintptr_t, uintptr_t, uintptr_t)
{
	IOLog("anathema-dp: destroyFramebufferResource(%lu, %p)\n", index, (void *)resource);
	// the pipe's framebuffer goes (mode change, WindowServer leaving): a blob it flipped to is not shown any more
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	if (!gReleaseSym) gReleaseSym = OSSymbol::withCStringNoCopy("AnathemaFBPipeRelease");
	if (fb && gReleaseSym) fb->callPlatformFunction(gReleaseSym, false, nullptr, nullptr, nullptr, nullptr);
	return 0;
}

// with anametal: a second after the pipe exists, the framebuffer announces its current mode (see AnathemaFB's
// "AnathemaFBAnnounceMode"), so the accelerator is enabled and the pipe active without waiting for a mode set
static thread_call_t gAnnounce;
static void dp_announce(thread_call_param_t fb, thread_call_param_t)
{
	static int tries;
	const OSSymbol *s = OSSymbol::withCStringNoCopy("AnathemaFBAnnounceMode");
	IOReturn r = s ? ((IOFramebuffer *)fb)->callPlatformFunction(s, false, nullptr, nullptr, nullptr, nullptr) : kIOReturnNoMemory;
	OSSafeReleaseNULL(s);
	tries++;
	// A native panel can open between polls while WindowServer chooses its compositor.
	// Bound the wait after open to one short poll during startup. Keep the original
	// schedule on virtio and back off after the native startup window.
	const bool fast = gRealScreen && tries <= 200;
	if (r == kIOReturnNotReady && tries < (gRealScreen ? 220 : 30) && gAnnounce) {
		uint64_t deadline;
		clock_interval_to_deadline(fast ? 100 : 2000, kMillisecondScale, &deadline);
		thread_call_enter_delayed(gAnnounce, deadline);
		if (tries == 1) IOLog("anathema-dp: mode announce: framebuffer not open yet, trying again\n");
		return;
	}
	IOLog("anathema-dp: mode announce (try %d) -> 0x%x\n", tries, r);
}

typedef uintptr_t (*dp_init_fn)(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static uintptr_t dp_init(void *self, uintptr_t accel, uintptr_t dm, uintptr_t fb, uintptr_t index, uintptr_t)
{
	uintptr_t r = ((dp_init_fn)dpVT.family[2 + 266])(self, accel, dm, fb, index);
	IOLog("anathema-dp: init(fb %p, index %lu) -> %lu\n", (void *)fb, index, r & 0xff);
	if ((r & 0xff) && gAnametal && fb) {
		if (!gAnnounce) gAnnounce = thread_call_allocate(dp_announce, (thread_call_param_t)fb);
		uint64_t deadline;
		clock_interval_to_deadline(1, kSecondScale, &deadline);
		if (gAnnounce) thread_call_enter_delayed(gAnnounce, deadline);
	}
	if (r & 0xff)
		fb_install60Hz((IOFramebuffer *)fb);
	PE_parse_boot_argn("anapipelog", &gPipeLog, sizeof gPipeLog);
	uint32_t anvbl = 1;
	PE_parse_boot_argn("anvbl", &anvbl, sizeof(anvbl));      // anvbl=0: no software vbl timer (SMP bisect)
	if (r && !gVBLPipe && anvbl) {
		gVBLLoop = IOWorkLoop::workLoop();
		gVBLTimer = gVBLLoop ? IOTimerEventSource::timerEventSource((OSObject *)self, dp_vblTick) : nullptr;
		gTxPoll = gVBLLoop ? IOTimerEventSource::timerEventSource((OSObject *)self, dp_txPoll) : nullptr;
		if (gTxPoll && gVBLLoop->addEventSource(gTxPoll) != kIOReturnSuccess) OSSafeReleaseNULL(gTxPoll);
		if (gVBLTimer && gVBLLoop->addEventSource(gVBLTimer) == kIOReturnSuccess) {
			gVBLPipe = self;
			gVBLPeriodNS = vblPeriodNS((IOFramebuffer *)fb);
			IOLog("anathema-dp: software vbl started, %llu ns a frame\n", gVBLPeriodNS);
			uint64_t period;
			nanoseconds_to_absolutetime(gVBLPeriodNS, &period);
			gVBLNext = mach_absolute_time() + period;
			gVBLTimer->wakeAtTime(gVBLNext);
		} else
			IOLog("anathema-dp: no vbl timer\n");
	}
	return r;
}
typedef void (*dp_void_fn)(void *);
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

void AnaDisplayPipe::installVT()
{
	static const int slots[] = {277, 278, 276, 279, 283, 266, 271, 272, 273, 274, 267, 268};
	static void *const fns[] = {(void *)dp_performTransaction, (void *)dp_isTransactionComplete,
		(void *)dp_validateTransaction, (void *)dp_submitTransaction, (void *)dp_beginTransaction, (void *)dp_init,
		(void *)dp_enableVBL, (void *)dp_disableVBL, (void *)dp_enableTxInt, (void *)dp_disableTxInt,
		(void *)dp_initFramebufferResource, (void *)dp_destroyFramebufferResource};
	// the framebuffer resource hooks (spec 09) only where pipes are on (virtio-gpu, anametal, anaiop)
	anaInstallVT(this, dpVT, slots, fns, pipesOffered() ? 12 : 10);
	IOLog("anathema-dp: AnaDisplayPipe %p\n", this);
}
ANA_DEFINE_CLASS(AnaDisplayPipe, IOAccelDisplayPipe)
