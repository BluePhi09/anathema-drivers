// SPDX-License-Identifier: MIT
// A PC whose graphics card has no driver of ours shows macOS through Apple's IONDRVFramebuffer, on the picture the firmware
// left. That one has no colour table, so "Invert colors" and Night Shift changed nothing. This is the same driver with
// such a table: everything but the memory macOS maps and the table itself stays Apple's.
#include <IOKit/ndrvsupport/IONDRVFramebuffer.h>
#include <pexpert/pexpert.h>
#include "colour_screen.h"

// not in the public headers: how many bytes IOFramebuffer leaves free in front of the table
#define kIOFBGammaHeaderSizeKey "IOFBGammaHeaderSize"

class AnathemaBootScreen : public IONDRVFramebuffer
{
	OSDeclareDefaultStructors(AnathemaBootScreen)
	AnathemaFBColourScreen *colours;
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;
	IOReturn enableController() override;
	IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;
	IODeviceMemory *getVRAMRange() override;
	IOReturn setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data) override;
	IOReturn setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data, bool sync) override;
};
OSDefineMetaClassAndStructors(AnathemaBootScreen, IONDRVFramebuffer)

IOService *AnathemaBootScreen::probe(IOService *provider, SInt32 *score)
{
	if (!AnathemaFBColourScreen::wanted()) return nullptr;     // Apple's class itself, as before
	// `colours` would lie on top of Apple's members if its class had grown since the header was published
	if (IONDRVFramebuffer::metaClass->getClassSize() != sizeof(IONDRVFramebuffer)) {
		IOLog("AnathemaBootScreen: Apple's class is %u bytes, not %u: left alone, no colour tables\n",
		      IONDRVFramebuffer::metaClass->getClassSize(), (unsigned)sizeof(IONDRVFramebuffer));
		return nullptr;
	}
	return IONDRVFramebuffer::probe(provider, score);
}

bool AnathemaBootScreen::start(IOService *provider)
{
	colours = AnathemaFBColourScreen::make(this, "AnathemaBootScreen");
	// read by anathema-sleep-switch: this display does not come back after sleep, as Apple's class
	setProperty("AnathemaSystemSleep", kOSBooleanFalse);
	return IONDRVFramebuffer::start(provider);
}

void AnathemaBootScreen::stop(IOService *provider)
{
	if (colours) colours->stop();
	IONDRVFramebuffer::stop(provider);
}

void AnathemaBootScreen::free()
{
	OSSafeReleaseNULL(colours);
	IONDRVFramebuffer::free();
}

IOReturn AnathemaBootScreen::enableController()
{
	const IOReturn rc = IONDRVFramebuffer::enableController();
	// Apple's driver says 8 bits here, whatever the card; the firmware's picture takes no table and it reports success
	if (rc == kIOReturnSuccess && colours) {
		setProperty(kIOFBGammaWidthKey, 16, 32);
		setProperty(kIOFBGammaCountKey, 256, 32);
		setProperty(kIOFBGammaHeaderSizeKey, 0ULL, 32);
	}
	return rc;
}

IODeviceMemory *AnathemaBootScreen::getVRAMRange()
{
	IODeviceMemory *range = IONDRVFramebuffer::getVRAMRange();
	return colours ? colours->vram(range) : range;
}

IODeviceMemory *AnathemaBootScreen::getApertureRange(IOPixelAperture aperture)
{
	IODeviceMemory *range = IONDRVFramebuffer::getApertureRange(aperture);
	IODisplayModeID mode;
	IOIndex depth;
	IOPixelInformation p;
	if (!range || !colours || aperture != kIOFBSystemAperture || getCurrentDisplayMode(&mode, &depth) != kIOReturnSuccess ||
	    getPixelInformation(mode, depth, aperture, &p) != kIOReturnSuccess || p.bitsPerPixel != 32 || p.bitsPerComponent != 8 ||
	    (uint64_t)p.bytesPerRow * p.activeHeight > range->getLength())
		return range;
	// not the whole range: Apple's is 128 bytes longer than the picture, and so longer than the video memory it reports
	return colours->aperture(range, (uint64_t)p.bytesPerRow * p.activeHeight, p.activeWidth, p.activeHeight, p.bytesPerRow);
}

IOReturn AnathemaBootScreen::setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data)
{
	return colours ? colours->setTable(channels, count, width, data) : IONDRVFramebuffer::setGammaTable(channels, count, width, data);
}

IOReturn AnathemaBootScreen::setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data, bool sync)
{
	return colours ? colours->setTable(channels, count, width, data) : IONDRVFramebuffer::setGammaTable(channels, count, width, data, sync);
}
