// AnathemaFB: Anathema's own IOFramebuffer for real PCs, replacing IONDRVFramebuffer's firmware framebuffer.
// Off unless boot-arg `anfb` has bit 0: then this driver outbids IONDRV on the display's PCI device.
//   anfb=1  take over (Intel: firmware mode + EDID + hardware cursor)
//   anfb=3  also offer scaled resolutions
//   +4      no hardware cursor
//   +16     Intel: let the machine sleep although the display does not come back after it (for tests over the network)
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
#include <IOKit/IODeviceMemory.h>
#include <pexpert/pexpert.h>
#include "hw.h"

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
	bool poweredOff;               // power state 0: system sleep (display sleep is state 1 and leaves the output on)
	bool managed;                  // the family manages our power: from the first open (WindowServer) on
	IONotifier *sleepWake;
	static IOReturn systemPower(void *target, void *, UInt32 message, IOService *, void *, vm_size_t);
	void hardwareSleep();
	void hardwareWake();

	uint32_t modeStride(uint32_t idx) const
	{
		if (idx == hw.curMode) return hw.stride;
		uint32_t w = hw.modes[idx].srcW * 4;
		return hw.kind == kFBBochs ? w : (w + 63) & ~63u;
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
	IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;
	IODeviceMemory *getVRAMRange() override;
	const char *getPixelFormats() override { return IO32BitDirectPixels "\0"; }
	IOItemCount getDisplayModeCount() override { return hw.modeCount; }
	IOReturn getDisplayModes(IODisplayModeID *ids) override;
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
	IOReturn setAttribute(IOSelect attribute, uintptr_t value) override;
	IOReturn setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value) override;
	IOReturn getAppleSense(IOIndex index, UInt32 *senseType, UInt32 *primary, UInt32 *extended,
	                       UInt32 *displayType) override;
	bool builtIn();
	bool hasDDCConnect(IOIndex index) override { return hw.edidLen != 0; }
	IOReturn getDDCBlock(IOIndex index, UInt32 block, IOSelect type, IOOptionBits options, UInt8 *data,
	                     IOByteCount *length) override;
	IOReturn setCursorImage(void *cursorImage) override;
	IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override;
	bool isConsoleDevice() override;
};

OSDefineMetaClassAndStructors(AnathemaFB, IOFramebuffer)

IOService *AnathemaFB::probe(IOService *provider, SInt32 *score)
{
	uint32_t flags = 0;
	if (!PE_parse_boot_argn("anfb", &flags, sizeof(flags)) || !(flags & kANFBEnable)) return nullptr;
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci) return nullptr;
	if (!IOFramebuffer::probe(provider, score)) return nullptr;
	bzero(&hw, sizeof(hw));
	hw.pci = pci;
	hw.flags = flags;
	uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID);
	hw.deviceID = pci->configRead16(kIOPCIConfigDeviceID);
	pci->setMemoryEnable(true);
	bool ok = false;
	if (vendor == 0x1234 && hw.deviceID == 0x1111) {
		hw.kind = kFBBochs;
		ok = bochsProbe(&hw);
	} else if (vendor == 0x8086 && (hw.kind = intelKind(hw.deviceID)) != kFBNone) {
		ok = intelProbe(&hw);
	}
	if (!ok) {
		FB_LOG("%04x:%04x left to IONDRV", vendor, hw.deviceID);
		return nullptr;
	}
	return this;
}

bool AnathemaFB::start(IOService *provider)
{
	bool ok = hw.kind == kFBBochs ? bochsStart(&hw) : intelStart(&hw);
	if (!ok) return false;
	if (!IOFramebuffer::start(provider)) {
		FB_LOG("IOFramebuffer::start failed");
		return false;
	}
	setProperty("AnathemaFBModes", hw.modeCount, 32);
	sleepWake = registerSleepWakeInterest(systemPower, this);
	FB_LOG("started: %u modes, current %ux%u", hw.modeCount, hw.modes[hw.curMode].srcW, hw.modes[hw.curMode].srcH);
	return true;
}

