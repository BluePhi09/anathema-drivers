// AnathemaFB: Anathema's own IOFramebuffer for real PCs, replacing IONDRVFramebuffer's firmware framebuffer.
// QEMU's virtio-gpu: taken by default, anfb=0 turns it off. Any other display only with boot-arg `anfb` bit 0: then
// this driver outbids IONDRV on the display's PCI device (probe_policy.h).
//   anfb=1  take over (Intel: firmware mode + EDID + hardware cursor)
//   anfb=3  also offer scaled resolutions
//   +4      no hardware cursor
//   +32     Haswell with an external HDMI, DVI or DP monitor: set the monitor's own modes (idisp) instead of keeping the
//           firmware's: anfb=33. Vblank and hot plug interrupts, the monitor sleeps with the display.
//   +64     Gen9 (Skylake .. Comet Lake) with one external monitor: the output goes off while the display sleeps, so the monitor
//           sleeps too. NOT TESTED on a real chip. The machine still never sleeps
//   +128    with +64, Gen9: the firmware's picture gives way to the monitor's own modes and a second monitor (anfb=209); if nothing
//           comes of them, the firmware's picture comes back and all is as with +64 alone. NOT TESTED on a real chip
//   +16     let the machine sleep although the display may not come back after it (for tests over the network). The HD 4600 of
//           desktop processors (8086:0412) sleeps without it once its modes are this driver's own: the wake-up sets them anew
// virtio-gpu: its 3D user client (Vulkan through Venus) comes up where the device offers VIRGL; anvgpu3d=0 turns it off.
// Any probe failure (unknown chip, no running pipe, tiled plane) leaves the device to IONDRV.
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/ndrvsupport/IOMacOSVideo.h>
#include <IOKit/IOPlatformExpert.h>
typedef uint64_t IOPMDriverAssertionID;         // RootDomain.h in this SDK uses these without declaring them
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <pexpert/pexpert.h>
#include "sleep_order.h"
#include "virtio_gpu.h"
#include "svga3d.h"
#include "refresh_pace.h"
#include "colour_screen.h"
#include "vmrpc_core.h"
#include "probe_policy.h"
#include "../AnathemaPlatform/laptop_glue.h"      // edid_external
#include "irq_client.h"
#include "panel_light.h"
#include "idisp.h"
#include <IOKit/IOFilterInterruptEventSource.h>
#include "AnaScanout.h"   // a copy of AnathemaAccel/AnaScanout.h: the stick builds this folder alone
#include "../shared/screen_rights.h"
#include "../shared/intel_desk.h"
#include "../shared/mirror_end.h"
#include "../shared/anx_off.h"
#include "../shared/radeon_desk.h"
#include "../shared/radeon_sleep.h"
#include <sys/proc.h>

// the display pipe hands its frame over as an AnaScanoutFrame; virtio-gpu reads it as a VPipeFrame
static_assert(offsetof(VPipeFrame, seq) == offsetof(AnaScanoutFrame, seq) && sizeof(VPipeFrame) <= sizeof(AnaScanoutFrame),
              "AnaScanoutFrame must start with VPipeFrame");

bool fbMapBar(FBHW *h, uint32_t barReg, IOMemoryMap **map, volatile uint8_t **va, IOPhysicalAddress *pa, uint64_t *len)
{
	IOMemoryMap *m = h->pci->mapDeviceMemoryWithRegister((UInt8)barReg, kIOMapInhibitCache);
	if (!m) return false;
	*map = m;
	*va = (volatile uint8_t *)m->getVirtualAddress();
	*pa = m->getPhysicalAddress();
	*len = m->getLength();
	return true;
}

// blank the scanout before a mode change so the old picture does not show at the wrong pitch
void fbClearSurface(FBHW *h, uint64_t bytes)
{
	if (!h->apertureMap) {
		IODeviceMemory *d = IODeviceMemory::withRange(h->apertureBase + h->surfOffset, (IOPhysicalLength)h->surfMax);
		if (!d) return;
		h->apertureMap = d->map(kIOMapWriteCombineCache);
		d->release();
		if (!h->apertureMap) return;
	}
	if (bytes > h->surfMax) bytes = h->surfMax;
	bzero((void *)h->apertureMap->getVirtualAddress(), (size_t)bytes);
}

class AnathemaFB : public IOFramebuffer {
	OSDeclareDefaultStructors(AnathemaFB)
	FBHW hw;
	// virtio-gpu: WindowServer draws straight into the aperture (no display-pipe transaction runs), and the host
	// only sees guest memory that is transferred, so the frame goes to the host on this timer
	IOWorkLoop *refreshLoop;
	IOTimerEventSource *refreshTimer;
	AnathemaFBColourScreen *colours;       // colour tables, where the card shows the memory macOS draws into and nothing else does
	// VMware: the host tells the size of the VM's window (vmrpc_core.h). A loop of its own: offering a size waits for IOFramebuffer
	IOWorkLoop *toolsLoop;
	IOTimerEventSource *toolsTimer;
	VmScreenTools *tools;
	void startTools();
	void stopTools();
	static void toolsTick(OSObject *owner, IOTimerEventSource *t);
	bool offerSize(uint32_t w, uint32_t h);
	// WindowServer keeps the mode it remembers as long as the screen lists it: once a size came from outside, only that one is listed
	uint32_t onlyMode;             // its id, 0: the whole list
	uint32_t listedModes() const { return onlyMode ? 1 : hw.modeCount; }
	FBRefreshPace pace;
	uint64_t lookAt;                // when the next look is due
	static void refresh(OSObject *owner, IOTimerEventSource *t);
	void virtioPlugged();
	uint32_t *cursorTmp;           // virtio: the converted cursor image, up to kIOFBMaxCursorWidth square, and the
	uint32_t *cursorPlane;         // 64x64 the plane gets, Intel's too (IOFramebuffer calls in holding a spin lock: no allocation)
	bool virtioCursorImage(void *cursorImage, IOHardwareCursorInfo *info);
	struct CursorLog { uint32_t frame, w, h, hx, hy; bool ok; } curLog[8], curLogLast;
	// WindowServer's accelerated/unaccelerated state ('wsrv') is accepted where AnathemaGA offers the Metal layer on this
	// device: it decides (AnathemaAccel/metal_policy.h: by default with a 3D side, anametal=0 off) and marks the PCI
	// device "AnathemaMetal"; it starts after this driver, so the mark is read when needed, not at start
	// does the picture come back after a system sleep
	bool restoresPicture() { return hw.kind == kFBBochs || hw.kind == kFBVirtio || hw.kind == kFBSvga || (hw.flags & kANFBSleep) || hd4600Wakes() || hw.powerStays || hw.powerGoes; }
	// a Radeon that may sleep: AnathemaRadeon brings the 3D side to rest. One that keeps its power keeps its mode too
	bool radeonMaySleep() { return hw.kind == kFBAmd && hw.pci && radeonSleepsHere(hw.pci->configRead16(kIOPCIConfigVendorID), hw.pci->configRead16(kIOPCIConfigDeviceID)); }
	// the HD 4600: the picture after a sleep is this driver's own mode set, with the 3D driver running or not (anhsw=0, a failed
	// start). Not where the firmware's mode stays (VGA, eDP, no usable EDID), and not on the other Intel chips: none of them was tried
	bool hd4600Wakes() { return hw.kind == kFBIntelHSW && intelDeskDefault(hw.deviceID) && intelSetsModes(&hw); }
	bool metalOn() const { return (hw.kind == kFBVirtio || hw.kind == kFBIntelHSW || hw.kind == kFBAmd || hw.kind == kFBSvga) && hw.pci && hw.pci->getProperty("AnathemaMetal") == kOSBooleanTrue; }
	uint32_t wsaa;                 // the last state accepted (kIOWSAA_*, with kIOWSAA_Transactional)
	volatile uint32_t curLogN, curLogDone;
	// virtio-gpu outputs 1..n-1: framebuffers this one (output 0) makes and attaches to the same PCI device, so
	// they sit with it the way the framebuffers of one GPU do
	AnathemaFB *heads[16];
	MirrorEnd mirrorEnd;           // output 0's, for all
	void mirrorLook();
	MirrorEnd &mirror() { return first ? first->mirrorEnd : mirrorEnd; }
	static uint64_t nowNS() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
	uint32_t headCount;
	AnathemaFB *first;             // output 0, for the others: the chip's mappings, state and interrupt (retained); there null
	uint32_t outputs() { return hw.kind == kFBVirtio ? virtioScanouts(&hw) : hw.intel ? intelHeads(&hw) : 1; }
	bool hasVblank() { return irqSource || (first && first->irqSource); }
	void probeAsk();
	void plugEvent() { if (plugTimer && intelSetsModes(&hw)) { plugAsked = true; plugTimer->setTimeoutMS(500); } }
	void blanked() { vblanks++; vblankAt = mach_absolute_time(); irqClient[0].call(); }
	// Intel with real mode sets: the display engine's interrupt gives vblanks (to IOFramebuffer, as they come) and hot
	// plug (after half a second of quiet)
	typedef FBIrqClient<IOFBInterruptProc, OSObject> IrqClient;
	IrqClient irqClient[2];
	IOWorkLoop *irqLoop;           // its own: IOFramebuffer has none before the first open
	IOFilterInterruptEventSource *irqSource;
	IOTimerEventSource *plugTimer;
	AnathemaPanelPWM *light;       // Intel: a laptop panel's PWM, where ACPI has none
	IOTimerEventSource *darkTimer; // Gen9: the output is to be on and isn't, the next try
	static void stillDark(OSObject *owner, IOTimerEventSource *t);
	volatile uint32_t gtStorms;    // counted in the interrupt, said by the timer
	uint32_t gtStormsSaid;
	volatile bool plugAsked;       // by the interrupt; else a look of our own
	volatile bool probeAsked;      // by macOS
	IOWorkLoop *flipLoop;          // not irqLoop: there is none without an interrupt
	IOTimerEventSource *flipTimer;
	static void flipTick(OSObject *owner, IOTimerEventSource *t);
	uint32_t irqBack;
	uint32_t drySeen, drySaid;
	uint64_t vblanks, vblankAt;    // counted in the interrupt
	bool displayOn;                // the power state has been 2 (on) once: state 1 before that is the start, not sleep
	void startInterrupts();
	void stopInterrupts();
	static bool irqFilter(OSObject *owner, IOFilterInterruptEventSource *src);
	static void irqAction(OSObject *owner, IOInterruptEventSource *src, int count);
	static void plugSettled(OSObject *owner, IOTimerEventSource *t);
	bool poweredOff;               // power state 0: system sleep (display sleep is state 1 and leaves the output on)
	bool managed;                  // the family manages our power: from the first open (WindowServer) on
	IONotifier *sleepWake;
	static IOReturn systemPower(void *target, void *, UInt32 message, IOService *, void *, vm_size_t);
	void hardwareSleep();
	void hardwareWake(bool lit = true);                        // lit: not for a wake that leaves the display asleep
	bool initHead(AnathemaFB *primary, uint32_t index);
	void startHeads(IOService *provider);
	uint64_t updatesAt, updatesSeen;   // VMware: when "AnathemaFBUpdates" was published last, and how many frames it said
	void publishUpdates(uint64_t now);

	uint32_t modeStride(uint32_t idx) const
	{
		if (idx == hw.curMode) return hw.stride;
		uint32_t w = hw.modes[idx].srcW * 4;
		if (hw.kind == kFBVirtio) return virtioStride(hw.modes[idx].srcW);
		return hw.kind == kFBBochs || hw.kind == kFBSvga ? w : (w + 63) & ~63u;
	}
	bool validMode(IODisplayModeID id) const { return id >= 1 && (uint32_t)id <= hw.modeCount; }
	IODeviceMemory *vramRange(uint64_t bytes)
	{
		return IODeviceMemory::withRange(hw.apertureBase + hw.surfOffset, (IOPhysicalLength)round_page(bytes));
	}

public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;

