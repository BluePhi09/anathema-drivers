// Whether the Metal layer is offered on an accelerator, and whether its display pipes are on, from the boot-args
// anametal and anaiop and whether the device has a working 3D side. Header-only so the host test (test.cpp) checks
// the same code the kexts run; AnathemaGA (plugin, pipes) and AnathemaFB (WindowServer's accelerated state) both
// decide with it, so they never disagree.
// Owner decision 2026-12-21: no boot-args needed. Where a driver has published a working 3D side (kAnaGPU3DKey on
// a service under the device's PCI node: AnathemaVirtGPU with VIRGL and contexts today; NVClean or the Intel
// backend can publish the same later), Metal is on by default. anametal=0 turns it off, anametal=1 (opt-in apps
// only) and anametal=2 (every process) stay for tests and the lite profile. Whether the Vulkan device behind that
// 3D side is hardware or the host's CPU (lavapipe) is not visible here; the gate (tools/m27/metal/runtime/gate.m)
// checks that in user space and turns every process away on a CPU device, but for the programs on its list.
#pragma once
#include <stdint.h>
#include <string.h>
#include "metal_switch.h"

// the registry property (OSBoolean true) a 3D service sets for this policy
#define kAnaGPU3DKey "AnathemaGPU3D"
// on the PCI device of a GPU without outputs whose driver runs it for GPU work only (NVClean's NVCleanRender)
#define kAnaRenderKey "AnathemaRender"
// on the PCI device of a card whose framebuffer shows the pipes' pictures: the pipes are on by default too (NVClean)
#define kAnaPipesKey "AnathemaPipes"

// on the PCI device of an Intel GPU whose engine runs (AnathemaHSW): an accelerator with display pipes may be tried there
#define kAnaIntelKey "AnathemaIntelGPU"

// VMware's display, and the boot argument that turns its 3D on (AnathemaFB/svga3d.cpp: only 1 does)
#define kAnaVMwarePCI 0x040515adu
#define kAnaVMwareArg "ansvga3d"
static inline bool anaVMware3D(uint32_t pciID, bool hasArg, uint32_t value) { return pciID == kAnaVMwarePCI && hasArg && value == 1; }

enum AnaMetalWay {
	kAnaMetalDefault,  // no anametal, the device has a 3D side: on
	kAnaMetalArg,      // anametal other than 0 on a device that can take it: on
	kAnaMetalOff,      // anametal=0: off
	kAnaMetalApps,     // no anametal, no 3D side: the desktop in software, the layer named for the programs that can't do without Metal
	kAnaMetalNoAccel,  // anametal given for a device with neither virtio-gpu nor a 3D side: no accelerator at all
};

// hasArg: anametal was given; value: its value; has3D: a 3D service under this device; virtio: the device is
// virtio-gpu (where anametal worked before the 3D check, and the Metal layer can still run on guest-side lavapipe)
static inline AnaMetalWay anaMetalWay(bool hasArg, uint32_t value, bool has3D, bool virtio)
{
	if (hasArg && value == 0) return kAnaMetalOff;
	if (hasArg) return virtio || has3D ? kAnaMetalArg : kAnaMetalNoAccel;
	return has3D ? kAnaMetalDefault : kAnaMetalApps;
}

// for the desktop and everything else; with kAnaMetalApps the display stays exactly as without Metal (no pipes, no accelerated state)
static inline bool anaMetalOn(AnaMetalWay w) { return w == kAnaMetalDefault || w == kAnaMetalArg; }

// The display pipes (WindowServer composites with Metal and presents through them): wherever Metal is on and the
// pipe is implemented, which is AnathemaFB's virtio-gpu scanout only (pipeDevice). anaiop=0 turns them off
// (WindowServer then composites in software, apps keep Metal).
static inline bool anaPipesOn(bool metalOn, bool pipeDevice, bool hasArg, uint32_t value)
{
	return metalOn && pipeDevice && !(hasArg && value == 0);
}

// Who names the layer for programs where no card has Metal (MetalApps.cpp): the display's own accelerator, because programs ask for the
// device of the display they are on (Maps drew nothing without), else a small one of ours on the display's PCI device (the
// firmware's picture: AnathemaGA only knows virtio-gpu, std VGA and cards with Metal), else a service without a display. Never beside a card
// with Metal: that would be a second device. Not with anametal: 0 is off everywhere, 1 and 2 stay the tests they were.
enum AnaAppsNamer { kAnaAppsNobody, kAnaAppsDisplay, kAnaAppsDisplayNub, kAnaAppsNub };
static inline AnaAppsNamer anaAppsNamer(bool hasArg, uint32_t cardsWithMetal, bool layerMissing, bool display, bool displayNub, bool nub)
{
	if (hasArg || cardsWithMetal || layerMissing) return kAnaAppsNobody;
	return display ? kAnaAppsDisplay : displayNub ? kAnaAppsDisplayNub : nub ? kAnaAppsNub : kAnaAppsNobody;
}

