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