	IOReturn enableController() override;
	IOService *accelerator();
	void showToAccelerator();
	// Only passes it on, but it has to lie in this kext: a change of power that takes longer than 45 s is a panic when the
	// function belongs to Apple's IOGraphicsFamily, and a line in the log when it belongs to anyone else (IOServicePM.cpp).
	IOReturn setPowerState(unsigned long state, IOService *who) override { return IOFramebuffer::setPowerState(state, who); }
	bool cardAnswers() { return hw.kind == kFBBochs ? bochsAnswers(&hw) : hw.kind == kFBSvga ? svgaAnswers(&hw) : true; }
	IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;
	IOReturn setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data) override;
	IODeviceMemory *getVRAMRange() override;
	const char *getPixelFormats() override { return IO32BitDirectPixels "\0"; }
	IOItemCount getDisplayModeCount() override { return listedModes(); }
	IOReturn getDisplayModes(IODisplayModeID *ids) override;
	IOReturn setProperties(OSObject *properties) override;
	IOReturn getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *info) override;
	UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
	IOReturn getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture aperture,
	                             IOPixelInformation *info) override;
	IOReturn getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth) override;
	IOReturn setDisplayMode(IODisplayModeID id, IOIndex depth) override;
	IOReturn setStartupDisplayMode(IODisplayModeID, IOIndex) override { return kIOReturnSuccess; }
	IOReturn getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth) override;
	IOReturn getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *info) override;
	IOItemCount getConnectionCount() override { return 1; }
	IOReturn getAttribute(IOSelect attribute, uintptr_t *value) override;
	IOReturn getAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t *value) override;
	void publishModeSize();
	IOReturn setAttribute(IOSelect attribute, uintptr_t value) override;
	IOReturn requestProbe(IOOptionBits options) override;
	IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client) override;
	void close() override;
	void deskWait();
	volatile uint64_t deskAt;      // when WindowServer opened this screen, 0: it doesn't have it (Intel)
	int deskPid;
	task_t deskTask;               // compared only
	IOReturn setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value) override;
	IOReturn getAppleSense(IOIndex index, UInt32 *senseType, UInt32 *primary, UInt32 *extended,
	                       UInt32 *displayType) override;
	bool builtIn();
	void monitorSeen(bool there);
	bool monitorIn;                // at the last look
	uint64_t goneAt;               // uptime in ms when the monitor was found pulled, 0: it's there, or macOS has been told
	uint64_t darkAt;               // when the screen went dark, 0: it's lit
	uint64_t swapAt;               // when macOS was told, late, of a pull whose monitor is back already, 0: nothing to tell
	uint64_t uptimeMS();
	uint32_t pullLeft();
	void monitorBack();
	uint32_t swapLeft();
	bool onlyScreen();
	bool sessionLocked();
	bool noMonitor();
	bool hasDDCConnect(IOIndex index) override { return hw.edidLen != 0; }
	IOReturn getDDCBlock(IOIndex index, UInt32 block, IOSelect type, IOOptionBits options, UInt8 *data,
	                     IOByteCount *length) override;
	IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref,
	                                  void **interruptRef) override;
	IOReturn unregisterInterrupt(void *interruptRef) override;
	IOReturn setInterruptState(void *interruptRef, UInt32 state) override;
	IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
	IOReturn setCursorImage(void *cursorImage) override;
	IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override;
	bool isConsoleDevice() override;

	// the display pipe's contract (AnaScanout.h); the "AnathemaFB*" platform functions run the same code
	static const AnaScanoutOps scanoutOps, intelOps, amdOps;
	static IOReturn opScanoutMemory(IOService *s, IOMemoryDescriptor **md);
	static IOReturn opShow(IOService *s, AnaScanoutFrame *f);
	static bool opDone(IOService *s, uint64_t seq);
	static void opRelease(IOService *s);
	static IOReturn opAnnounceMode(IOService *s);
	static void opCopyBegin(IOService *s);
	static IOReturn opFlush(IOService *s);
	static IOReturn opHostVisible(IOService *s, uint64_t *base, uint64_t *len);
};

OSDefineMetaClassAndStructors(AnathemaFB, IOFramebuffer)

IOService *AnathemaFB::probe(IOService *provider, SInt32 *score)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci) return nullptr;
	uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID), device = pci->configRead16(kIOPCIConfigDeviceID);
	uint32_t flags = 0;
	bool hasArg = PE_parse_boot_argn("anfb", &flags, sizeof(flags));
	FBProbeWay way = fbProbeWay(vendor, device, hasArg, flags);
	char radeon[8] = "";
	if (way == kFBWayDefault && radeonDeskDefault(vendor, device) && ((PE_parse_boot_argn("radeon", radeon, sizeof(radeon)) && !strcmp(radeon, "off")) || anxOff("radeon"))) {
		FB_LOG("%04x:%04x off with its 3D driver: left to IONDRV", vendor, device);
		return nullptr;
	}
	switch (way) {
	case kFBWayDefault: FB_LOG("%04x:%04x taken by default (no anfb boot-arg; anfb=0 turns it off)", vendor, device); break;
	case kFBWayArg: FB_LOG("%04x:%04x taken (anfb=%u)", vendor, device, flags); break;
	case kFBWayOff: FB_LOG("%04x:%04x off by anfb=%u: left to IONDRV", vendor, device, flags); break;
	case kFBWayOptIn: FB_LOG("%04x:%04x opt-in, no anfb bit 0: left to IONDRV", vendor, device); break;
	}
	if (!fbProbeTakes(way)) return nullptr;
	static_assert(kFBIntelDesk == (kANFBEnable | kANFBModes), "probe_policy.h");
	flags = fbFlagsOf(way, vendor, device, flags);
	if (!IOFramebuffer::probe(provider, score)) return nullptr;
	bzero(&hw, sizeof(hw));
	hw.pci = pci;
	hw.flags = flags;
	hw.deviceID = device;
	pci->setMemoryEnable(true);
	bool ok = false;
	if (vendor == 0x1234 && hw.deviceID == 0x1111) {
		hw.kind = kFBBochs;
		ok = bochsProbe(&hw);
	} else if (vendor == 0x8086 && (hw.kind = intelKind(hw.deviceID)) != kFBNone) {
		ok = intelProbe(&hw);
	} else if (fbIsVirtioGPU(vendor, hw.deviceID)) {
		hw.kind = kFBVirtio;
		ok = virtioProbe(&hw);
	} else if (fbIsSvga(vendor, hw.deviceID)) {
		hw.kind = kFBSvga;
		ok = svgaProbe(&hw);
	} else if (radeonPanelChip(vendor, hw.deviceID)) {
		hw.kind = kFBAmd;
		ok = amdProbe(&hw);
	}
	if (!ok) {
		if (hw.kind == kFBVirtio) { virtioStop(&hw); virtioFree(&hw); }
		svgaFree(&hw);
		intelFree(&hw);
		amdFree(&hw);
		FB_LOG("%04x:%04x left to IONDRV", vendor, hw.deviceID);
		return nullptr;
	}
	return this;
}

bool AnathemaFB::initHead(AnathemaFB *primary, uint32_t index)
{
	bzero(&hw, sizeof(hw));
	headCount = 0;
	if (primary->hw.kind == kFBVirtio ? !virtioAttachHead(&hw, &primary->hw, index) : !intelAttachHead(&hw, &primary->hw, index)) return false;
	primary->retain();
	first = primary;
	return true;
}

void AnathemaFB::startHeads(IOService *provider)
{
	uint32_t n = outputs();
	for (uint32_t i = 1; i < n && headCount < 15; i++) {
		AnathemaFB *fb = OSTypeAlloc(AnathemaFB);
		if (!fb) break;
		if (!fb->init() || !fb->initHead(this, i)) { fb->release(); continue; }
		fb->setProperty("AnathemaFBHead", i, 32);
		if (fb->attach(provider)) {
			if (fb->start(provider)) {                           // the reference from OSTypeAlloc is kept
				heads[headCount] = fb;
				OSSynchronizeIO();                               // Intel: the interrupt, already on, looks at them
				headCount++;
			}
			else { fb->detach(provider); fb->release(); }
		} else {
			fb->release();
		}
	}
	FB_LOG("%u of %u outputs have a framebuffer", headCount + 1, n);
}

bool AnathemaFB::start(IOService *provider)
{
	// setCursorImage is called holding a spin lock: its memory must be there before
	if (hw.intel && !cursorPlane && !(cursorPlane = IONew(uint32_t, FB_CURSOR_DIM * FB_CURSOR_DIM))) hw.flags |= kANFBNoCursor;
	bool ok = hw.kind == kFBBochs ? bochsStart(&hw) : hw.kind == kFBVirtio ? virtioStart(&hw) :
	          hw.kind == kFBSvga ? svgaStart(&hw) : hw.kind == kFBAmd ? amdStart(&hw) : intelStart(&hw);
	if (ok && hw.kind == kFBVirtio && hw.hwCursor) {
		cursorTmp = IONew(uint32_t, kIOFBMaxCursorWidth * kIOFBMaxCursorWidth);
		cursorPlane = IONew(uint32_t, FB_CURSOR_DIM * FB_CURSOR_DIM);
		if (!cursorTmp || !cursorPlane) hw.hwCursor = false;
	}
	if (!ok) return false;
	// Intel with Metal shows frames that never pass through the memory macOS draws into with the processor
	if ((hw.kind == kFBBochs || (hw.intel && !metalOn())) && (colours = AnathemaFBColourScreen::make(this, "AnathemaFB"))) {
		if (hw.intel) colours->hardware([](void *me, const AnaRamp *t, bool all) { return intelColour(&((AnathemaFB *)me)->hw, t, all); }, this);
		setProperty(kIOFBGammaWidthKey, 16, 32);
		setProperty(kIOFBGammaCountKey, 256, 32);
	}
	if (outputs() > 1) {
		// the framebuffers of one GPU: IOGraphics groups them by this pair (as Apple's multi-head drivers set it)
		setProperty("IOFBDependentID", hw.pci->getRegistryEntryID(), 64);
		setProperty("IOFBDependentIndex", hw.head, 32);
		// WindowServer takes a display's unit number (CGDisplayUnitNumber) from this one. Without it every monitor is unit 0, and WindowServer finds no saved
		// arrangement for them: the second monitor went back to the right of the first at each plug and each restart.
		setProperty("IOAccelIndex", hw.head, 32);
		// and a place of its own in the registry (AnathemaFB@0, AnathemaFB@1): macOS writes this path into its saved arrangement
		// (IODisplayLocation), where both monitors had the same one.
		char place[12];
		snprintf(place, sizeof place, "%x", (unsigned)hw.head);
		setLocation(place);
	}
	if (hw.intel) light = panelLightStart(this, &hw, intelPanelIO(&hw));       // before the family asks for "backlight"
	hw.powerGoes = radeonMaySleep() && radeonSleepsOff();
	hw.powerStays = radeonMaySleep() && !hw.powerGoes;
	if (!IOFramebuffer::start(provider)) {
		FB_LOG("IOFramebuffer::start failed");
		panelLightStop(light);
		// the chip must let go of our memory before it is freed (nobody calls stop() after this)
		if (hw.intel) intelStop(&hw);
		if (hw.kind == kFBSvga) svgaStop(&hw);
		if (hw.kind == kFBBochs) bochsStop(&hw);
		if (hw.kind == kFBAmd) amdStop(&hw);
		return false;
	}
	if (hw.kind == kFBVirtio || hw.kind == kFBSvga || hw.kind == kFBBochs || hw.kind == kFBAmd) {
		refreshLoop = IOWorkLoop::workLoop();
		refreshTimer = IOTimerEventSource::timerEventSource(this, refresh);
		if (refreshLoop && refreshTimer && refreshLoop->addEventSource(refreshTimer) == kIOReturnSuccess)
			refreshTimer->setTimeoutUS(FBRefreshPace::kStillUS);
		else
			FB_LOG("no refresh timer: updates are not sent to a host, a stuck screen is not seen");
	}
	setProperty("AnathemaFBModes", hw.modeCount, 32);
	if (hw.kind == kFBVirtio && hw.head == 0) startHeads(provider);
	if (hw.intel && intelInterrupts(&hw)) startInterrupts();                     // before the other output's framebuffer: it lives on the same interrupt
	if (hw.intel && hw.head == 0 && outputs() > 1) startHeads(provider);
	setProperty(kAnaScanoutVersionKey, (unsigned long long)kAnaScanoutVersion, 32);    // AnathemaAccel waits for it, then counts the outputs
	// virtio-gpu with 3D: the service Vulkan (Mesa's Venus) opens, under output 0
	if (hw.kind == kFBVirtio && hw.head == 0) vg3dPublish(this, (VGPU *)hw.virt);
	if (hw.kind == kFBVirtio && hw.head == 0) vgMarksPublish(this, (VGPU *)hw.virt);
	if (hw.kind == kFBSvga) { s3dPublish(this, &hw); svgaMarksPublish(this, &hw); }             // VMware's 3D, with ansvga3d=1 only
	if (hw.intel && intelSwitches(&hw) && getWorkLoop() && (darkTimer = IOTimerEventSource::timerEventSource(this, stillDark)) &&
	    getWorkLoop()->addEventSource(darkTimer) != kIOReturnSuccess) OSSafeReleaseNULL(darkTimer);
	if ((hw.kind == kFBIntelHSW || hasVblank()) && (flipLoop = IOWorkLoop::workLoop())) {
		flipTimer = IOTimerEventSource::timerEventSource(this, flipTick);
		if (flipTimer && flipLoop->addEventSource(flipTimer) == kIOReturnSuccess) flipTimer->setTimeoutMS(1000);
	}
	if (hw.kind == kFBSvga) startTools();
	sleepWake = registerPrioritySleepWakeInterest(systemPower, this);
	// read by the start-up job that greys Sleep out where the display refuses it (anathema-sleep-switch)
	setProperty("AnathemaSystemSleep", restoresPicture() ? kOSBooleanTrue : kOSBooleanFalse);
	FB_LOG("started: %u modes, current %ux%u", hw.modeCount, hw.modes[hw.curMode].srcW, hw.modes[hw.curMode].srcH);
	publishModeSize();
	return true;
}

