// Whether the Metal layer is offered on an accelerator, and whether its display pipes are on, from the boot-args
// anametal and anaiop and whether the device has a working 3D side. Header-only so the host test (test.cpp) checks
// the same code the kexts run; AnathemaGA (plugin, pipes) and AnathemaFB (WindowServer's accelerated state) both
// decide with it, so they never disagree.
// Owner decision 2026-12-21: no boot-args needed. Where a driver has published a working 3D side (kAnaGPU3DKey on
// a service under the device's PCI node: AnathemaVirtGPU with VIRGL and contexts today; NVClean or the Intel
// backend can publish the same later), Metal is on by default. anametal=0 turns it off, anametal=1 (opt-in apps
// only) and anametal=2 (every process) stay for tests and the lite profile. Whether the Vulkan device behind that
// 3D side is hardware or the host's CPU (lavapipe) is not visible here; the gate (tools/m27/metal/runtime/gate.m)
// checks that in user space and turns every process away on a CPU device.
#pragma once
#include <stdint.h>
#include "metal_switch.h"

// the registry property (OSBoolean true) a 3D service sets for this policy
#define kAnaGPU3DKey "AnathemaGPU3D"
// on the PCI device of a GPU without outputs whose driver runs it for GPU work only (NVClean's NVCleanRender)
#define kAnaRenderKey "AnathemaRender"

enum AnaMetalWay {
	kAnaMetalDefault,  // no anametal, the device has a 3D side: on
	kAnaMetalArg,      // anametal other than 0 on a device that can take it: on
	kAnaMetalOff,      // anametal=0: off
	kAnaMetalNo3D,     // no anametal, no 3D side: off (as before)
	kAnaMetalNoAccel,  // anametal given for a device with neither virtio-gpu nor a 3D side: no accelerator at all
};

// hasArg: anametal was given; value: its value; has3D: a 3D service under this device; virtio: the device is
// virtio-gpu (where anametal worked before the 3D check, and the Metal layer can still run on guest-side lavapipe)
static inline AnaMetalWay anaMetalWay(bool hasArg, uint32_t value, bool has3D, bool virtio)
{
	if (hasArg && value == 0) return kAnaMetalOff;
	if (hasArg) return virtio || has3D ? kAnaMetalArg : kAnaMetalNoAccel;
	return has3D ? kAnaMetalDefault : kAnaMetalNo3D;
}

static inline bool anaMetalOn(AnaMetalWay w) { return w == kAnaMetalDefault || w == kAnaMetalArg; }

// The display pipes (WindowServer composites with Metal and presents through them): wherever Metal is on and the
// pipe is implemented, which is AnathemaFB's virtio-gpu scanout only (pipeDevice). anaiop=0 turns them off
// (WindowServer then composites in software, apps keep Metal).
static inline bool anaPipesOn(bool metalOn, bool pipeDevice, bool hasArg, uint32_t value)
{
	return metalOn && pipeDevice && !(hasArg && value == 0);
}

static inline const char *anaMetalWhy(AnaMetalWay w)
{
	switch (w) {
	case kAnaMetalDefault: return "on by default: the device has a 3D side (anametal=0 turns it off)";
	case kAnaMetalArg: return "on by boot-arg anametal";
	case kAnaMetalOff: return "off by anametal=0";
	case kAnaMetalNo3D: return "off: the device has no 3D side";
	case kAnaMetalNoAccel: return "anametal given, but the device is neither virtio-gpu nor has a 3D side: no accelerator";
	}
	return "?";
}

// Display-pipe user clients (type 4) are opened only where pipes are offered now. The family checks the accelerator's
// config byte, set once at start; after the gate turned Metal off (kAnaMetalOffKey) a pipe made at start is still
// there, and a WindowServer that opened it while the software compositor draws shows nothing. So a new client is
// refused here too, as where pipes were never offered (kIOReturnUnsupported): CoreDisplay then finds no pipes and
// draws to the framebuffer.
static inline bool anaPipeClientRefused(uint32_t type, bool pipesOffered) { return type == 4 && !pipesOffered; }

// Where the Metal layer is installed: Metal loads the plugin AnathemaGA names (MetalPluginName) from here, and its gate
// is the only code of ours in WindowServer. Installs that do not carry it (the installer's, a pipeline build without
// tools/m27/metal) still get Metal and pipes on by default from a 3D side; CoreDisplay then opens the pipes, finds no
// Metal device, and nothing in user space turns them off: the screen stays dark. So the first pipe client is the
// kernel's cue to look for the layer (the root volume is mounted by then, at start it is not), and without it Metal and
// pipes go off as on a CPU Vulkan device, before WindowServer holds a pipe (no restart needed).
// The file's name is part of the agreement between bundle and kext (metal_switch.h): it was AnathemaMetal in the layers that took
// Vulkan drivers from anywhere and could not turn the pipes off. A kext and a bundle from the two sides of that change don't
// find each other, so an update that brings only one of them ends in software drawing and not in a black screen.
#define kAnaMetalLayerPath "/System/Library/Extensions/AnathemaMetal.bundle/Contents/MacOS/AnathemaMetalGate"
#define kAnaMetalOldLayerPath "/System/Library/Extensions/AnathemaMetal.bundle/Contents/MacOS/AnathemaMetal"
// whether this user client open is the one to look for the layer at: a pipe client where our pipes are on (not the
// legacy pipes of std VGA or IONDRV, which CoreDisplay does not use), once per accelerator
static inline bool anaPipeOpenLooksForLayer(uint32_t type, bool pipesOnNow, bool lookedAlready)
{
	return type == 4 && pipesOnNow && !lookedAlready;
}
