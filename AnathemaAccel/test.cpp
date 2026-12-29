// host test for metal_policy.h (Metal layer, display pipes) and copywindow.h (the frame copy): clang++ -std=gnu++17 -Wall -Wextra -Werror test.cpp -o /tmp/t && /tmp/t
#include "metal_policy.h"
#include "copywindow.h"
#include "../../metal/runtime/onprocessor.h"
#include "../../metal/runtime/anglecard.h"
#include <assert.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>

// AnathemaMetalApps starts by itself on IOResources only: one that merely stands on a card, registered or not, keeps the family from
// finding the card's framebuffer, and WindowServer aborts (MetalApps.cpp)
static void neverOnCards()
{
	char path[1024], text[65536];
	snprintf(path, sizeof path, "%.*sInfo.plist", (int)(sizeof __FILE__ - sizeof "test.cpp"), __FILE__);
	FILE *f = fopen(path, "r");
	assert(f);
	text[fread(text, 1, sizeof text - 1, f)] = 0;
	fclose(f);
	int seen = 0;
	for (const char *c = text; (c = strstr(c, "<key>IOClass</key>")); c++) {
		const char *cls = strstr(c, "<string>"), *end = strstr(c, "</dict>");
		if (strncmp(cls, "<string>AnathemaMetalApps<", 26)) continue;
		const char *prov = strstr(c, "<key>IOProviderClass</key>");
		assert(prov && prov < end && !strncmp(strstr(prov, "<string>"), "<string>IOResources<", 20));
		seen++;
	}
	assert(seen == 1);
}

// a frame copied window by window: every row that lies in the memory once and in order, never a byte mapped past the memory's
// end, never more pages than max (and one for a start inside a page)
static void copyWindows(uint64_t off, uint32_t px, uint32_t h, uint32_t bpr, uint64_t size, uint64_t max)
{
	uint32_t y = 0;
	while (y < h) {
		const uint64_t at = off + (uint64_t)y * bpr;
		uint64_t start, len;
		const uint32_t n = anaCopyWindow(at, (uint64_t)px * 4, bpr, h - y, size, max, &start, &len);
		if (!n) break;
		assert(n <= h - y && !(start & 4095) && start <= at && at - start < 4096);
		assert(start + len == at + (uint64_t)(n - 1) * bpr + (uint64_t)px * 4 && start + len <= size);
		assert(len <= max || n == 1);
		assert(((len + 4095) >> 12) <= (max >> 12) || n == 1);
		y += n;
	}
	assert(y == h || off + (uint64_t)y * bpr + (uint64_t)px * 4 > size);
}