void AnathemaFB::refresh(OSObject *owner, IOTimerEventSource *t)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	while (fb->curLogDone != fb->curLogN) {
		const CursorLog &l = fb->curLog[fb->curLogDone % 8];
		FB_LOG("virtio: output %u: cursor image %u: %ux%u, hot spot %u,%u: %s", fb->hw.head, l.frame, l.w, l.h, l.hx,
		       l.hy, l.ok ? "cursor plane" : "refused (plane hidden)");
		fb->curLogDone++;
	}
	if (fb->hw.kind == kFBBochs) {
		bochsLook(&fb->hw);
		t->setTimeoutMS(kBochsLookMs);
		return;
	}
	if (fb->hw.kind == kFBAmd) {
		t->setTimeoutMS(amdLook(&fb->hw));
		return;
	}
	const uint64_t t0 = fb->lookAt ? fb->lookAt : mach_absolute_time();   // when it was due, so the timer's lateness does not add up
	bool sent = false;
	if (fb->hw.kind == kFBSvga) {
		svgaRefresh(&fb->hw, &sent);
		fb->publishUpdates(t0);
	}
	else {
		virtioRefresh(&fb->hw, &sent);
		virtioCollect(&fb->hw);
		if (virtioPlugLook(&fb->hw)) fb->virtioPlugged();
		if (!fb->poweredOff) fb->mirrorLook();
		const uint32_t m = fb->hw.curMode;
		if (m < FB_MAX_MODES) fb->pace.rate(fb->hw.modes[m].refreshMilliHz());
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	const uint32_t us = fb->pace.sleepUS(sent, ns / 1000);
	uint64_t in = 0;
	nanoseconds_to_absolutetime(us * 1000ull, &in);
	fb->lookAt = mach_absolute_time() + in;
	t->wakeAtTime(fb->lookAt);
}

// virtio: the host says that its displays changed; this output looks what that means for it
void AnathemaFB::virtioPlugged()
{
	int r = kVPlugLater;
	auto look = [](OSObject *o, void *res, void *, void *, void *) -> IOReturn {
		*(int *)res = virtioReplug(&((AnathemaFB *)o)->hw);
		return kIOReturnSuccess;
	};
	// under IOFramebuffer's lock (its work loop's gate): a mode set must not run at the same time. No work loop: nobody has it open yet
	if (IOWorkLoop *wl = getWorkLoop()) wl->runAction(look, this, &r);
	else look(this, &r, nullptr, nullptr, nullptr);
	if (r == kVPlugLater || r == kVPlugSame) return;
	setProperty("AnathemaFBModes", hw.modeCount, 32);
	setProperty("AnathemaFBMonitor", r == kVPlugIn);
	FB_LOG("virtio: output %u: %s, %u modes, %ux%u first", hw.head, r == kVPlugIn ? "a monitor" : "the monitor is gone", hw.modeCount,
	       hw.modes[0].srcW, hw.modes[0].srcH);
	irqClient[1].call();
}

void AnathemaFB::stop(IOService *provider)
{
	if (sleepWake) { sleepWake->remove(); sleepWake = nullptr; }
	if (colours) colours->stop();        // before the chip lets go of the memory it shows
	panelLightStop(light);
	stopInterrupts();
	if (darkTimer) {
		darkTimer->cancelTimeout();
		getWorkLoop()->removeEventSource(darkTimer);
		OSSafeReleaseNULL(darkTimer);
	}
	if (flipTimer) {
		flipTimer->cancelTimeout();
		if (flipLoop) flipLoop->removeEventSource(flipTimer);         // waits for a tick that runs
	}
	OSSafeReleaseNULL(flipTimer);
	OSSafeReleaseNULL(flipLoop);
	stopTools();
	// programs' connections first: they show frames on the outputs freed below
	if (hw.kind == kFBVirtio && hw.head == 0 && hw.virt) vg3dUnpublish((VGPU *)hw.virt);
	if (hw.kind == kFBVirtio && hw.head == 0) vgMarksUnpublish((VGPU *)hw.virt);
	for (uint32_t i = 0; i < headCount; i++) {
		heads[i]->stop(provider);
		heads[i]->detach(provider);
		heads[i]->release();
	}
	headCount = 0;
	if (refreshTimer) {
		refreshTimer->cancelTimeout();
		if (refreshLoop) refreshLoop->removeEventSource(refreshTimer);
	}
	if (hw.kind == kFBVirtio) virtioStop(&hw);
	else if (hw.kind == kFBSvga) svgaStop(&hw);
	else if (hw.kind == kFBBochs) bochsStop(&hw);
	else if (hw.kind == kFBAmd) amdStop(&hw);
	else intelStop(&hw);
	IOFramebuffer::stop(provider);
}

// about once a second and output, see shared/mirror_end.h
void AnathemaFB::mirrorLook()
{
	if (!mirror().due(hw.head, nowNS())) return;
	FB_LOG("output %u: mirroring has ended, macOS is asked to draw this display in full", hw.head);
	irqClient[1].call();
}

void AnathemaFB::flipTick(OSObject *owner, IOTimerEventSource *t)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	if (fb->gtStorms != fb->gtStormsSaid) {
		fb->gtStormsSaid = fb->gtStorms;
		if (fb->gtStormsSaid <= 8) FB_LOG("intel: the 3D interrupt didn't stop: off for a while (%u)", fb->gtStormsSaid);
	}
	if (const uint32_t dry = intelDry(&fb->hw); dry != fb->drySeen) {
		if (fb->drySaid++ < 8) FB_LOG("intel: FIFO UNDERRUN in %u frames (%u in all)", dry - fb->drySeen, dry);
		fb->drySeen = dry;
	}
	if (!fb->poweredOff) {
		intelFlipCheck(&fb->hw);
		if (fb->irqSource && intelIrqCheck(&fb->hw) && fb->irqBack++ < 8) {
			const uint32_t *w = intelIrqSaw(&fb->hw);
			FB_LOG("intel: interrupts had stopped: on again (%08x, pipe %08x %08x %08x, sockets %08x %08x)", w[0], w[1], w[2], w[3], w[4], w[5]);
		}
		fb->mirrorLook();
	}
	t->setTimeoutMS(1000);
}

// AnathemaPlatform looks for it (laptop_glue.h): with the lid closed only a monitor counts that was seen in its socket seconds ago
#define kReportsUnplug "AnathemaReportsUnplug"

// after every look at the socket: when it was, or nothing if the monitor is gone or nobody can tell
void AnathemaFB::monitorSeen(bool there)
{
	if (there) setProperty(kReportsUnplug, (unsigned long long)(uptimeMS() / 1000), 64);
	else removeProperty(kReportsUnplug);
}

uint64_t AnathemaFB::uptimeMS()
{
	clock_sec_t s;
	clock_nsec_t ns;
	clock_get_system_nanotime(&s, &ns);
	return s * 1000ull + ns / 1000000;
}

// Is there no other display macOS could turn to? With the lid shut the laptop's own doesn't count, macOS is about to drop it.
bool AnathemaFB::onlyScreen()
{
	IOPMrootDomain *root = getPMRootDomain();
	OSObject *shut = root ? root->copyProperty(kAppleClamshellStateKey) : nullptr;
	const bool lid = shut == kOSBooleanTrue;
	OSSafeReleaseNULL(shut);
	if (lid) return true;
	OSDictionary *matching = IOService::serviceMatching("IODisplayConnect");
	OSIterator *it = matching ? IOService::getMatchingServices(matching) : nullptr;
	OSSafeReleaseNULL(matching);
	bool other = false;
	while (IOService *e = it && !other ? OSDynamicCast(IOService, it->getNextObject()) : nullptr) other = e->getProvider() != this;
	OSSafeReleaseNULL(it);
	return !other;
}

// Is no desktop open on this computer's screen? Sessions as WindowServer tells the kernel; if it told nothing: not known, no
bool AnathemaFB::sessionLocked()
{
	IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
	OSObject *o = root ? root->copyProperty("IOConsoleUsers") : nullptr;
	OSArray *users = OSDynamicCast(OSArray, o);
	bool locked = users != nullptr;
	for (unsigned i = 0; users && i < users->getCount(); i++) {
		OSDictionary *u = OSDynamicCast(OSDictionary, users->getObject(i));
		if (!u || (u->getObject("kCGSSessionOnConsoleKey") == kOSBooleanTrue && u->getObject("kCGSessionLoginDoneKey") == kOSBooleanTrue
		           && u->getObject("CGSSessionScreenIsLocked") != kOSBooleanTrue)) locked = false;
	}
	OSSafeReleaseNULL(o);
	return locked;
}

// How long macOS still has to believe in a pulled monitor, ms (asked again then). When its last display goes, loginwindow no
// longer locks for a screen that turns dark, also not for a lid shut later: whoever put the monitor back had the open desktop.
// So the last one goes only when the screen has been dark for some seconds and the session is locked: right after a login on a
// busy PC the lock came more than three seconds after the dark
uint32_t AnathemaFB::pullLeft()
{
	const uint64_t kLockFirst = 4000, kLocked = 3000, now = uptimeMS();
	if (!goneAt) return 0;
	if (now - goneAt < kLockFirst) return (uint32_t)(kLockFirst - (now - goneAt));
	if (darkAt && now - darkAt >= kLocked && sessionLocked()) return 0;
	return onlyScreen() ? 1000 : 0;
}

// A monitor is in the socket again, or another one. If macOS believed in the old one all the time it hears of the pull first,
// but not between the dark and the lock: that lock would never come
void AnathemaFB::monitorBack()
{
	if (goneAt && uptimeMS() - goneAt >= 4000 && (!darkAt || sessionLocked())) swapAt = uptimeMS();
	goneAt = 0;
	irqClient[1].call();                                       // macOS asks getAttributeForConnection whether one is there
}

uint32_t AnathemaFB::swapLeft()
{
	const uint64_t kSwap = 1500, since = swapAt ? uptimeMS() - swapAt : kSwap;
	return since < kSwap ? (uint32_t)(kSwap - since) : 0;
}

// what macOS is told
bool AnathemaFB::noMonitor()
{
	if (hw.kind == kFBVirtio) return virtioNoMonitor(&hw);
	return swapAt || (hw.intel && intelNoMonitor(&hw) && !pullLeft());
}