void AnathemaFB::stop(IOService *provider)
{
	if (sleepWake) { sleepWake->remove(); sleepWake = nullptr; }
	if (hw.kind != kFBBochs) intelStop(&hw);
	IOFramebuffer::stop(provider);
}

void AnathemaFB::free()
{
	OSSafeReleaseNULL(hw.apertureMap);
	OSSafeReleaseNULL(hw.mmioMap);
	IOFramebuffer::free();
}

IOReturn AnathemaFB::enableController()
{
	// IOFramebuffer leaves power management to the subclass (IONDRVFramebuffer::initForPM does this): without a
	// registered power driver the framebuffer and the AppleDisplay under it stay at power state 0, so no display
	// comes online. It runs from enableController, as in IONDRVFramebuffer: the family's shared state does not exist before the first open. The three states are IONDRVSupport's table for a boot display: off, doze, usable and on.
	// Its flag kIOPMPreventSystemSleep (the kernel then names us under "System sleep preventers") is for a display that
	// does not come back after a sleep, which is Intel's here: there only bit 4 of anfb lets the machine sleep.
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
	bool restores = hw.kind == kFBBochs || (hw.flags & kANFBSleep);
	registerPowerDriver(this, restores ? canSleep : keepsAwake, 3);
	managed = true;
	temporaryPowerClampOn();
	changePowerStateTo(1);
	return kIOReturnSuccess;
}

IODeviceMemory *AnathemaFB::getApertureRange(IOPixelAperture aperture)
{
	if (aperture != kIOFBSystemAperture) return nullptr;
	return vramRange((uint64_t)hw.stride * hw.modes[hw.curMode].srcH);
}

IODeviceMemory *AnathemaFB::getVRAMRange()
{
	return vramRange(hw.surfMax);
}

