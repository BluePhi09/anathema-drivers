// Whether AnathemaFB tries a display device, from its PCI id and boot-arg `anfb`. Header-only so the host test
// (test.cpp) checks the same code the kext runs.
// virtio-gpu (1af4:1050) exists only in VMs and has no other driver here, so it is taken by default and anfb=0 (any
// value without bit 0) turns it off. Everything else is a real PC's display, where taking over from the firmware
// framebuffer can cost the picture: it stays opt-in with anfb bit 0, as before. But for the Intel chip whose engine AnathemaHSW drives by
// default (intel_desk.h), and the Radeon AnathemaRadeon drives by default (radeon_desk.h): their desktops need this framebuffer.
#pragma once
#include <stdint.h>
#include "../shared/intel_desk.h"
#include "../shared/radeon_desk.h"

enum FBProbeWay {
	kFBWayDefault,   // virtio-gpu, intelDeskDefault or radeonDeskDefault, no anfb: taken
	kFBWayArg,       // anfb has bit 0: taken (the device's own probe still decides)
	kFBWayOff,       // one of those with anfb lacking bit 0: left to IONDRV
	kFBWayOptIn,     // any other device without anfb bit 0: left to IONDRV
};

static inline bool fbIsVirtioGPU(uint16_t vendor, uint16_t device) { return vendor == 0x1af4 && device == 0x1050; }

// VMware's SVGA II: only in VMs (VMware, QEMU -vga vmware, VirtualBox's VMSVGA), so taken as virtio-gpu is
static inline bool fbIsSvga(uint16_t vendor, uint16_t device) { return vendor == 0x15ad && device == 0x0405; }

// Every installation writes anfb=5 (anathema-core, kc.rs), whatever the display: on the chip that is ours by default it says nothing about
// what the user wants, and taken as given it left the firmware's timing and no cursor there
static const uint32_t kFBArgInstalled = 5, kFBIntelDesk = 1 | 32;      // 33: kANFBEnable, kANFBModes (hw.h)

// hasArg: boot-arg anfb was given; flags: its value (0 when not given)
static inline FBProbeWay fbProbeWay(uint16_t vendor, uint16_t device, bool hasArg, uint32_t flags)
{
	if (radeonDeskDefault(vendor, device) && hasArg && flags == kFBArgInstalled) return kFBWayDefault;
	if (hasArg && (flags & 1)) return kFBWayArg;
	if (!fbIsVirtioGPU(vendor, device) && !fbIsSvga(vendor, device) && !(vendor == 0x8086 && intelDeskDefault(device)) &&
	    !radeonDeskDefault(vendor, device)) return kFBWayOptIn;
	return hasArg ? kFBWayOff : kFBWayDefault;
}

static inline bool fbProbeTakes(FBProbeWay w) { return w == kFBWayDefault || w == kFBWayArg; }

// the flags the framebuffer works with, for a device that is taken
static inline uint32_t fbFlagsOf(FBProbeWay way, uint16_t vendor, uint16_t device, uint32_t flags)
{
	const bool desk = vendor == 0x8086 && intelDeskDefault(device);
	if (desk && (way == kFBWayDefault || flags == kFBArgInstalled)) return kFBIntelDesk;
	return way == kFBWayDefault ? 1 : flags;
}

// virtio-gpu's 3D side (VIRGL, contexts, blobs, the AnathemaVirtGPU user client): on when the device offers VIRGL,
// unless boot-arg anvgpu3d=0. A device without VIRGL is driven as a display only.
enum FB3DWay {
	kFB3DDefault,    // offered, no anvgpu3d: on
	kFB3DArg,        // offered, anvgpu3d other than 0: on
	kFB3DOff,        // anvgpu3d=0: display only, whatever the device offers
	kFB3DNone,       // the device offers no VIRGL: display only
};

static inline FB3DWay fb3DWay(bool hasArg, uint32_t value, bool offered)
{
	if (hasArg && value == 0) return kFB3DOff;
	if (!offered) return kFB3DNone;
	return hasArg ? kFB3DArg : kFB3DDefault;
}

static inline bool fb3DOn(FB3DWay w) { return w == kFB3DDefault || w == kFB3DArg; }