void AnathemaFB::startInterrupts()
{
	// MSI if the device offers it: index 0 is the legacy line, shared with others
	int index = 0, type = 0;
	for (int i = 0; hw.pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessaged) { index = i; break; }
	irqLoop = IOWorkLoop::workLoop();
	if (!first) irqSource = IOFilterInterruptEventSource::filterInterruptEventSource(this, irqAction, irqFilter, hw.pci, index);
	plugTimer = IOTimerEventSource::timerEventSource(this, plugSettled);
	if (!irqLoop || !plugTimer || irqLoop->addEventSource(plugTimer) != kIOReturnSuccess) {
		FB_LOG("intel: no work loop: no vblank or hot plug events");
		OSSafeReleaseNULL(irqSource);
		OSSafeReleaseNULL(plugTimer);
		OSSafeReleaseNULL(irqLoop);
		return;
	}
	if (first) {                                               // the first output's interrupt tells of this one's too
		if (first->irqSource) intelIrqEnable(&hw, true);
		monitorSeen(intelMonitorThere(&hw));
		if (uint32_t ms = intelLookAgain(&hw)) plugTimer->setTimeoutMS(ms);
		return;
	}
	const IOReturn rc = irqSource ? irqLoop->addEventSource(irqSource) : kIOReturnNoMemory;
	if (rc != kIOReturnSuccess) {
		FB_LOG("intel: no interrupt (index %d, type %d, 0x%x): no vblank, a look at the sockets now and then", index, type, rc);
		OSSafeReleaseNULL(irqSource);
	} else {
		irqSource->enable();
		intelIrqEnable(&hw, true);
		// two frames, to say in the log whether they arrive
		IOSleep(100);
		FB_LOG("intel: interrupt %d (%s): %llu vblanks in 100 ms", index, type & kIOInterruptTypePCIMessaged ? "MSI" : "line", vblanks);
		setProperty("AnathemaFBVblankInterrupt", vblanks != 0);
	}
	monitorSeen(intelMonitorThere(&hw));
	if (uint32_t ms = intelLookAgain(&hw)) plugTimer->setTimeoutMS(ms);
}

void AnathemaFB::stopInterrupts()
{
	if (!plugTimer) return;
	monitorSeen(false);
	if (hasVblank()) intelIrqEnable(&hw, false);
	if (irqSource) irqSource->disable();
	plugTimer->cancelTimeout();
	if (irqSource) irqLoop->removeEventSource(irqSource);
	irqLoop->removeEventSource(plugTimer);
	OSSafeReleaseNULL(irqSource);
	OSSafeReleaseNULL(plugTimer);
	OSSafeReleaseNULL(irqLoop);
}

bool AnathemaFB::irqFilter(OSObject *owner, IOFilterInterruptEventSource *)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	uint32_t ev = intelIrq(&fb->hw);
	if (ev & kIDEvVblank) fb->blanked();
	for (uint32_t i = 0; i < fb->headCount; i++) if (ev & idEvVblank(fb->heads[i]->hw.head)) fb->heads[i]->blanked();
	if (ev & kIDEvGTStorm) fb->gtStorms++;
	return ev & (kIDEvHotplug | kIDEvStorm);
}

// on IOFramebuffer's work loop. Without an interrupt for it (Gen9) only asking tells that a DisplayPort monitor answers again
void AnathemaFB::stillDark(OSObject *owner, IOTimerEventSource *t)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	if (fb->poweredOff || !intelDark(&fb->hw)) return;
	if (intelPower(&fb->hw, true)) FB_LOG("intel: display on after all");
	else if (intelDark(&fb->hw)) t->setTimeoutMS(5000);
}

void AnathemaFB::irqAction(OSObject *owner, IOInterruptEventSource *, int)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	if (intelIrqOff(&fb->hw)) FB_LOG("intel: the display interrupt doesn't stop: off, no vblank or hot plug events any more");
	fb->plugEvent();
	for (uint32_t i = 0; i < fb->headCount; i++) fb->heads[i]->plugEvent();
}

// macOS wants the sockets looked at. An event that waits to settle does that anyway, and so does the wake
void AnathemaFB::probeAsk()
{
	if (!plugTimer || poweredOff || plugAsked || !intelSetsModes(&hw)) return;
	probeAsked = true;
	plugTimer->setTimeoutMS(10);
}

void AnathemaFB::plugSettled(OSObject *owner, IOTimerEventSource *)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	// under IOFramebuffer's lock (its work loop's gate): a mode set must not run at the same time
	int r = 0;
	fb->monitorIn = false;
	auto look = [](OSObject *o, void *res, void *, void *, void *) -> IOReturn {
		AnathemaFB *fb = (AnathemaFB *)o;
		if (fb->poweredOff) return kIOReturnSuccess;
		const bool probe = fb->probeAsked;
		fb->probeAsked = false;                            // before the look: one asked for from now on gets its own
		const bool event = fb->plugAsked || intelSocketsChanged(&fb->hw);
		*(int *)res = event || probe ? intelReplug(&fb->hw, !event) : 5;
		fb->monitorIn = intelMonitorThere(&fb->hw);
		return kIOReturnSuccess;
	};
	if (IOWorkLoop *wl = fb->getWorkLoop()) wl->runAction(look, fb, &r);
	else look(fb, &r, nullptr, nullptr, nullptr);
	fb->monitorSeen(fb->monitorIn);                            // before macOS hears of it
	if (!r) { fb->plugTimer->setTimeoutMS(500); return; }      // the chip is off: after the wake
	fb->plugAsked = false;
	if (r != 5 && fb->colours) fb->colours->again();           // another monitor: its pipe has forgotten the table
	if (r == 1) fb->goneAt = fb->uptimeMS();
	if (fb->swapAt && (r == 1 || !fb->swapLeft())) {           // pulled again meanwhile: macOS needs its display for the lock
		fb->swapAt = 0;
		fb->irqClient[1].call();
	}
	if (r == 3) {
		fb->setProperty("AnathemaFBModes", fb->hw.modeCount, 32);
		fb->monitorBack();
	}
	const uint32_t swap = fb->swapLeft(), left = swap ? swap : fb->pullLeft(), ms = intelLookAgain(&fb->hw);
	if (left || ms) fb->plugTimer->setTimeoutMS(left && (!ms || left < ms) ? left : ms);
	if (r > 3 && fb->goneAt && !left) {                        // dark and locked by now
		fb->goneAt = 0;
		fb->irqClient[1].call();
	}
	if (r > 3) return;                                         // still no monitor, or nothing to tell
	FB_LOG("intel: hot plug: %s", r == 1 ? "monitor unplugged (the output keeps running)" : r == 2 ? "the same monitor" : "a monitor");
}

