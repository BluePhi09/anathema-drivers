// host test for probe_policy.h (display and 3D): clang++ -std=gnu++17 -Wall -Wextra -Werror test.cpp -o /tmp/t && /tmp/t
#include "probe_policy.h"
#include "refresh_pace.h"
#include <assert.h>
#include <stdio.h>

static void paceTest()
{
	// a picture that changes all the time, 4.4 ms for a whole 1920x1080 frame: with 33 ms of sleep after each it was
	// 26.7 pictures a second
	FBRefreshPace p = {};
	uint64_t at = 0;
	int looks = 0;
	for (; at < 1000000; looks++) at += 4400 + p.sleepUS(true, 4400);
	assert(looks >= 59 && looks <= 61);
	for (int i = 0; i < 29; i++) assert(p.sleepUS(false, 1000) == 15667);   // still for a moment only
	assert(p.sleepUS(false, 1000) == 32000);                               // half a second: 30 looks a second
	assert(p.sleepUS(true, 1000) == 15667);                                // and fast again at once
	assert(p.sleepUS(true, 12000) == 12000);                               // slow memory: at most half of the time
	assert(p.sleepUS(true, 40000) == 40000);
}

int main()
{
	paceTest();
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
