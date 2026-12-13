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

static uintptr_t ga_start(void *self, uintptr_t provider, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	IOLog("anathema-ga: start on %s\n", ((IOService *)provider)->getName());
	bool ok = ((start_fn)gaVT.family[2 + 184])(self, (IOService *)provider);
	IOLog("anathema-ga: IOGraphicsAccelerator2::start -> %d, IOAccelIndex %s\n", ok,
	      ((IOService *)self)->getProperty("IOAccelIndex") ? "set" : "missing");
	if (ok) {
		// GPUWrangler pairs a GPU with its accelerator through IOAccelIndex on a registered IOAccelerator
		if (!((IOService *)self)->getProperty("IOAccelIndex"))
			((IOService *)self)->setProperty("IOAccelIndex", (unsigned long long)0, 32);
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

static uintptr_t ga_newTask(void *self, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	OSObject *t = OSMetaClass::allocClassWithName("IOAccelTask");
	bool ok = t && fam_IOAccelTask_init(t, self, 0, nullptr);
	IOLog("anathema-ga: new GPU task %p init %d\n", t, ok);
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
	IOLog("anathema-ga: createDisplayPipe(%s, %lu) -> %p\n", fb ? ((IOService *)fb)->getName() : "null", index, pipe);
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
	c[0x47] = 1;
	*(uint64_t *)(c + 0x48) = 0xf;
	return 0;
}
ANA_STUB(ga_configureDevice, "configureDevice", 1)
ANA_STUB(ga_teardownDevice, "teardownDevice", 0)
ANA_STUB(ga_newGLContext, "newGLContext", 0)
ANA_STUB(ga_newCLContext, "newCLContext", 0)
ANA_STUB(ga_new2DContext, "new2DContext", 0)
ANA_STUB(ga_newVideoContext, "newVideoContext", 0)
ANA_STUB(ga_newVidMemory, "newVidMemory", 0)

void AnathemaGA::installVT()
{
	static const int slots[] = {239, 289, 329, 184, 271, 273, 307, 310, 312, 313, 314, 320, 324, 325, 326, 327, 328, 332, 333, 334, 337};
	static void *const fns[] = {(void *)ga_newUserClient, (void *)ga_createDisplayPipe, (void *)ga_newDisplayPipe, (void *)ga_start, (void *)ga_getStampMemory, (void *)ga_new<AnaEventMachine>,
		(void *)ga_newTask, (void *)ga_populateAccelConfig, (void *)ga_configureDevice, (void *)ga_teardownDevice,
		(void *)ga_newTask, (void *)ga_new<AnaDisplayMachine>, (void *)ga_newGLContext, (void *)ga_newCLContext,
		(void *)ga_new<AnaSurface>, (void *)ga_new2DContext, (void *)ga_newVideoContext, (void *)ga_new<AnaSysMemory>,
		(void *)ga_newVidMemory, (void *)ga_new<AnaResource>, (void *)ga_new<AnaMemoryMap>};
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
ANA_STUB(mm_commit, "mm.commitIntoGPUPageTable", 0)
ANA_STUB(mm_release, "mm.releaseFromGPUPageTable", 0)
ANA_STUB(mm_update, "mm.updateGPUPageTable", 0)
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
	// copy of what is already on screen, in ordinary cached memory, so a present only writes the chunks that changed
	IOBufferMemoryDescriptor *shadowMD;
	uint8_t *shadow;
	bool shadowValid;
};
static AnaScanout gScanout;

static bool dp_mapVRAM(IOFramebuffer *fb)
{
	IODisplayModeID mode = 0;
	IOIndex depth = 0;
	IOPixelInformation info;
	bzero(&info, sizeof info);
	if (fb->getCurrentDisplayMode(&mode, &depth) != kIOReturnSuccess ||
	    fb->getPixelInformation(mode, depth, kIOFBSystemAperture, &info) != kIOReturnSuccess)
		return false;
	if (info.activeWidth != gScanout.width || info.activeHeight != gScanout.height || info.bytesPerRow != gScanout.rowBytes) {
		if (gScanout.vram) {
			gScanout.vram->release();
			gScanout.vram = nullptr;
			gScanout.shadowValid = false;
		}
	}
	if (!gScanout.vram) {
		IODeviceMemory *aperture = fb->getApertureRange(kIOFBSystemAperture);
		if (!aperture)
			return false;
		gScanout.vram = aperture->map(kIOMapWriteCombineCache);
		aperture->release();
		if (!gScanout.vram)
			return false;
		gScanout.base = (uint8_t *)gScanout.vram->getVirtualAddress();
		gScanout.width = info.activeWidth;
		gScanout.height = info.activeHeight;
		gScanout.rowBytes = info.bytesPerRow;
		gScanout.depthBytes = info.bitsPerPixel / 8;
		IOLog("anathema-dp: scanout %ux%u, %u bytes/row, %u bpp, vram %p (%llu bytes)\n", gScanout.width,
		      gScanout.height, gScanout.rowBytes, (unsigned)info.bitsPerPixel, gScanout.base,
		      (unsigned long long)gScanout.vram->getLength());
	}
	return gScanout.base != nullptr;
}

static uintptr_t dp_performTransaction(void *self, uintptr_t tx, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
	static int calls;
	bool log = calls++ < 6;
	IOFramebuffer *fb = fam_pipe_getFramebuffer(self);
	void *sfc = fam_tx_getPlaneIOSurface((void *)tx, 0, 0);
	if (!fb || !sfc) {
		if (log)
			IOLog("anathema-dp: transaction %d: fb %p surface %p, nothing to show\n", calls, fb, sfc);
		return kIOReturnSuccess;
	}
	if (!dp_mapVRAM(fb)) {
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
	IOMemoryMap *map = md->map();
	if (!map)
		return kIOReturnSuccess;
	const uint8_t *src = (const uint8_t *)map->getVirtualAddress() + off;
	uint64_t srcLen = map->getLength();
	uint32_t rows = h < gScanout.height ? h : gScanout.height;
	uint32_t cols = (w < gScanout.width ? w : gScanout.width) * gScanout.depthBytes;
	if (cols > bpr)
		cols = bpr;
	// the shadow is the size of the scanout: allocate it once per mode
	size_t shadowBytes = (size_t)gScanout.rowBytes * gScanout.height;
	if (!gScanout.shadowMD || gScanout.shadowMD->getLength() != shadowBytes) {
		if (gScanout.shadowMD) {
			gScanout.shadowMD->release();
			gScanout.shadowMD = nullptr;
		}
		gScanout.shadow = nullptr;
		gScanout.shadowValid = false;
		gScanout.shadowMD = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionNone, shadowBytes, PAGE_SIZE);
		if (gScanout.shadowMD)
			gScanout.shadow = (uint8_t *)gScanout.shadowMD->getBytesNoCopy();
	}
	uint8_t *sh = gScanout.shadow;
	bool useShadow = sh && gScanout.shadowValid;
	const uint32_t chunk = 256;
	uint64_t t0 = 0, t1 = 0, wrote = 0;
	clock_get_uptime(&t0);
	for (uint32_t y = 0; y < rows; y++) {
		if (off + (uint64_t)y * bpr + cols > srcLen)
			break;
		const uint8_t *s = src + (size_t)y * bpr;
		uint8_t *d = gScanout.base + (size_t)y * gScanout.rowBytes;
		uint8_t *r = sh ? sh + (size_t)y * gScanout.rowBytes : nullptr;
		if (!r) {
			memcpy(d, s, cols);
			wrote += cols;
			continue;
		}
		for (uint32_t x = 0; x < cols; x += chunk) {
			uint32_t n = cols - x < chunk ? cols - x : chunk;
			if (useShadow && memcmp(r + x, s + x, n) == 0)
				continue;
			memcpy(d + x, s + x, n);
			memcpy(r + x, s + x, n);
			wrote += n;
		}
	}
	if (sh)
		gScanout.shadowValid = true;
	clock_get_uptime(&t1);
	static uint64_t totalTicks, totalWrote, frames;
	totalTicks += t1 - t0;
	totalWrote += wrote;
	if (++frames % 300 == 0) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(totalTicks / 300, &ns);
		IOLog("anathema-dp: scanout: %llu frames, avg %llu us per present, avg %llu KB written\n", frames, ns / 1000,
		      totalWrote / 300 / 1024);
		totalTicks = totalWrote = 0;
	}
	map->release();
	return kIOReturnSuccess;
}
static uintptr_t dp_isTransactionComplete(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 1; }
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
static void *gVBLPipe;
static uint64_t gVBLTicks;
#define DP_FIELD(p, off, type) (*(volatile type *)((uint8_t *)(p) + (off)))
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
	t->setTimeoutUS(16667);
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
typedef uintptr_t (*dp_init_fn)(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static uintptr_t dp_init(void *self, uintptr_t accel, uintptr_t dm, uintptr_t fb, uintptr_t index, uintptr_t)
{
	uintptr_t r = ((dp_init_fn)dpVT.family[2 + 266])(self, accel, dm, fb, index);
	IOLog("anathema-dp: init(fb %p, index %lu) -> %lu\n", (void *)fb, index, r & 0xff);
	if (r & 0xff)
		fb_install60Hz((IOFramebuffer *)fb);
	uint32_t anvbl = 1;
	PE_parse_boot_argn("anvbl", &anvbl, sizeof(anvbl));      // anvbl=0: no software vbl timer (SMP bisect)
	if (r && !gVBLPipe && anvbl) {
		gVBLLoop = IOWorkLoop::workLoop();
		gVBLTimer = gVBLLoop ? IOTimerEventSource::timerEventSource((OSObject *)self, dp_vblTick) : nullptr;
		if (gVBLTimer && gVBLLoop->addEventSource(gVBLTimer) == kIOReturnSuccess) {
			gVBLPipe = self;
			gVBLTimer->setTimeoutUS(16667);
			IOLog("anathema-dp: software vbl at 60 Hz\n");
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
	static const int slots[] = {277, 278, 276, 279, 283, 266, 271, 272, 273, 274};
	static void *const fns[] = {(void *)dp_performTransaction, (void *)dp_isTransactionComplete,
		(void *)dp_validateTransaction, (void *)dp_submitTransaction, (void *)dp_beginTransaction, (void *)dp_init,
		(void *)dp_enableVBL, (void *)dp_disableVBL, (void *)dp_enableTxInt, (void *)dp_disableTxInt};
	anaInstallVT(this, dpVT, slots, fns, 10);
	IOLog("anathema-dp: AnaDisplayPipe %p\n", this);
}
ANA_DEFINE_CLASS(AnaDisplayPipe, IOAccelDisplayPipe)