IOReturn AnathemaFB::registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref,
                                              void **interruptRef)
{
	int i = type == kIOFBVBLInterruptType ? 0 : type == kIOFBConnectInterruptType ? 1 : -1;
	const bool have = i == 1 ? hw.kind == kFBSvga || hw.kind == kFBVirtio || (plugTimer && intelSetsModes(&hw)) : hasVblank();
	if (i < 0 || !have) return IOFramebuffer::registerForInterruptType(type, proc, target, ref, interruptRef);
	if (!irqClient[i].take(proc, target, ref)) return kIOReturnBusy;
	if (interruptRef) *interruptRef = &irqClient[i];
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::unregisterInterrupt(void *interruptRef)
{
	for (IrqClient &c : irqClient)
		if (interruptRef == &c) {
			if (!c.drop(IODelay)) FB_LOG("an interrupt client was let go while its call still ran");
			return kIOReturnSuccess;
		}
	return IOFramebuffer::unregisterInterrupt(interruptRef);
}

IOReturn AnathemaFB::setInterruptState(void *interruptRef, UInt32 state)
{
	for (IrqClient &c : irqClient)
		if (interruptRef == &c) { c.on = state != 0; return kIOReturnSuccess; }
	return IOFramebuffer::setInterruptState(interruptRef, state);
}

void AnathemaFB::free()
{
	amdFree(&hw);
	intelFree(&hw);
	OSSafeReleaseNULL(first);
	OSSafeReleaseNULL(refreshTimer);
	OSSafeReleaseNULL(refreshLoop);
	OSSafeReleaseNULL(colours);
	stopTools();
	if (cursorTmp) IODelete(cursorTmp, uint32_t, kIOFBMaxCursorWidth * kIOFBMaxCursorWidth);
	if (cursorPlane) IODelete(cursorPlane, uint32_t, FB_CURSOR_DIM * FB_CURSOR_DIM);
	OSSafeReleaseNULL(hw.apertureMap);
	OSSafeReleaseNULL(hw.mmioMap);
	if (hw.kind == kFBVirtio) virtioFree(&hw);
	svgaFree(&hw);
	IOFramebuffer::free();
}

// This GPU's accelerator, retained, found as IOFramebuffer::probeAccelerator finds it
IOService *AnathemaFB::accelerator()
{
	OSIterator *it = hw.pci ? IORegistryIterator::iterateOver(hw.pci, gIOServicePlane, kIORegistryIterateRecursively) : nullptr;
	if (!it) return nullptr;
	IOService *found = nullptr;
	while (IORegistryEntry *e = OSDynamicCast(IORegistryEntry, it->getNextObject()))
		if (e->metaCast("IOAccelerator") && (found = OSDynamicCast(IOService, e))) { found->retain(); break; }
	it->release();
	return found;
}

// IOGraphics shows an accelerator the GPU's framebuffers (requestProbe) once for each controller. On a real HD 4600 with 3 grouped outputs
// (IOFBDependentID) the accelerator was never shown any: no display pipe on any output, no flips, black shadows. Asked again from the first
// open, it got all three in every start so far (6). Why macOS's own attempt misses it there isn't known: an accelerator that comes late is not enough,
// in a VM with virtio's 3 outputs and an accelerator 4 s late the pipes came without this. A framebuffer alone gets its controller in the
// first open and is asked for there. This runs in open, where IOGraphics asks too and with the same locks held.
void AnathemaFB::showToAccelerator()
{
	if (hw.head || !getProperty("IOFBDependentID")) return;
	IOService *accel = accelerator();
	IOReturn rc = accel ? accel->requestProbe(kIOFBUserRequestProbe) : kIOReturnNotFound;
	FB_LOG("%u outputs shown to the accelerator -> 0x%x", outputs(), rc);
	OSSafeReleaseNULL(accel);
}

IOReturn AnathemaFB::enableController()
{
	showToAccelerator();
	// IOFramebuffer leaves power management to the subclass (IONDRVFramebuffer::initForPM does this): without a
	// registered power driver the framebuffer and the AppleDisplay under it stay at power state 0, so no display
	// comes online. It runs from enableController, as in IONDRVFramebuffer: the family's shared state does not exist before the first open. The three states are IONDRVSupport's table for a boot display: off, doze, usable and on.
	// Its flag kIOPMPreventSystemSleep (the kernel then names us under "System sleep preventers") is for a display that
	// does not come back after a sleep (restoresPicture): Intel's but for the HD 4600 with modes of our own, and AMD's.
	static IOPMPowerState canSleep[3] = {
		{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{kIOPMPowerStateVersion1, 0, 0, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMDeviceUsable, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
	};
	static IOPMPowerState keepsAwake[3] = {
		{kIOPMPowerStateVersion1, kIOPMPreventSystemSleep, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMPreventSystemSleep, 0, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMDeviceUsable | kIOPMPreventSystemSleep, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
	};
	registerPowerDriver(this, restoresPicture() ? canSleep : keepsAwake, 3);
	managed = true;
	temporaryPowerClampOn();
	changePowerStateTo(1);
	return kIOReturnSuccess;
}

// "AnathemaFBUpdates": how often the picture was looked at, and what was sent to the card; at most once a second
void AnathemaFB::publishUpdates(uint64_t now)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(now - updatesAt, &ns);
	if (updatesAt && ns < 1000000000ull) return;
	SvgaStats st;
	svgaStats(&hw, &st);
	updatesAt = now;
	if (st.frames == updatesSeen) return;
	updatesSeen = st.frames;
	OSDictionary *d = OSDictionary::withCapacity(5);
	if (!d) return;
	const struct { const char *key; uint64_t v; } list[] = {{"Looks", st.looks}, {"Frames", st.frames}, {"Rects", st.rects},
	                                                        {"Pixels", st.pixels}, {"Microseconds", st.us}};
	for (auto &e : list)
		if (OSNumber *n = OSNumber::withNumber(e.v, 64)) { d->setObject(e.key, n); n->release(); }
	setProperty("AnathemaFBUpdates", d);
	d->release();
}

// "AnathemaFBSize" = width << 16 | height (administrators only, VMware's card only): this size and no other; 0: the whole list again. The VM's window
// can have any size; whoever learns it from the host (VMware's guest tools) says it here, and WindowServer reads the modes again.
// "AnathemaFBOwnWatch" = true | false (the same people and card): the card watches its memory by itself, or we compare.
IOReturn AnathemaFB::setProperties(OSObject *properties)
{
	OSDictionary *d = OSDynamicCast(OSDictionary, properties);
	OSNumber *n = d ? OSDynamicCast(OSNumber, d->getObject("AnathemaFBSize")) : nullptr;
	OSBoolean *own = d ? OSDynamicCast(OSBoolean, d->getObject("AnathemaFBOwnWatch")) : nullptr;
	if (hw.kind != kFBSvga || (!n && !own)) return IOFramebuffer::setProperties(properties);
	if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess) return kIOReturnNotPrivileged;
	if (own) {
		const bool ok = svgaOwnWatch(&hw, own->isTrue());
		FB_LOG("svga: the card %s: %s", own->isTrue() ? "looks for changes itself" : "is told what changed", ok ? "done" : "it can't");
		if (!ok || !n) return ok ? kIOReturnSuccess : kIOReturnUnsupported;
	}
	const uint32_t size = n->unsigned32BitValue();
	return offerSize(size >> 16, size & 0xffff) ? kIOReturnSuccess : kIOReturnUnsupportedMode;
}

// a size nobody listed: the screen offers it as its own and says that it changed
bool AnathemaFB::offerSize(uint32_t w, uint32_t h)
{
	uint32_t size[2] = {w, h};
	bool ok = false;
	auto ask = [](OSObject *o, void *sz, void *res, void *, void *) -> IOReturn {
		const uint32_t *v = (const uint32_t *)sz;
		AnathemaFB *fb = (AnathemaFB *)o;
		const bool whole = !v[0] && !v[1];
		if (!whole && !svgaAskSize(&fb->hw, v[0], v[1])) return kIOReturnSuccess;
		fb->onlyMode = whole ? 0 : fb->hw.defMode + 1;
		*(bool *)res = true;
		return kIOReturnSuccess;
	};
	IOWorkLoop *wl = getWorkLoop();
	if (!wl) return false;
	wl->runAction(ask, this, size, &ok);
	FB_LOG("svga: size %ux%u asked for: %s", w, h, ok ? "offered" : "refused");
	if (!ok) return false;
	setProperty("AnathemaFBModes", hw.modeCount, 32);
	irqClient[1].call();
	return true;
}

void AnathemaFB::startTools()
{
	uint32_t on = 1;
	PE_parse_boot_argn("anvmtools", &on, sizeof on);
	if (!on || !VmChannel::present()) {
		FB_LOG("svga: %s: the screen keeps the size chosen in macOS", on ? "no VMware host behind the port" : "anvmtools=0");
		return;
	}
	tools = IONew(VmScreenTools, 1);
	if (!tools) return;
	*tools = VmScreenTools();
	toolsLoop = IOWorkLoop::workLoop();
	toolsTimer = IOTimerEventSource::timerEventSource(this, toolsTick);
	if (toolsLoop && toolsTimer && toolsLoop->addEventSource(toolsTimer) == kIOReturnSuccess) toolsTimer->setTimeoutMS(100);
	else stopTools();
}

void AnathemaFB::stopTools()
{
	if (toolsTimer) {
		toolsTimer->cancelTimeout();
		if (toolsLoop) toolsLoop->removeEventSource(toolsTimer);      // waits for a tick that runs
	}
	OSSafeReleaseNULL(toolsTimer);
	OSSafeReleaseNULL(toolsLoop);
	if (tools) {
		tools->in.stop();
		IODelete(tools, VmScreenTools, 1);
		tools = nullptr;
	}
}

void AnathemaFB::toolsTick(OSObject *owner, IOTimerEventSource *t)
{
	AnathemaFB *fb = (AnathemaFB *)owner;
	VmScreenTools &v = *fb->tools;
	if (fb->poweredOff) { t->setTimeoutMS(VmScreenTools::kErrorMs); return; }
	const bool greeted = v.greeted, told = v.told;
	const uint32_t ms = v.tick();
	if (!greeted && v.greeted) FB_LOG("svga: VMware's message channel is open");
	if (!told && v.told) {
		FB_LOG("svga: the host sends the size of its window");
		fb->setProperty("AnathemaFBFollowsWindow", true);
	}
	if (!ms) FB_LOG("svga: the host has no message channel: the screen keeps the size chosen in macOS");
	uint32_t w, h;
	if (v.size(&w, &h)) fb->offerSize(w < 640 ? 640 : w, h < 480 ? 480 : h);
	if (ms) t->setTimeoutMS(ms);
}

// "AnathemaFBModeSize" = {Width, Height}: the current mode's size in pixels (IOFBCurrentPixelCount counts the
// blanking too), so a Metal layer can tell a surface the size of the screen (one the display pipe may scan out)
void AnathemaFB::publishModeSize()
{
	const FBMode &m = hw.modes[hw.curMode];
	OSDictionary *d = OSDictionary::withCapacity(2);
	OSNumber *w = OSNumber::withNumber(m.srcW, 32), *h = OSNumber::withNumber(m.srcH, 32);
	if (d && w && h) {
		d->setObject("Width", w);
		d->setObject("Height", h);
		setProperty("AnathemaFBModeSize", d);
	}
	OSSafeReleaseNULL(w);
	OSSafeReleaseNULL(h);
	OSSafeReleaseNULL(d);
}

IODeviceMemory *AnathemaFB::getApertureRange(IOPixelAperture aperture)
{
	if (aperture != kIOFBSystemAperture) return nullptr;
	const FBMode &m = hw.modes[hw.curMode];
	IODeviceMemory *range = vramRange(colours ? hw.surfMax : (uint64_t)hw.stride * m.srcH);
	return colours ? colours->aperture(range, hw.surfMax, m.srcW, m.srcH, hw.stride) : range;
}

IOReturn AnathemaFB::setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data)
{
	return colours ? colours->setTable(channels, count, width, data) : IOFramebuffer::setGammaTable(channels, count, width, data);
}

IODeviceMemory *AnathemaFB::getVRAMRange()
{
	IODeviceMemory *range = vramRange(hw.surfMax);
	return colours ? colours->vram(range) : range;
}

// What CoreDisplay asks about the mode while it sets up the display pipe ("Invalid end point size", spec 14): only
// with Metal on (metalOn()), only the first few calls of each kind.
#define MODE_QUERY_LOG(kind, fmt, ...)                                                             \
	do {                                                                                           \
		static int n_;                                                                             \
		if (metalOn() && n_++ < 6) FB_LOG("output %u: %s: " fmt, hw.head, kind, ##__VA_ARGS__);    \
	} while (0)

IOReturn AnathemaFB::getDisplayModes(IODisplayModeID *ids)
{
	MODE_QUERY_LOG("getDisplayModes", "%u modes", listedModes());
	for (uint32_t i = 0; i < listedModes(); i++) ids[i] = (IODisplayModeID)(onlyMode ? onlyMode : i + 1);
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *info)
{
	if (!validMode(id) || !info) return kIOReturnBadArgument;
	const FBMode &m = hw.modes[id - 1];
	bzero(info, sizeof(*info));
	info->nominalWidth = m.srcW;
	info->nominalHeight = m.srcH;
	info->refreshRate = (IOFixed1616)(((uint64_t)m.refreshMilliHz() << 16) / 1000);
	info->maxDepthIndex = 0;
	info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | ((uint32_t)id == hw.defMode + 1 ? kDisplayModeDefaultFlag : 0) |
	              (m.sharp ? kDisplayModeValidForHiResFlag : 0);     // "looks like" half the size, drawn sharp
	MODE_QUERY_LOG("getInformationForDisplayMode", "mode %d: %ux%u, refresh 0x%x, flags 0x%x", (int)id,
	               info->nominalWidth, info->nominalHeight, (unsigned)info->refreshRate, (unsigned)info->flags);
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture aperture,
                                         IOPixelInformation *info)
{
	if (!validMode(id) || depth != 0 || aperture != kIOFBSystemAperture || !info) return kIOReturnUnsupportedMode;
	const FBMode &m = hw.modes[id - 1];
	bzero(info, sizeof(*info));
	info->bytesPerRow = modeStride((uint32_t)id - 1);
	info->bytesPerPlane = info->bytesPerRow * m.srcH;
	info->bitsPerPixel = 32;
	info->pixelType = kIORGBDirectPixels;
	info->componentCount = 3;
	info->bitsPerComponent = 8;
	info->componentMasks[0] = 0x00ff0000;
	info->componentMasks[1] = 0x0000ff00;
	info->componentMasks[2] = 0x000000ff;
	strlcpy(info->pixelFormat, IO32BitDirectPixels, sizeof(info->pixelFormat));
	info->activeWidth = m.srcW;
	info->activeHeight = m.srcH;
	MODE_QUERY_LOG("getPixelInformation", "mode %d: active %ux%u, %u bytes/row, %u bytes/plane, %u bpp, '%s'", (int)id,
	               (unsigned)info->activeWidth, (unsigned)info->activeHeight, (unsigned)info->bytesPerRow,
	               (unsigned)info->bytesPerPlane, (unsigned)info->bitsPerPixel, info->pixelFormat);
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth)
{
	if (id) *id = (IODisplayModeID)(hw.curMode + 1);
	if (depth) *depth = 0;
	MODE_QUERY_LOG("getCurrentDisplayMode", "mode %u (%ux%u), depth 0", hw.curMode + 1, hw.modes[hw.curMode].srcW,
	               hw.modes[hw.curMode].srcH);
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth)
{
	// with real mode sets the console keeps the firmware's mode; WindowServer then picks the monitor's own (mode 1)
	if (id) *id = hw.intel && intelSetsModes(&hw) ? (IODisplayModeID)(hw.curMode + 1) : onlyMode ? (IODisplayModeID)onlyMode : 1;
	if (depth) *depth = 0;
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::setDisplayMode(IODisplayModeID id, IOIndex depth)
{
	if (!validMode(id) || depth != 0) return kIOReturnUnsupportedMode;
	uint32_t idx = (uint32_t)id - 1;
	if (idx == hw.curMode) return kIOReturnSuccess;
	bool ok = hw.kind == kFBBochs ? bochsSetMode(&hw, idx) : hw.kind == kFBVirtio ? virtioSetMode(&hw, idx) : hw.kind == kFBSvga ? svgaSetMode(&hw, idx)
	                                                      : hw.kind == kFBAmd ? false : intelSetMode(&hw, idx);
	FB_LOG("output %u: mode %u (%ux%u) %s", hw.head, (unsigned)id, hw.modes[idx].srcW, hw.modes[idx].srcH, ok ? "set" : "failed");
	if (hasVblank()) setProperty("AnathemaFBVblanks", vblanks, 64);
	if (ok) publishModeSize();
	if (ok) mirror().newMode(hw.head, nowNS());
	if (colours) colours->again();
	return ok ? kIOReturnSuccess : kIOReturnError;
}

IOReturn AnathemaFB::getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *info)
{
	if (!validMode(id) || !info) return kIOReturnBadArgument;
	const FBMode &m = hw.modes[id - 1];
	bzero(info, sizeof(*info));
	// not an Apple timing id: the same zero the pipeline patches into IONDRV (see kc-timing-id.md)
	info->appleTimingID = kIOTimingIDInvalid;
	info->flags = kIODetailedTimingValid;
	IODetailedTimingInformationV2 &d = info->detailedInfo.v2;
	d.pixelClock = d.minPixelClock = d.maxPixelClock = (UInt64)m.pclkKHz * 1000;
	d.horizontalActive = m.hActive;
	d.horizontalBlanking = m.hBlank;
	d.horizontalSyncOffset = m.hSyncOff;
	d.horizontalSyncPulseWidth = m.hSyncW;
	d.verticalActive = m.vActive;
	d.verticalBlanking = m.vBlank;
	d.verticalSyncOffset = m.vSyncOff;
	d.verticalSyncPulseWidth = m.vSyncW;
	d.horizontalSyncConfig = m.hSyncPos ? kIOSyncPositivePolarity : 0;
	d.verticalSyncConfig = m.vSyncPos ? kIOSyncPositivePolarity : 0;
	if (m.srcW != m.hActive || m.srcH != m.vActive) {
		d.horizontalScaled = m.srcW;
		d.verticalScaled = m.srcH;
		info->flags |= kIOScalingInfoValid;
	}
	MODE_QUERY_LOG("getTimingInfoForDisplayMode", "mode %d: flags 0x%x, timing id %u, %llu Hz clock, h %u+%u (sync %u/%u), "
	               "v %u+%u (sync %u/%u), scaled %ux%u", (int)id, (unsigned)info->flags, (unsigned)info->appleTimingID,
	               (unsigned long long)d.pixelClock, (unsigned)d.horizontalActive, (unsigned)d.horizontalBlanking,
	               (unsigned)d.horizontalSyncOffset, (unsigned)d.horizontalSyncPulseWidth, (unsigned)d.verticalActive,
	               (unsigned)d.verticalBlanking, (unsigned)d.verticalSyncOffset, (unsigned)d.verticalSyncPulseWidth,
	               (unsigned)d.horizontalScaled, (unsigned)d.verticalScaled);
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getAttribute(IOSelect attribute, uintptr_t *value)
{
	if (attribute == kIOHardwareCursorAttribute) {
		if (value) *value = hw.hwCursor;
		return kIOReturnSuccess;
	}
	IOReturn r = IOFramebuffer::getAttribute(attribute, value);
	static int n;
	if (metalOn() && n++ < 24)
		FB_LOG("output %u: getAttribute('%c%c%c%c') -> 0x%x, value 0x%lx", hw.head, (char)(attribute >> 24),
		       (char)(attribute >> 16), (char)(attribute >> 8), (char)attribute, r,
		       (r == kIOReturnSuccess && value) ? (unsigned long)*value : 0ul);
	return r;
}

void AnathemaFB::hardwareSleep()
{
	if (poweredOff) return;
	if (colours) colours->setAwake(false);
	if (hw.kind == kFBVirtio) virtioSleep(&hw);
	if (hw.kind == kFBSvga) svgaSleep(&hw);
	if (hw.kind == kFBBochs) bochsSleep(&hw);
	bool dark = true;
	if (hw.powerStays) dark = amdRest(&hw);
	else if (hw.kind == kFBAmd) dark = amdSleep(&hw, hw.powerGoes) || !hw.powerGoes;
	if (hw.intel) intelIrqEnable(&hw, false);
	if (hw.intel && intelSetsModes(&hw)) intelPower(&hw, false);
	poweredOff = true;
	if (hw.intel) monitorSeen(false);                          // it may be pulled now, and nobody looks
	FB_LOG("sleep: output %u %s", hw.head, dark ? "off" : "NOT off");
}

void AnathemaFB::hardwareWake(bool lit)
{
	if (!poweredOff) return;
	// Intel: the firmware does not light the display on an S3 resume, and this driver only takes over a running pipe
	// unless it sets modes itself (idisp); otherwise the picture does not come back
	bool ok = hw.kind == kFBBochs ? bochsWake(&hw) : hw.kind == kFBVirtio ? virtioWake(&hw) : hw.kind == kFBSvga ? svgaWake(&hw) : hw.powerStays ? amdRise(&hw, lit) : hw.kind == kFBAmd ? amdWake(&hw) :
	          (intelSetsModes(&hw) || intelSwitches(&hw)) && intelWake(&hw);     // Gen9: if its clocks are still there
	if (hw.intel && (ok || intelSetsModes(&hw))) intelIrqEnable(&hw, true);       // the firmware's output: only with its power there
	poweredOff = false;
	panelLightAgain(light);
	if (plugTimer) plugTimer->setTimeoutMS(2000);              // pulled during the sleep: no interrupt told
	if (colours) colours->setAwake(true);
	FB_LOG("wake: output %u, %ux%u %s", hw.head, hw.modes[hw.curMode].srcW, hw.modes[hw.curMode].srcH, ok ? "set again" : "NOT restored");
}

// Before anything has opened the framebuffer (no WindowServer: a headless machine) the family does not manage its
// power, and the kernel's console would stay dark after a sleep.
IOReturn AnathemaFB::systemPower(void *target, void *, UInt32 message, IOService *, void *argument, vm_size_t)
{
	AnathemaFB *fb = (AnathemaFB *)target;
	if (fb->managed || message != kIOMessageSystemCapabilityChange || !argument) return kIOReturnUnsupported;
	const IOPMSystemCapabilityChangeParameters *c = (const IOPMSystemCapabilityChangeParameters *)argument;
	const PowerStep step = powerStep(c->changeFlags, c->fromCapabilities, c->toCapabilities);
	if (step == PowerStep::off) fb->hardwareSleep();
	else if (step == PowerStep::on) fb->hardwareWake();
	return kIOReturnSuccess;        // acknowledged: nothing to wait for
}

static uint64_t nowNs() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }

// WindowServer opens the screen: AnathemaHSW may still be finding out whether this start draws on the chip (intel_desk.h)
void AnathemaFB::deskWait()
{
	uint32_t ms = 0;
	const char *key = hw.kind == kFBAmd ? kRadeonDeskWait : kIntelDeskWait;
	while (hw.pci->getProperty(key) == kOSBooleanTrue && ms < kIntelDeskWaitMs) { IOSleep(50); ms += 50; }
	if (ms >= kIntelDeskWaitMs) hw.pci->setProperty(kIntelDeskLate, true);
	if (ms) FB_LOG("WindowServer waited %u ms for the graphics chip%s", ms, ms >= kIntelDeskWaitMs ? ": without it now" : "");
}

void AnathemaFB::close()
{
	deskAt = 0;
	deskTask = nullptr;
	// The family may paint the screen black here. As at the wake (setAttribute): nothing is written to a card that is not
	// there, a restart waited 15 s for that (VMware's card in QEMU).
	volatile unsigned char *const picture = fFrameBuffer;
	const bool there = !picture || cardAnswers();
	if (!there) { FB_LOG("closed: output %u: no card, the screen is not painted black", hw.head); fFrameBuffer = nullptr; }
	IOFramebuffer::close();
	if (!there && !fFrameBuffer) fFrameBuffer = picture;
}

// IOFramebuffer runs the power management and hands each new state (enableController's table) down here. State 0 is a
// system sleep: the device loses its power, so the mode is set again on the way out of it.
// The display server's connection: its task may give display surfaces twins (ANVGPU_SURFACE_TWIN).
IOReturn AnathemaFB::newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client)
{
	if (type == kIOFBServerConnectType && !anaScreenAllowed("framebuffer")) return kIOReturnNotPrivileged;
	const bool desk = type == kIOFBServerConnectType && hw.kind == kFBIntelHSW;
	if (desk || (type == kIOFBServerConnectType && hw.kind == kFBAmd)) deskWait();
	const IOReturn rc = IOFramebuffer::newUserClient(task, security, type, client);
	if (desk && rc == kIOReturnSuccess) { deskPid = proc_selfpid(); deskTask = task; intelMarksReset(&hw); intelFlipAsked(&hw, true); deskAt = nowNs(); }
	if (rc == kIOReturnSuccess && type == kIOFBServerConnectType && hw.kind == kFBVirtio) virtioServer(&hw, task);
	if (rc == kIOReturnSuccess && type == kIOFBServerConnectType && hw.kind == kFBSvga) svgaServer(&hw, task);
	return rc;
}

// "Detect Displays", and with kSetTransform a rotated picture (the flags in the upper half). No screen here can turn its picture,
// and none says it could (kIOScaleCanRotate in kIOFBScalerInfoKey); IOFramebuffer takes the wish all the same, and WindowServer
// then looks for that key. Refused before it is noted; "not rotated" always passes.
static const IOOptionBits kSetTransform = 0x400, kRotateFlags = 0xf;      // kIOFBSetTransform, kIOFBRotateFlags: not in the SDK's headers
IOReturn AnathemaFB::requestProbe(IOOptionBits options)
{
	if ((options & kSetTransform) && ((options >> 16) & (kRotateFlags | kIOScaleRotateFlags))) return kIOReturnUnsupported;
	return IOFramebuffer::requestProbe(options);
}

IOReturn AnathemaFB::setAttribute(IOSelect attribute, uintptr_t value)
{
	if (attribute == kIOMirrorAttribute && value) mirror().inMirror(hw.head);      // and on to the family, as before
	if (attribute == kIOWindowServerActiveAttribute) {
		// WindowServer says whether it draws this display with the CPU (unaccelerated) or the GPU (accelerated, frames
		// flipped in by the accelerator's display pipe), and when it moves between the two. IOFramebuffer keeps the
		// state only when the driver accepts it; its own answer is "unsupported", which left WindowServer on the
		// CPU path. Accepted where the Metal layer is set up (metalOn); the frame still reaches the host the same
		// way in both: the display pipe copies it into this framebuffer, which the refresh sends on.
		static const char *const names[] = {"unaccelerated", "accelerated", "from accelerated", "to accelerated",
		                                    "sleep", "driver open"};
		uint32_t v = (uint32_t)value, st = v & kIOWSAA_StateMask;
		bool take = metalOn() && st <= kIOWSAA_Sleep;
		// also when Metal went off meanwhile: software draws into its own screen, which has to be the one shown
		if (hw.kind == kFBIntelHSW && st != kIOWSAA_Accelerated && st != kIOWSAA_To_Accelerated) intelFlipHome(&hw, true);
		if (hw.kind == kFBAmd) amdFlipServer(&hw, st == kIOWSAA_Accelerated || st == kIOWSAA_To_Accelerated);
		FB_LOG("output %u: WindowServer %s%s (wsrv 0x%x, was 0x%x): %s", hw.head, st <= 5 ? names[st] : "?",
		       (v & kIOWSAA_Transactional) ? ", transactional" : "", v, wsaa,
		       take ? "accepted" : "left to IOFramebuffer (Metal off)");
		if (!take) return IOFramebuffer::setAttribute(attribute, value);
		wsaa = v;
		setProperty("AnathemaWSAA", (unsigned long long)v, 32);
		// back to drawing with the CPU (or asleep): a blob the display pipe flipped to is not what is drawn now
		if (hw.kind == kFBVirtio && st != kIOWSAA_Accelerated && st != kIOWSAA_To_Accelerated) virtioPipeRelease(&hw);
		return kIOReturnSuccess;
	}
	if (attribute == kIOPowerAttribute && value && !poweredOff && hw.intel && (intelSetsModes(&hw) || intelSwitches(&hw))) {
		// 1 is display sleep: the output goes off so the monitor sleeps too, 2 is on
		if (value >= 2) displayOn = true;
		if (displayOn) {
			bool ok = intelPower(&hw, value >= 2);
			if (intelSetsModes(&hw)) FB_LOG("intel: display %s%s", value >= 2 ? "on" : "asleep", ok ? "" : ", but at the firmware's mode");
			else FB_LOG("intel: display %s%s", value >= 2 ? "on" : "asleep", ok ? "" : value >= 2 ? ", but the output is dark" : ", but the output stays on");
			if (darkTimer) {
				darkTimer->cancelTimeout();
				if (value >= 2 && !ok && intelDark(&hw)) darkTimer->setTimeoutMS(2000);
			}
		}
	}
	if (attribute == kIOPowerAttribute && value >= 2 && darkAt && !poweredOff) panelLightAgain(light);
	if (attribute == kIOPowerAttribute) darkAt = value >= 2 ? 0 : darkAt ? darkAt : uptimeMS();
	if (attribute == kIOPowerAttribute && value && !poweredOff && colours) colours->setLit(value >= 2);
	if (attribute == kIOPowerAttribute && value && !poweredOff && hw.kind == kFBAmd) {
		if (value >= 2) displayOn = true;
		if (displayOn && amdPower(&hw, value >= 2)) FB_LOG("radeon: display %s", value >= 2 ? "on" : "asleep");
	}
	bool off = value == 0;
	if (attribute != kIOPowerAttribute || off == poweredOff) return IOFramebuffer::setAttribute(attribute, value);
	if (off) {
		// true: "protect the hardware". The family has told the accelerators already, before the screen went off, and
		// keeps this one to itself. Without it they heard "will sleep" once more than "did wake" and the display pipe
		// took no frame after a wake: a black screen, unless WindowServer set another mode
		handleEvent(kIOFBNotifyWillSleep, (void *)true);
		hardwareSleep();
		handleEvent(kIOFBNotifyDidSleep);
		return kIOReturnSuccess;
	}
	handleEvent(kIOFBNotifyWillWake);
	hardwareWake(value >= 2);
	// The family now writes the whole picture into the card's memory. With no card at that address every write of a VM ends in
	// the host: 40 s with the controller's gate held, and past 45 s a panic. Without the pointer it leaves the picture out
	// (restoreFramebuffer). Everybody else asks for null first, and waits for the gate this thread holds.
	volatile unsigned char *const picture = fFrameBuffer;
	const bool there = cardAnswers();
	if (!there) { FB_LOG("wake: output %u: no card, no picture written", hw.head); fFrameBuffer = nullptr; }
	handleEvent(kIOFBNotifyDidWake, (void *)true);
	if (!there && !fFrameBuffer) fFrameBuffer = picture;
	return kIOReturnSuccess;
}

// This adapter has a laptop's panel with a backlight in the ACPI tables: AnathemaPlatform's service "backlight" says
// which adapter that is (device and function on bus 0). Not a monitor in a socket of its own that is watched: idisp drives a
// single pipe, so the panel is off and shows nothing of it.
bool AnathemaFB::builtIn()
{
	if (!hw.pci || hw.pci->getBusNumber()) return false;
	if (hw.kind == kFBIntelHSW && intelSeesUnplug(&hw) && edid_external(hw.edid, hw.edidLen)) return false;
	OSDictionary *matching = IOService::nameMatching("backlight");
	OSIterator *it = matching ? IOService::getMatchingServices(matching) : nullptr;
	OSSafeReleaseNULL(matching);
	bool yes = false;
	while (IORegistryEntry *e = it && !yes ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : nullptr) {
		OSNumber *address = OSDynamicCast(OSNumber, e->getProperty("AnathemaPanelAdapter"));
		yes = address && address->unsigned32BitValue() ==
		                 ((UInt32)hw.pci->getDeviceNumber() << 16 | hw.pci->getFunctionNumber());
	}
	OSSafeReleaseNULL(it);
	return yes;
}

// IOGraphics asks this of a built-in connection before it drives a backlight
IOReturn AnathemaFB::getAppleSense(IOIndex index, UInt32 *senseType, UInt32 *primary, UInt32 *extended, UInt32 *displayType)
{
	if (!builtIn()) return IOFramebuffer::getAppleSense(index, senseType, primary, extended, displayType);
	if (senseType) *senseType = 0;
	if (primary) *primary = 0;
	if (extended) *extended = 0;
	if (displayType) *displayType = kGenericLCD;
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t *value)
{
	switch (attribute) {
	case kConnectionEnable:
	case kConnectionCheckEnable:
		if (value) *value = !noMonitor();
		return kIOReturnSuccess;
	case kConnectionFlags:
		if (value) *value = builtIn() ? kIOConnectionBuiltIn : 0;
		return kIOReturnSuccess;
	case kConnectionSupportsHLDDCSense:
		return hw.edidLen ? kIOReturnSuccess : kIOReturnUnsupported;
	default: {
		IOReturn r = IOFramebuffer::getAttributeForConnection(index, attribute, value);
		static int n;
		if (metalOn() && n++ < 24)
			FB_LOG("output %u: getAttributeForConnection(%d, '%c%c%c%c') -> 0x%x, value 0x%lx", hw.head, (int)index,
			       (char)(attribute >> 24), (char)(attribute >> 16), (char)(attribute >> 8), (char)attribute, r,
			       (r == kIOReturnSuccess && value) ? (unsigned long)*value : 0ul);
		return r;
	}
	}
}

IOReturn AnathemaFB::setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value)
{
	if (attribute == kConnectionProbe) {                       // "Detect Displays"
		AnathemaFB *lead = first ? first : this;           // the monitor that is missing may be the other output's
		lead->probeAsk();
		for (uint32_t i = 0; i < lead->headCount; i++) lead->heads[i]->probeAsk();
		return kIOReturnSuccess;
	}
	return IOFramebuffer::setAttributeForConnection(index, attribute, value);
}

