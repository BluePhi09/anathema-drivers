#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
typedef uint64_t IOPMDriverAssertionID;         // RootDomain.h in this SDK uses these without declaring them
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/pci/IOPCIBridge.h>
#include <pexpert/pexpert.h>
#include "hw.h"
#include "panel_light.h"
#include "../AnathemaPlatform/panel_call.h"

class AnathemaPanelPWM : public IOService {
	OSDeclareDefaultStructors(AnathemaPanelPWM)
public:
	IOLock *lock;
	PanelPWM pwm;
	bool open;               // the registers may be touched
	bool taken;              // AnathemaPlatform uses it
	bool lit;

	void free() override
	{
		if (lock) IOLockFree(lock);
		IOService::free();
	}
	IOReturn callPlatformFunction(const char *name, bool wait, void *a, void *b, void *c, void *d) override
	{
		if (!name || strcmp(name, kPanelLightCall)) return IOService::callPlatformFunction(name, wait, a, b, c, d);
		const uint32_t level = (uint32_t)(uintptr_t)b;
		uint32_t *out = (uint32_t *)c;
		IOReturn r = kIOReturnUnsupported;
		IOLockLock(lock);
		if (!open) r = kIOReturnNotAttached;
		else switch ((uintptr_t)a) {
		case kPanelLightTake:
			taken = lit = true;
			r = kIOReturnSuccess;
			break;
		case kPanelLightSet:
			if (!taken) break;
			lit = level != kPanelLightOff;
			if (lit) pwm.level = level > PanelPWM::LEVELS ? (uint32_t)PanelPWM::LEVELS : level;
			r = pwm.show(lit) ? kIOReturnSuccess : kIOReturnNotResponding;
			break;
		case kPanelLightGet: {
			bool others = false;
			if (!out) { r = kIOReturnBadArgument; break; }
			// the firmware has set it itself: that is the level from now on
			if (!pwm.look(out, &others)) { r = kIOReturnNotResponding; break; }
			if (others && lit) pwm.level = *out;
			else if (lit) *out = pwm.level;
			r = kIOReturnSuccess;
			break; }
		}
		IOLockUnlock(lock);
		return r;
	}
	// macOS turns it off again itself if it wants it off: better lit for a moment than dark for good
	void again()
	{
		IOLockLock(lock);
		if (open && taken) { lit = true; if (!pwm.show(true)) IOLog("AnathemaFB: panel light: the registers don't answer\n"); }
		IOLockUnlock(lock);
	}
	void close()
	{
		IOLockLock(lock);
		if (open) pwm.giveBack();       // writes only if show() has
		open = false;
		IOLockUnlock(lock);
	}
};
OSDefineMetaClassAndStructors(AnathemaPanelPWM, IOService)

AnathemaPanelPWM *panelLightStart(IOService *on, FBHW *h, const PanelIO &io)
{
	uint32_t wanted = 1;
	PE_parse_boot_argn("anlight", &wanted, sizeof(wanted));
	if (!wanted || h->trans != 3 || h->pci->getBusNumber()) return nullptr;        // 3: the panel's own transcoder (eDP)
	IOPCIBridge *bus = OSDynamicCast(IOPCIBridge, h->pci->getProvider());
	if (!bus) return nullptr;
	IOPCIAddressSpace lpc;
	lpc.bits = 31u << 11;                                                          // 00:1f.0
	const uint32_t pch = bus->configRead32(lpc, 0);
	AnathemaPanelPWM *l = OSTypeAlloc(AnathemaPanelPWM);
	if (!l || !l->init() || !(l->lock = IOLockAlloc())) { OSSafeReleaseNULL(l); return nullptr; }
	if (const char *why = l->pwm.take(io, h->kind == kFBIntelHSW, pch)) {
		IOLog("AnathemaFB: panel light: left alone, %s (chipset %08x)\n", why, pch);
		l->release();
		return nullptr;
	}
	IOLog("AnathemaFB: panel light: duty %u of %u, chipset %08x\n", l->pwm.firmware, l->pwm.period, pch);
	l->open = true;
	l->setProperty("AnathemaPanelAdapter", (uint64_t)h->pci->getDeviceNumber() << 16 | h->pci->getFunctionNumber(), 32);
	if (!l->attach(on)) { l->release(); return nullptr; }
	// synchronous: the service "backlight" must have its name before anybody opens the framebuffer
	l->registerService(kIOServiceSynchronous);
	return l;
}

void panelLightAgain(AnathemaPanelPWM *l) { if (l) l->again(); }

void panelLightStop(AnathemaPanelPWM *&l)
{
	if (!l) return;
	l->close();
	l->terminate(kIOServiceRequired | kIOServiceSynchronous);
	l->release();
	l = nullptr;
}