// Is this card's own accelerator (AnathemaGA) still to come? Until it has decided about the card, no service of MetalApps.cpp is registered there:
// macOS pairs a card with ONE accelerator, and the first one there wins. With ours in front of AnathemaGA's on an NVIDIA card, CoreDisplay
// found "no display pipes", WindowServer got a Metal device all the same, drew half by the card and half in software, and aborted after 25 s
// without a picture (RTX 3070, 2026-12-24). std VGA and virtio-gpu always get an AnathemaGA (its personalities); other cards when their
// framebuffer names it (IOAccelTypes, set by NVClean before it is published).
// An Intel GPU's framebuffer names it only once AnathemaHSW has read on the disk how the last start went, long after it was published. Until
// then "AnathemaIntelWait" is true on the device (shared/intel_desk.h), and it is there before the framebuffer. A yes sets kAnaIntelKey,
// before the wait is over: AnathemaGA matches that and decides. A no sets nothing, and AnathemaGA never comes.
// decided: AnathemaGA's start on this card is over, whatever came of it. When it never says so, nothing of ours appears there: software for all.
static inline bool anaAcceleratorNamed(const char *types)       // "IOService:/.../display@0/AnathemaGA"
{
	static const char end[] = "/AnathemaGA";
	const size_t n = types ? strlen(types) : 0, m = sizeof end - 1;
	return n >= m && !strcmp(types + n - m, end);
}
static inline bool anaAcceleratorToCome(uint32_t pciID, bool named, bool decided, bool intelWaits, bool intelKey)
{
	return !decided && (named || intelWaits || intelKey || pciID == 0x11111234 || pciID == 0x10501af4);
}
// a PC without any display has nobody to say so: the service without one is named when no display has come by then
#define kAnaAppsNoDisplaySeconds 30

static inline const char *anaMetalWhy(AnaMetalWay w)
{
	switch (w) {
	case kAnaMetalDefault: return "on by default: the device has a 3D side (anametal=0 turns it off)";
	case kAnaMetalArg: return "on by boot-arg anametal";
	case kAnaMetalOff: return "off by anametal=0";
	case kAnaMetalApps: return "off for the desktop: the device has no 3D side";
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
// The layer is of one build with this kext or it is not used. Both names below end in the mark of the sources
// (tools/m27/metal/mark.sh, given by build.sh), so a kext and a layer of two builds don't find each other: an update that brings only
// one of them, or an older boot partition, ends in software drawing and not in a black screen. An older pair may stay beside
// a newer one.
#ifndef ANA_METAL_MARK
#error "ANA_METAL_MARK is missing: tools/m27/metal/mark.sh prints it"
#endif
static_assert(sizeof ANA_METAL_MARK == 17, "the mark is 16 hex digits");
#define kAnaMetalPlugin "AnathemaMetal-" ANA_METAL_MARK
#define kAnaMetalLayerPath "/System/Library/Extensions/" kAnaMetalPlugin ".bundle/Contents/MacOS/AnathemaMetalGate"
// in the bundle: sandboxed programs may not read /Library/Anathema (the layer's runtime/drivers.h says the same place)
#define kAnaMetalDriverDir "/System/Library/Extensions/" kAnaMetalPlugin ".bundle/Contents/Resources/Vulkan/lib"
// Why Metal must go off, or null when both parts of the layer are there.
static inline const char *anaMetalLayerMissing(bool bundle, bool drivers)
{
	if (!bundle) return "Metal: the layer of this build (" kAnaMetalPlugin ".bundle) is not installed";
	if (!drivers) return "Metal: the drivers of this build (" kAnaMetalDriverDir ") are not installed";
	return nullptr;
}
// whether this user client open is the one to look for the layer at: a pipe client where our pipes are on (not the
// legacy pipes of std VGA or IONDRV, which CoreDisplay does not use), once per accelerator
static inline bool anaPipeOpenLooksForLayer(uint32_t type, bool pipesOnNow, bool lookedAlready)
{
	return type == 4 && pipesOnNow && !lookedAlready;
}