IOReturn AnathemaFB::getDDCBlock(IOIndex, UInt32 block, IOSelect, IOOptionBits, UInt8 *data, IOByteCount *length)
{
	// block numbers start at 1
	if (!data || !length || block < 1) return kIOReturnBadArgument;
	const uint8_t *b = block <= hw.edidLen / 128 ? hw.edid + (block - 1) * 128 : hw.kind == kFBVirtio ? virtioEdidBlock(&hw, block - 1) : nullptr;
	if (!b) return kIOReturnBadArgument;
	IOByteCount n = *length < 128 ? *length : 128;
	memcpy(data, b, n);
	*length = n;
	return kIOReturnSuccess;
}

// virtio: the plane is 64x64, but IOFramebuffer is told the largest cursor it has (kIOFBMaxCursorWidth), so it never
// falls back for size: what it does instead of a refused hardware cursor (here: drew nothing at all, and the plane kept
// the previous picture) is worse than a cursor cut to the plane. A bigger image (Retina, an enlarged pointer) keeps its
// size and is cut to the 64x64 around its hot spot, which keeps the tip.
bool AnathemaFB::virtioCursorImage(void *cursorImage, IOHardwareCursorInfo *info)
{
	const uint32_t D = FB_CURSOR_DIM, MAX = kIOFBMaxCursorWidth;
	bzero(cursorTmp, MAX * MAX * 4);
	IOHardwareCursorDescriptor desc = {};
	desc.majorVersion = kHardwareCursorDescriptorMajorVersion;
	desc.width = desc.height = MAX;
	desc.bitDepth = 32;
	info->majorVersion = kHardwareCursorInfoMajorVersion;
	info->hardwareCursorData = (UInt8 *)cursorTmp;
	if (!convertCursorImage(cursorImage, &desc, info)) return false;
	uint32_t w = info->cursorWidth, h = info->cursorHeight, hx = info->cursorHotSpotX, hy = info->cursorHotSpotY;
	if (!w || !h || w > MAX || h > MAX || hx >= w || hy >= h) return false;
	uint32_t ox = 0, oy = 0;
	if (w > D) ox = hx > 8 ? (hx - 8 < w - D ? hx - 8 : w - D) : 0;
	if (h > D) oy = hy > 8 ? (hy - 8 < h - D ? hy - 8 : h - D) : 0;
	bzero(cursorPlane, D * D * 4);
	for (uint32_t y = 0; y < D && oy + y < h; y++)
		for (uint32_t x = 0; x < D && ox + x < w; x++) cursorPlane[y * D + x] = cursorTmp[(oy + y) * w + ox + x];
	return ::virtioCursorImage(&hw, cursorPlane, hx - ox, hy - oy);
}

