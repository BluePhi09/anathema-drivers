// SPDX-License-Identifier: MIT
// The IOService that owns an AMD display-class PCI function and runs drm-kmod's amdgpu on it, on a kernel thread
// of its own. Nothing happens without the boot argument radeon=<mode>:
//   (absent), off   the kext does not attach
//   selftest        the layer comes up and runs its self-tests (any AMD display function; QEMU's ati-vga will do)
//   <stage>         amdgpu runs on a supported device (Krackan 1002:1114) up to that stage (xkpi_amdgpu.c)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOWorkLoop.h>
#include "xb/aks.h"

extern "C" {
void xb_xnu_init(void);
int xkpi_main(void *dev, const char *mode);	// xkpi_amdgpu.c, on the FreeBSD side
int xb_guarded_call(int (*fn)(void *), void *arg, int *aborted);
}

class AnathemaRadeon : public IOService {
	OSDeclareDefaultStructors(AnathemaRadeon)
	aks_device device;
	char mode[32];
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	static void run(void *self, wait_result_t);
	static int main_trampoline(void *self);
};

OSDefineMetaClassAndStructors(AnathemaRadeon, IOService)

IOService *
AnathemaRadeon::probe(IOService *provider, SInt32 *score)
{
	if (aks_boot_arg("radeon", mode, sizeof(mode)) <= 0 || strcmp(mode, "off") == 0)
		return NULL;
	return IOService::probe(provider, score);
}

bool
AnathemaRadeon::start(IOService *provider)
{
	thread_t t;

	if (!IOService::start(provider))
		return false;
	device.pci = OSDynamicCast(IOPCIDevice, provider);
	device.workLoop = IOWorkLoop::workLoop();
	device.maps = OSArray::withCapacity(4);
	if (device.pci == NULL || device.workLoop == NULL || device.maps == NULL) {
		IOLog("AnathemaRadeon: no PCI device or work loop\n");
		return false;
	}
	device.pci->retain();
	xb_xnu_init();
	IOLog("AnathemaRadeon: radeon=%s, %02x:%02x.%x\n", mode, device.pci->getBusNumber(),
	    device.pci->getDeviceNumber(), device.pci->getFunctionNumber());
	// amdgpu's init takes seconds and may wait on the GPU: not on IOKit's matching thread
	retain();
	if (kernel_thread_start(run, this, &t) != KERN_SUCCESS) {
		release();
		return false;
	}
	thread_deallocate(t);
	registerService();
	return true;
}

int
AnathemaRadeon::main_trampoline(void *self)
{
	AnathemaRadeon *me = (AnathemaRadeon *)self;

	return xkpi_main(&me->device, me->mode);
}

void
AnathemaRadeon::run(void *self, wait_result_t)
{
	AnathemaRadeon *me = (AnathemaRadeon *)self;
	int aborted, r;

	// a contained panic (BUG, assertion, unimplemented stub) on this thread comes back here
	r = xb_guarded_call(main_trampoline, me, &aborted);
	if (aborted)
		IOLog("AnathemaRadeon: radeon=%s stopped by a contained panic (see the xkpi: PANIC line); reboot before "
		    "using the GPU\n", me->mode);
	IOLog("AnathemaRadeon: radeon=%s finished: %d\n", me->mode, r);
	me->setProperty("Result", (unsigned long long)(long long)r, 32);
	me->release();
}

// shortcut: amdgpu is not torn down at stop (the kext is in the boot collection and never unloads); the
// device stays as amdgpu left it until the next boot
void
AnathemaRadeon::stop(IOService *provider)
{
	IOService::stop(provider);
}
