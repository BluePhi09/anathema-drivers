// host test for probe_policy.h (display and 3D): clang++ -std=gnu++17 -Wall -Wextra -Werror test.cpp -o /tmp/t && /tmp/t
#include "probe_policy.h"
#include <assert.h>
#include <stdio.h>

int main()
{
	const uint16_t virtio[2] = {0x1af4, 0x1050};
	const uint16_t others[][2] = {{0x8086, 0x3e92}, {0x1234, 0x1111}, {0x10de, 0x2d04}, {0x1af4, 0x1041}};
	// virtio-gpu without the boot-arg: taken; anfb=0 (or any value without bit 0) turns it off
	assert(fbProbeWay(virtio[0], virtio[1], false, 0) == kFBWayDefault);
	assert(fbProbeWay(virtio[0], virtio[1], true, 0) == kFBWayOff);
	assert(fbProbeWay(virtio[0], virtio[1], true, 4) == kFBWayOff);
	assert(fbProbeWay(virtio[0], virtio[1], true, 5) == kFBWayArg);
	// real displays stay opt-in: nothing changes for them without anfb bit 0
	for (const auto &d : others) {
		assert(fbProbeWay(d[0], d[1], false, 0) == kFBWayOptIn);
		assert(fbProbeWay(d[0], d[1], true, 0) == kFBWayOptIn);
		assert(fbProbeWay(d[0], d[1], true, 2) == kFBWayOptIn);
		assert(fbProbeWay(d[0], d[1], true, 1) == kFBWayArg);
		assert(fbProbeWay(d[0], d[1], true, 5) == kFBWayArg);
	}
	assert(fbProbeTakes(kFBWayDefault) && fbProbeTakes(kFBWayArg));
	assert(!fbProbeTakes(kFBWayOff) && !fbProbeTakes(kFBWayOptIn));
	// virtio-gpu 3D: on where offered unless anvgpu3d=0; never where the device has no VIRGL
	assert(fb3DWay(false, 0, true) == kFB3DDefault);
	assert(fb3DWay(true, 1, true) == kFB3DArg);
	assert(fb3DWay(true, 0, true) == kFB3DOff);
	assert(fb3DWay(true, 0, false) == kFB3DOff);
	assert(fb3DWay(false, 0, false) == kFB3DNone);
	assert(fb3DWay(true, 1, false) == kFB3DNone);
	assert(fb3DOn(kFB3DDefault) && fb3DOn(kFB3DArg) && !fb3DOn(kFB3DOff) && !fb3DOn(kFB3DNone));
	puts("probe policy: ok");
	return 0;
}