IOReturn AnathemaFB::setCursorImage(void *cursorImage)
{
	if (!hw.hwCursor) return kIOReturnUnsupported;
	if (hw.kind == kFBVirtio) {
		IOHardwareCursorInfo info = {};
		bool ok = virtioCursorImage(cursorImage, &info);
		// IOFramebuffer's first call is a probe that is meant to fail. Any other failure: the plane must not keep
		// showing the previous picture while IOFramebuffer handles the cursor some other way.
		if (!ok) virtioCursorHide(&hw);
		// noted here (a spin lock is held: no logging), logged by the refresh timer, the first 64. A refused image
		// has no converted size: the one IOFramebuffer holds is logged instead.
		// only a picture different from the last one logged (IOFramebuffer goes round its cursor frames with the
		// same one in each)
		uint32_t frame = (uint32_t)(uintptr_t)cursorImage;
		CursorLog l = {frame, info.cursorWidth, info.cursorHeight, info.cursorHotSpotX, info.cursorHotSpotY, ok};
		if (!ok && priv)
			l = {frame, (uint32_t)priv->cursorSize[0 != frame].width, (uint32_t)priv->cursorSize[0 != frame].height,
			     (uint32_t)priv->hotSpot[0 != frame].x, (uint32_t)priv->hotSpot[0 != frame].y, ok};
		bool fresh = l.w != curLogLast.w || l.h != curLogLast.h || l.hx != curLogLast.hx || l.hy != curLogLast.hy ||
		             l.ok != curLogLast.ok;
		if (fresh && curLogN - curLogDone < 8 && curLogN < 64) {
			curLog[curLogN % 8] = l;
			curLogLast = l;
			__sync_synchronize();
			curLogN++;
		}
		return ok ? kIOReturnSuccess : kIOReturnUnsupported;
	}
	uint32_t *tmp = cursorPlane;
	if (!tmp) return kIOReturnUnsupported;
	bzero(tmp, FB_CURSOR_DIM * FB_CURSOR_DIM * 4);
	IOHardwareCursorDescriptor desc = {};
	desc.majorVersion = kHardwareCursorDescriptorMajorVersion;
	desc.width = desc.height = FB_CURSOR_DIM;
	desc.bitDepth = 32;
	IOHardwareCursorInfo info = {};
	info.majorVersion = kHardwareCursorInfoMajorVersion;
	info.hardwareCursorData = (UInt8 *)tmp;
	bool ok = convertCursorImage(cursorImage, &desc, &info);
	if (ok) {
		// the converter writes a cursorWidth x cursorHeight image; place it at the top left of the 64x64 plane
		uint32_t w = info.cursorWidth, h = info.cursorHeight;
		if (w && h && w <= FB_CURSOR_DIM && h <= FB_CURSOR_DIM && w < FB_CURSOR_DIM)
			for (int y = (int)h - 1; y >= 0; y--) {
				for (int x = FB_CURSOR_DIM - 1; x >= 0; x--)
					tmp[y * FB_CURSOR_DIM + x] = (uint32_t)x < w ? tmp[y * w + x] : 0;
			}
		ok = intelCursorImage(&hw, tmp);
	}
	return ok ? kIOReturnSuccess : kIOReturnUnsupported;
}

IOReturn AnathemaFB::setCursorState(SInt32 x, SInt32 y, bool visible)
{
	if (!hw.hwCursor) return kIOReturnUnsupported;
	if (hw.kind == kFBVirtio) virtioCursorState(&hw, x, y, visible);
	else intelCursorState(&hw, x, y, visible);
	return kIOReturnSuccess;
}

bool AnathemaFB::isConsoleDevice()
{
	PE_Video v = {};
	if (getPlatform()->getConsoleInfo(&v) != kIOReturnSuccess) return false;
	uint64_t base = (uint64_t)v.v_baseAddr & ~1ULL;
	if (hw.kind == kFBVirtio) return virtioOwnsConsole(&hw, base);
	return base >= hw.apertureBase && base < hw.apertureBase + hw.apertureLen;
}

// The display pipe's contract. Frames: virtio-gpu flips to a frame that is a blob, the accelerator copies everything else
// (flags 0: no ShowCopies). VBL: none from the hardware (the accelerator's software VBL). Timing: the IOFramebuffer's own
// answers (timing NULL).
const AnaScanoutOps AnathemaFB::scanoutOps = {
	kAnaScanoutMagic, kAnaScanoutVersion, sizeof(AnaScanoutOps), 0,
	opScanoutMemory, opShow, opDone, opRelease, opAnnounceMode, nullptr, opCopyBegin, opFlush, opHostVisible, nullptr,
};