int main()
{
	neverOnCards();
	// WebGL on NVIDIA: only ANGLE's question whose card it is stays without an answer
	const char *angle = "/System/Library/PrivateFrameworks/ANGLE.framework/libANGLE-shared.dylib", *vendor = "_ZN2rx3mtl17GetDeviceVendorIdEPU19objcproto9MTLDevice11objc_object";
	assert(anaAngleAsksForVendor(0x10de, angle, vendor) && anaAngleAsksForVendor(0x10de, angle, nullptr) && anaAngleAsksForVendor(0x10de, "libANGLE-shared.dylib", vendor));
	assert(!anaAngleAsksForVendor(0x10de, angle, "_ZN2rx10DisplayMtl31getMetalDeviceMatchingAttributeERKN3egl12AttributeMapE"));
	assert(!anaAngleAsksForVendor(0x10de, "/System/Library/Frameworks/Metal.framework/Metal", vendor) && !anaAngleAsksForVendor(0x10de, "/libANGLE.framework/other", vendor));
	assert(!anaAngleAsksForVendor(0x10de, nullptr, vendor));
	for (uint32_t card : {0x1002u, 0x8086u, 0x1af4u, 0u}) assert(!anaAngleAsksForVendor(card, angle, vendor));
	const uint64_t MiB = 1 << 20;
	copyWindows(0, 1920, 1080, 7680, 1080ull * 7680, MiB);
	copyWindows(0, 3840, 2160, 15360, 2160ull * 15360, MiB);
	copyWindows(0, 2560, 1440, 10240 + 64, 1440ull * 10304, MiB);
	copyWindows(100, 1001, 777, 4032, 100 + 776 * 4032 + 1001 * 4, MiB);     // ends with the last pixel, not with the row
	copyWindows(0, 1920, 1080, 7680, 500 * 7680 + 5, MiB);                    // less memory than the frame says
	copyWindows(9000, 1920, 1080, 7680, 100, MiB);                            // none of it
	copyWindows(4095, 64, 40, 256, 4095 + 40 * 256, 8192);
	copyWindows(0, 1920, 8, 7680, 8 * 7680, 4096);                            // a row larger than the window
	// on by default with a 3D side, whatever the device; anametal=0 off; no 3D side and no arg: off, as before
	assert(anaMetalWay(false, 0, true, true) == kAnaMetalDefault);
	assert(anaMetalWay(false, 0, true, false) == kAnaMetalDefault);   // a later backend's 3D side (NVClean, Intel)
	assert(anaMetalWay(false, 0, false, true) == kAnaMetalApps);      // virtio-gpu without VIRGL, or anvgpu3d=0
	assert(anaMetalWay(false, 0, false, false) == kAnaMetalApps);     // std VGA, IONDRV: unchanged
	assert(anaMetalWay(true, 0, true, true) == kAnaMetalOff);
	assert(anaMetalWay(true, 0, false, false) == kAnaMetalOff);
	assert(anaMetalWay(true, 1, false, true) == kAnaMetalArg);        // opt-in tests on guest-side lavapipe
	assert(anaMetalWay(true, 2, true, true) == kAnaMetalArg);
	assert(anaMetalWay(true, 1, false, false) == kAnaMetalNoAccel);   // std VGA with anametal: no accelerator
	assert(anaAppsNamer(false, 0, false, true, true, true) == kAnaAppsDisplay);   // no card with Metal: the display's accelerator
	assert(anaAppsNamer(false, 0, false, false, true, true) == kAnaAppsDisplayNub);
	assert(anaAppsNamer(false, 0, false, false, false, true) == kAnaAppsNub);      // a display without one
	assert(anaAppsNamer(false, 1, false, true, true, true) == kAnaAppsNobody);    // a card with Metal: that alone
	assert(anaAppsNamer(true, 0, false, true, true, true) == kAnaAppsNobody);     // anametal=0 is off everywhere, 1 and 2 as before
	assert(anaAppsNamer(false, 0, true, true, true, true) == kAnaAppsNobody);     // no layer on the disk
	// nothing of ours on a card before its own accelerator has decided; at once where none will come
	assert(anaAcceleratorNamed("IOService:/AnathemaPlatform/PCI0@0/display@0/AnathemaGA") && !anaAcceleratorNamed("IOService:/x/AnathemaGA2"));
	assert(!anaAcceleratorNamed(nullptr) && !anaAcceleratorNamed("") && !anaAcceleratorNamed("AnathemaGA"));
	assert(anaAcceleratorToCome(0x248410de, true, false, false, false) && !anaAcceleratorToCome(0x248410de, true, true, false, false));
	assert(!anaAcceleratorToCome(0x248410de, false, false, false, false) && !anaAcceleratorToCome(0x3e928086, false, false, false, false));  // no driver: as fast as before
	assert(anaAcceleratorToCome(0x11111234, false, false, false, false) && anaAcceleratorToCome(0x10501af4, false, false, false, false));
	// Intel: open while AnathemaHSW reads its record; yes: until AnathemaGA has decided, the wait being over or not; no: ours may come
	assert(anaAcceleratorToCome(0x04128086, false, false, true, false) && anaAcceleratorToCome(0x04128086, false, false, true, true));
	assert(anaAcceleratorToCome(0x04128086, false, false, false, true) && !anaAcceleratorToCome(0x04128086, false, true, false, true));
	assert(!anaAcceleratorToCome(0x04128086, false, false, false, false));
	assert(anaVMware3D(0x040515ad, true, 1) && !anaVMware3D(0x040515ad, false, 1) && !anaVMware3D(0x040515ad, true, 0) && !anaVMware3D(0x040515ad, true, 2) && !anaVMware3D(0x11111234, true, 1));
	assert(!anaAcceleratorToCome(0x040515ad, false, false, false, false));   // VMware without its 3D: as before
	assert(!anaAcceleratorToCome(0x11111234, false, true, false, false) && !anaAcceleratorToCome(0x10501af4, false, true, false, false));
	// a device drawn by the processor: the programs that fail without, whatever the user added, never the desktop, nobody beside a card
	for (int n : {0, 1, 2, 4, 5, 8, 64}) {
		for (const char *app : {"Maps", "Weather", "Journal", "Games", "Preview", "FindMy", "Freeform", "Setup Assistant"}) {
			assert(anaProcessorDevice(false, false, app, false, n) == (n > 2 || strcmp(app, "Weather"))); // Weather on two was never tried
			assert(anaProcessorDevice(false, false, app, true, n)); // the user's own choice counts everywhere
			assert(!anaProcessorDevice(true, false, app, true, n) && !anaProcessorDevice(false, true, app, true, n));
		}
		for (const char *app : {"Safari", "Notes", "Map", "Maps2", "", "WindowServer"}) assert(!anaProcessorDevice(false, false, app, false, n));
		assert(anaProcessorDevice(false, false, "Blender", true, n));
	}
	// plain panels: Weather, and only where the processor draws
	assert(anaPlainPanels(true, "Weather") && !anaPlainPanels(false, "Weather") && !anaPlainPanels(true, "Maps") && !anaPlainPanels(true, ""));
	// every panel of it that captures: the cards, the edges under title bar and search field, tips. Not the one that only measures
	assert(anaPlainKind("DynamicGridView", true) == kPlainCard && anaPlainKind("DynamicGridView", false) == kPlainCard);
	assert(anaPlainKind("backgroundGroup-0x00007fb772767770", true) == kPlainEdge && anaPlainKind("backgroundGroup-0x1", false) == kPlainEdge);
	assert(anaPlainKind(nullptr, true) == kPlainOwn && anaPlainKind(nullptr, false) == kSeeThrough && anaPlainKind("", false) == kSeeThrough);
	// the small texts' light boxes come from both together, each alone is drawn right
	assert(anaLightBox("plusL", "vibrantColorMatrix"));
	assert(!anaLightBox(nullptr, "vibrantColorMatrix") && !anaLightBox("plusL", "gaussianBlur") && !anaLightBox("plusD", "vibrantColorMatrix"));
	// the icon agents draw every icon of a first login: on the processor's device the Dock came twice as late. Only if the user names them
	assert(!anaProcessorDevice(false, false, "iconservicesagent", false, 64) && anaProcessorDevice(false, false, "iconservicesagent", true, 64));
	// the video decoder's service copies its pictures itself, unless the user names it; nobody else loses the device by this
	assert(anaCopiesItself("VTDecoderXPCService", false) && !anaCopiesItself("VTDecoderXPCService", true));
	for (const char *app : {"WindowServer", "VTEncoderXPCService", "com.apple.WebKit.GPU", "Safari", ""}) assert(!anaCopiesItself(app, false));
	// only the icon agents leave, never while the driver works, and not before a minute without work
	assert(anaLeaveIn("Maps", 1e6, false) < 0 && anaLeaveIn("WindowServer", 1e6, false) < 0);
	assert(anaLeaveIn("iconservicesagent", 60, false) == 0 && anaLeaveIn("iconservicesagent", 1e6, true) == kLeaveAfter);
	assert(anaLeaveIn("iconservicesagent", 59, false) == 1 && anaLeaveIn("iconservicesagent", 0, false) == kLeaveAfter);
	for (bool alone : {false, true}) {
		assert(anaPictureEvery(0, 9, alone) < 0.04 && anaPictureEvery(10, 0.001, alone) == 0.1);
		assert(anaPictureEvery(10, 0.03, alone) == 0.3 && anaPictureEvery(10, 9, alone) == 0.5);
	}
	assert(anaPictureEvery(60, 9, false) == 0.5);                                               // Preview's slide show goes on
	assert(anaPictureEvery(60, 0.25, true) == 30 && anaPictureEvery(60, 0.0001, true) == 0.1); // Weather's sky stands still
	assert(anaMetalOn(kAnaMetalDefault) && anaMetalOn(kAnaMetalArg));
	assert(!anaMetalOn(kAnaMetalOff) && !anaMetalOn(kAnaMetalApps) && !anaMetalOn(kAnaMetalNoAccel));
	// pipes: by default wherever Metal is on the pipe's device; anaiop=0 off
	assert(anaPipesOn(true, true, false, 0) && anaPipesOn(true, true, true, 1));
	assert(!anaPipesOn(true, true, true, 0) && !anaPipesOn(false, true, true, 1) && !anaPipesOn(true, false, false, 0));
	// pipe clients: refused once pipes are no longer offered (the gate's CPU turn-off), other types untouched
	assert(anaPipeClientRefused(4, false) && !anaPipeClientRefused(4, true));
	assert(!anaPipeClientRefused(0, false) && !anaPipeClientRefused(2, false));
	// the Metal layer is looked for at the first pipe client where our pipes are on, never for other types, legacy
	// pipes or twice (a missing layer turns Metal off, which turns the pipes off: the refusal above follows)
	assert(anaPipeOpenLooksForLayer(4, true, false));
	assert(!anaPipeOpenLooksForLayer(4, true, true) && !anaPipeOpenLooksForLayer(4, false, false));
	assert(!anaPipeOpenLooksForLayer(0, true, false) && !anaPipeOpenLooksForLayer(2, true, false));
	// Intel without its 3D side: with anametal no accelerator, without it no Metal (ga_start then refuses the device)
	assert(anaMetalWay(true, 2, true, false) == kAnaMetalArg && !anaMetalOn(anaMetalWay(false, 0, false, false)));
	// only the layer of this kext's own build counts, bundle and drivers
	assert(!strcmp(kAnaMetalPlugin, "AnathemaMetal-0123456789abcdef"));
	assert(!strcmp(kAnaMetalLayerPath, "/System/Library/Extensions/AnathemaMetal-0123456789abcdef.bundle/Contents/MacOS/AnathemaMetalGate"));
	assert(!strcmp(kAnaMetalDriverDir, "/System/Library/Extensions/AnathemaMetal-0123456789abcdef.bundle/Contents/Resources/Vulkan/lib"));
	assert(!anaMetalLayerMissing(true, true));
	assert(strstr(anaMetalLayerMissing(false, true), kAnaMetalPlugin) && strstr(anaMetalLayerMissing(true, false), kAnaMetalDriverDir));
	// the switch: only the WindowServer that holds the pipes, not other programs of root's or the user's, nor before there is one
	assert(anaMetalSwitchAllowed(88, 200, 200) && anaMetalSwitchAllowed(0, 200, 200));
	assert(!anaMetalSwitchAllowed(0, 77, 200) && !anaMetalSwitchAllowed(501, 200, 200) && !anaMetalSwitchAllowed(0, 0, 0));
	assert(!anaMetalSwitchFits(0) && anaMetalSwitchFits(kAnaMetalSwitchVersion));
	// WindowServers that ended: given up after two without a frame, after three that lived shortly; a good one clears the count
	uint32_t black = anaPipeClientsFailed(0, 0, 31), brief = anaPipeClientsFailed(0, 5, 2);
	assert(!anaMetalGivenUp(black) && anaMetalGivenUp(anaPipeClientsFailed(black, 0, 31)));
	assert(!anaMetalGivenUp(anaPipeClientsFailed(brief, 5, 2)) && anaMetalGivenUp(anaPipeClientsFailed(anaPipeClientsFailed(brief, 5, 2), 5, 2)));
	assert(anaPipeClientsFailed(black, 0, 600) == 0);
	assert(anaPipeClientsFailed(black, 100, 35) == 0 && anaPipeClientsFailed(brief, 1, 20) == 0);
	puts("metal policy, copy windows: ok");
	return 0;
}