IOReturn AnathemaFB::getDisplayModes(IODisplayModeID *ids)
{
	for (uint32_t i = 0; i < hw.modeCount; i++) ids[i] = (IODisplayModeID)(i + 1);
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
	info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | (id == 1 ? kDisplayModeDefaultFlag : 0);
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
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth)
{
	if (id) *id = (IODisplayModeID)(hw.curMode + 1);
	if (depth) *depth = 0;
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth)
{
	if (id) *id = 1;
	if (depth) *depth = 0;
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::setDisplayMode(IODisplayModeID id, IOIndex depth)
{
	if (!validMode(id) || depth != 0) return kIOReturnUnsupportedMode;
	uint32_t idx = (uint32_t)id - 1;
	if (idx == hw.curMode) return kIOReturnSuccess;
	bool ok = hw.kind == kFBBochs ? bochsSetMode(&hw, idx) : intelSetMode(&hw, idx);
	FB_LOG("mode %u (%ux%u) %s", (unsigned)id, hw.modes[idx].srcW, hw.modes[idx].srcH, ok ? "set" : "failed");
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
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::getAttribute(IOSelect attribute, uintptr_t *value)
{
	if (attribute == kIOHardwareCursorAttribute) {
		if (value) *value = hw.hwCursor;
		return kIOReturnSuccess;
	}
	return IOFramebuffer::getAttribute(attribute, value);
}

void AnathemaFB::hardwareSleep()
{
	if (poweredOff) return;
	poweredOff = true;
}

void AnathemaFB::hardwareWake()
{
	if (!poweredOff) return;
	// Intel: the firmware does not light the display on an S3 resume, and this driver only takes over a running pipe
	// (no PLL or link training yet, see IGPU.md), so there the picture does not come back
	bool ok = hw.kind == kFBBochs && bochsWake(&hw);
	poweredOff = false;
	FB_LOG("wake: %ux%u %s", hw.modes[hw.curMode].srcW, hw.modes[hw.curMode].srcH, ok ? "set again" : "NOT restored");
}

// Before anything has opened the framebuffer (no WindowServer: a headless machine) the family does not manage its
// power, and the kernel's console would stay dark after a sleep.
IOReturn AnathemaFB::systemPower(void *target, void *, UInt32 message, IOService *, void *, vm_size_t)
{
	AnathemaFB *fb = (AnathemaFB *)target;
	if (fb->managed) return kIOReturnUnsupported;
	if (message == kIOMessageSystemWillSleep) fb->hardwareSleep();
	else if (message == kIOMessageSystemHasPoweredOn) fb->hardwareWake();
	return kIOReturnSuccess;        // acknowledged: nothing to wait for
}

// IOFramebuffer runs the power management and hands each new state (enableController's table) down here. State 0 is a
// system sleep: the device loses its power, so the mode is set again on the way out of it.
IOReturn AnathemaFB::setAttribute(IOSelect attribute, uintptr_t value)
{
	bool off = value == 0;
	if (attribute != kIOPowerAttribute || off == poweredOff) return IOFramebuffer::setAttribute(attribute, value);
	if (off) {
		handleEvent(kIOFBNotifyWillSleep);
		hardwareSleep();
		handleEvent(kIOFBNotifyDidSleep);
		return kIOReturnSuccess;
	}
	handleEvent(kIOFBNotifyWillWake);
	hardwareWake();
	handleEvent(kIOFBNotifyDidWake, (void *)true);
	return kIOReturnSuccess;
}

// This adapter has a laptop's panel with a backlight in the ACPI tables: AnathemaPlatform's service "backlight" says
// which adapter that is (device and function on bus 0).
bool AnathemaFB::builtIn()
{
	if (!hw.pci || hw.pci->getBusNumber()) return false;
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
		if (value) *value = 1;
		return kIOReturnSuccess;
	case kConnectionFlags:
		if (value) *value = builtIn() ? kIOConnectionBuiltIn : 0;
		return kIOReturnSuccess;
	case kConnectionSupportsHLDDCSense:
		return hw.edidLen ? kIOReturnSuccess : kIOReturnUnsupported;
	default:
		return IOFramebuffer::getAttributeForConnection(index, attribute, value);
	}
}

IOReturn AnathemaFB::setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value)
{
	if (attribute == kConnectionProbe) return kIOReturnSuccess;
	return IOFramebuffer::setAttributeForConnection(index, attribute, value);
}

IOReturn AnathemaFB::getDDCBlock(IOIndex, UInt32 block, IOSelect, IOOptionBits, UInt8 *data, IOByteCount *length)
{
	// block numbers start at 1
	if (!data || !length || block < 1 || block * 128 > hw.edidLen) return kIOReturnBadArgument;
	IOByteCount n = *length < 128 ? *length : 128;
	memcpy(data, hw.edid + (block - 1) * 128, n);
	*length = n;
	return kIOReturnSuccess;
}

IOReturn AnathemaFB::setCursorImage(void *cursorImage)
{
	if (!hw.hwCursor) return kIOReturnUnsupported;
	uint32_t *tmp = IONew(uint32_t, FB_CURSOR_DIM * FB_CURSOR_DIM);
	if (!tmp) return kIOReturnNoMemory;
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
	IODelete(tmp, uint32_t, FB_CURSOR_DIM * FB_CURSOR_DIM);
	return ok ? kIOReturnSuccess : kIOReturnUnsupported;
}

IOReturn AnathemaFB::setCursorState(SInt32 x, SInt32 y, bool visible)
{
	if (!hw.hwCursor) return kIOReturnUnsupported;
	intelCursorState(&hw, x, y, visible);
	return kIOReturnSuccess;
}

bool AnathemaFB::isConsoleDevice()
{
	PE_Video v = {};
	if (getPlatform()->getConsoleInfo(&v) != kIOReturnSuccess) return false;
	uint64_t base = (uint64_t)v.v_baseAddr & ~1ULL;
	return base >= hw.apertureBase && base < hw.apertureBase + hw.apertureLen;
}