// Haswell: the first output's show() takes every linear 32-bit frame, and its scanoutMemory is one of the pipe's screens, real
// pages the family can wire. The others' show() declines, and the accelerator copies into their scanoutMemory, software's screen
const AnaScanoutOps AnathemaFB::intelOps = {
	kAnaScanoutMagic, kAnaScanoutVersion, sizeof(AnaScanoutOps), kAnaScanoutShowCopies | kAnaScanoutDeviceMemory,
	opScanoutMemory, opShow, opDone, opRelease, opAnnounceMode, nullptr, opCopyBegin, opFlush, opHostVisible, nullptr,
};

// The laptop Radeon and VMware's card: a frame show() declines is copied into ordinary pages (cached, so no device memory), and flush() shows them
const AnaScanoutOps AnathemaFB::amdOps = {
	kAnaScanoutMagic, kAnaScanoutVersion, sizeof(AnaScanoutOps), kAnaScanoutShowCopies,
	opScanoutMemory, opShow, opDone, opRelease, opAnnounceMode, nullptr, opCopyBegin, opFlush, opHostVisible, nullptr,
};

// "AnathemaFBFlush" / flush: the display pipe (AnathemaGA) has copied a frame into the aperture. Only virtio-gpu and the Radeon
// need to be told: the host sees guest memory only when it is transferred. Everything else is scanned out as it is.
IOReturn AnathemaFB::opFlush(IOService *s)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (fb && fb->hw.kind == kFBAmd && fb->metalOn()) amdFlipPush(&fb->hw);
	if (fb && fb->hw.kind == kFBIntelHSW) intelCopied(&fb->hw);
	if (fb && fb->hw.kind == kFBSvga && fb->metalOn()) svgaFlipPush(&fb->hw);
	if (!fb || fb->hw.kind != kFBVirtio) return kIOReturnSuccess;
	return virtioFlush(&fb->hw) ? kIOReturnSuccess : kIOReturnError;
}

// "AnathemaFBPipeShow" / show (the display pipe's frame): shown with no copy if it is a blob; kIOReturnUnsupported (and
// the pipe copies) otherwise
IOReturn AnathemaFB::opShow(IOService *s, AnaScanoutFrame *f)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (fb && f && fb->hw.kind == kFBIntelHSW) return fb->metalOn() ? intelFlipShow(&fb->hw, f) : kIOReturnUnsupported;
	if (fb && f && fb->hw.kind == kFBAmd) return fb->metalOn() ? amdFlipShow(&fb->hw, f) : kIOReturnUnsupported;
	if (fb && f && fb->hw.kind == kFBSvga) {
		const IOReturn rc = fb->metalOn() ? svgaFlipShow(&fb->hw, f) : kIOReturnUnsupported;
		fb->setProperty("Anathema,PipeFrames", svgaFrames(&fb->hw), 64);
		fb->setProperty("Anathema,PipeChanged", svgaFramesChanged(&fb->hw), 64);
		return rc;
	}
	if (!fb || fb->hw.kind != kFBVirtio || !f) return kIOReturnUnsupported;
	return virtioPipeShow(&fb->hw, f);
}

// "AnathemaFBPipeCopy" / copyBegin: a frame is being copied in, until the flush
void AnathemaFB::opCopyBegin(IOService *s)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (fb && fb->hw.kind == kFBVirtio) virtioPipeCopy(&fb->hw);
}

// "AnathemaFBPipeDone" / done: has the host taken that flip?
bool AnathemaFB::opDone(IOService *s, uint64_t seq)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (fb && fb->hw.kind == kFBIntelHSW) return intelFlipDone(&fb->hw, seq);
	if (fb && fb->hw.kind == kFBAmd) return amdFlipDone(&fb->hw, seq);
	if (!fb || fb->hw.kind != kFBVirtio) return true;
	return virtioPipeDone(&fb->hw, seq);
}

// "AnathemaFBPipeRelease" / release: the pipe stopped presenting
void AnathemaFB::opRelease(IOService *s)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (fb && fb->hw.kind == kFBVirtio) virtioPipeRelease(&fb->hw);
	if (fb && fb->hw.kind == kFBIntelHSW) intelFlipHome(&fb->hw, true);
	if (fb && fb->hw.kind == kFBAmd) amdFlipHome(&fb->hw);
}

// "AnathemaFBHostVisible" / hostVisible: where the host-visible region is, physically (0, 0: none)
IOReturn AnathemaFB::opHostVisible(IOService *s, uint64_t *base, uint64_t *len)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (!fb || fb->hw.kind != kFBVirtio || !base || !len) return kIOReturnUnsupported;
	virtioHostVisible(&fb->hw, base, len);
	return kIOReturnSuccess;
}

// "AnathemaFBScanoutMemory" / scanoutMemory: the memory this framebuffer scans out, as a descriptor of real pages
// (retained). The aperture range is a physical-range descriptor the accelerator family cannot wire for its resource
// ("failed to wire down system mapping").
IOReturn AnathemaFB::opScanoutMemory(IOService *s, IOMemoryDescriptor **out)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	IOMemoryDescriptor *md = !fb ? nullptr : fb->hw.kind == kFBVirtio ? virtioScanoutMemory(&fb->hw) :
	                         fb->hw.kind == kFBIntelHSW && fb->metalOn() ? intelFlipMemory(&fb->hw) :
	                         fb->hw.kind == kFBAmd && fb->metalOn() ? amdFlipMemory(&fb->hw) :
	                         fb->hw.kind == kFBSvga && fb->metalOn() ? svgaFlipMemory(&fb->hw) : nullptr;
	if (!md || !out) return kIOReturnUnsupported;
	md->retain();
	*out = md;
	return kIOReturnSuccess;
}

// "AnathemaFBAnnounceMode" / announceMode (from AnathemaGA, Metal on only): the current mode announced again as a
// mode-change pair. The accelerator's display pipe becomes usable only inside a WillChange/DidChange pair it sees after
// it exists (gpu-cleanroom spec 07, section 1); ours finished its mode set before the accelerator started, and without
// WindowServer (or before it sets a mode) none follows.
IOReturn AnathemaFB::opAnnounceMode(IOService *s)
{
	AnathemaFB *fb = OSDynamicCast(AnathemaFB, s);
	if (!fb) return kIOReturnBadArgument;
	IOWorkLoop *wl = fb->getWorkLoop();
	FB_LOG("output %u: mode announce asked (Metal %d, work loop %p)", fb->hw.head, fb->metalOn(), wl);
	if (!fb->metalOn()) return kIOReturnNotPermitted;
	if (!wl) return kIOReturnNotReady;
	return wl->runAction(
	    [](OSObject *o, void *, void *, void *, void *) -> IOReturn {
		    AnathemaFB *fb = (AnathemaFB *)o;
		    IOReturn a = fb->deliverFramebufferNotification(kIOFBNotifyDisplayModeWillChange);
		    IOReturn b = fb->deliverFramebufferNotification(kIOFBNotifyDisplayModeDidChange);
		    FB_LOG("output %u: current mode announced to the accelerator (will change 0x%x, did change 0x%x)",
		           fb->hw.head, a, b);
		    return kIOReturnSuccess;
	    },
	    fb);
}

// The contract table (kAnaScanoutGetOps), and the older names an AnathemaGA without the contract calls; both run the
// code above.
IOReturn AnathemaFB::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
	if (!name) return IOFramebuffer::callPlatformFunction(name, wait, p1, p2, p3, p4);
	if (name->isEqualTo(kIntelDeskAsk)) {
		if (hw.kind != kFBIntelHSW || !p1) return kIOReturnUnsupported;
		IntelDesk *d = (IntelDesk *)p1;
		d->serverAt = deskAt;
		d->pid = deskPid;
		d->frames = intelFlipFrames(&hw);
		d->pipe = intelFlipAsked(&hw, false);
		d->dark = intelNoMonitor(&hw);
		return kIOReturnSuccess;
	}
	if (name->isEqualTo(kIntelDeskMark)) {
		if (hw.kind != kFBIntelHSW || !metalOn()) return kIOReturnUnsupported;
		if (!p1 || p1 != deskTask) return kIOReturnNotPrivileged;
		return intelMark(&hw, *(uint32_t *)p2, *(uint64_t *)p3, p4 != nullptr) ? kIOReturnSuccess : kIOReturnNoResources;
	}
	if (name->isEqualTo(kAnaScanoutGetOps)) {
		if (!p1) return kIOReturnBadArgument;
		*(const AnaScanoutOps **)p1 = hw.kind == kFBIntelHSW ? &intelOps : hw.kind == kFBAmd || hw.kind == kFBSvga ? &amdOps : &scanoutOps;
		if (p2) *(uint32_t *)p2 = kAnaScanoutVersion;
		return kIOReturnSuccess;
	}
	// "AnathemaIntelGTInterrupt" (p1: void (*fn)(void *), p2: ctx): the 3D driver of the same Intel chip shares its one
	// interrupt. fn(ctx) runs in the interrupt filter, with the chip's master bit off and our register lock held; no fn
	// ends it. Unsupported unless real mode sets run here: then this driver takes no interrupt and the other may have it.
	if (name->isEqualTo("AnathemaIntelGTInterrupt")) {
		if (!irqSource) return kIOReturnUnsupported;
		intelGTInterrupt(&hw, (void (*)(void *))p1, p2);
		return kIOReturnSuccess;
	}
	// "AnathemaFBSurfaceBusy" (p1: uint32_t IOSurface id, p2: uint64_t mark, AnaBusyMarks.h): kIOReturnBusy while the
	// display server's GPU still draws into that surface for a frame (ANVGPU_TWIN_BUSY), so the display pipe holds the
	// frame back; kIOReturnSuccess otherwise. *p2 0 in: takes the newest submission outstanding; else waits for <= it.
	// (a platform function, not a contract op: the contract's other providers have no busy marks)
	if (name->isEqualTo("AnathemaFBSurfaceBusy")) {
		if (hw.kind == kFBIntelHSW && p1 && p2) return intelSurfaceBusy(&hw, *(uint32_t *)p1, (uint64_t *)p2) ? kIOReturnBusy : kIOReturnSuccess;
		if (hw.kind == kFBSvga && p1 && p2) return svgaSurfaceBusy(&hw, *(uint32_t *)p1, (uint64_t *)p2) ? kIOReturnBusy : kIOReturnSuccess;
		if (hw.kind != kFBVirtio || !p1 || !p2) return kIOReturnSuccess;
		return virtioSurfaceBusy(&hw, *(uint32_t *)p1, (uint64_t *)p2) ? kIOReturnBusy : kIOReturnSuccess;
	}
	if (name->isEqualTo("AnathemaFBFlush")) return opFlush(this);
	if (name->isEqualTo("AnathemaFBPipeShow")) return opShow(this, (AnaScanoutFrame *)p1);
	if (name->isEqualTo("AnathemaFBPipeCopy")) {
		opCopyBegin(this);
		return kIOReturnSuccess;
	}
	if (name->isEqualTo("AnathemaFBPipeDone")) {
		if (!p1) return kIOReturnSuccess;
		return opDone(this, *(uint64_t *)p1) ? kIOReturnSuccess : kIOReturnNotReady;
	}
	if (name->isEqualTo("AnathemaFBPipeRelease")) {
		opRelease(this);
		return kIOReturnSuccess;
	}
	if (name->isEqualTo("AnathemaFBHostVisible")) return opHostVisible(this, (uint64_t *)p1, (uint64_t *)p2);
	if (name->isEqualTo("AnathemaFBScanoutMemory")) return opScanoutMemory(this, (IOMemoryDescriptor **)p1);
	if (name->isEqualTo("AnathemaFBAnnounceMode")) return opAnnounceMode(this);
	return IOFramebuffer::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

// Apple's AppleVirtIOPCITransport matches every virtio PCI device and would set the GPU up as well. This claims the
// virtio-gpu device in the default match category first (it has no virtio-gpu driver to offer anyway).
class AnathemaVirtioHold : public IOService {
	OSDeclareDefaultStructors(AnathemaVirtioHold)
};
OSDefineMetaClassAndStructors(AnathemaVirtioHold, IOService)
