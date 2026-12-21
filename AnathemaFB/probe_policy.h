// Whether AnathemaFB tries a display device, from its PCI id and boot-arg `anfb`. Header-only so the host test
// (test.cpp) checks the same code the kext runs.
// virtio-gpu (1af4:1050) exists only in VMs and has no other driver here, so it is taken by default and anfb=0 (any
// value without bit 0) turns it off. Everything else is a real PC's display, where taking over from the firmware
// framebuffer can cost the picture: it stays opt-in with anfb bit 0, as before.
#pragma once
#include <stdint.h>

enum FBProbeWay {
	kFBWayDefault,   // virtio-gpu, no anfb: taken
	kFBWayArg,       // anfb has bit 0: taken (the device's own probe still decides)
	kFBWayOff,       // virtio-gpu with anfb lacking bit 0: left to IONDRV
	kFBWayOptIn,     // any other device without anfb bit 0: left to IONDRV
};

static inline bool fbIsVirtioGPU(uint16_t vendor, uint16_t device) { return vendor == 0x1af4 && device == 0x1050; }

// hasArg: boot-arg anfb was given; flags: its value (0 when not given)
static inline FBProbeWay fbProbeWay(uint16_t vendor, uint16_t device, bool hasArg, uint32_t flags)
{
	if (hasArg && (flags & 1)) return kFBWayArg;
	if (!fbIsVirtioGPU(vendor, device)) return kFBWayOptIn;
	return hasArg ? kFBWayOff : kFBWayDefault;
}

static inline bool fbProbeTakes(FBProbeWay w) { return w == kFBWayDefault || w == kFBWayArg; }
