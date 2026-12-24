// host test for metal_policy.h (Metal layer, display pipes): clang++ -std=gnu++17 -Wall -Wextra -Werror test.cpp -o /tmp/t && /tmp/t
#include "metal_policy.h"
#include <assert.h>
#include <stdio.h>

int main()
{
	// on by default with a 3D side, whatever the device; anametal=0 off; no 3D side and no arg: off, as before
	assert(anaMetalWay(false, 0, true, true) == kAnaMetalDefault);
	assert(anaMetalWay(false, 0, true, false) == kAnaMetalDefault);   // a later backend's 3D side (NVClean, Intel)
	assert(anaMetalWay(false, 0, false, true) == kAnaMetalNo3D);      // virtio-gpu without VIRGL, or anvgpu3d=0
	assert(anaMetalWay(false, 0, false, false) == kAnaMetalNo3D);     // std VGA, IONDRV: unchanged
	assert(anaMetalWay(true, 0, true, true) == kAnaMetalOff);
	assert(anaMetalWay(true, 0, false, false) == kAnaMetalOff);
	assert(anaMetalWay(true, 1, false, true) == kAnaMetalArg);        // opt-in tests on guest-side lavapipe
	assert(anaMetalWay(true, 2, true, true) == kAnaMetalArg);
	assert(anaMetalWay(true, 1, false, false) == kAnaMetalNoAccel);   // std VGA with anametal: no accelerator
	assert(anaMetalOn(kAnaMetalDefault) && anaMetalOn(kAnaMetalArg));
	assert(!anaMetalOn(kAnaMetalOff) && !anaMetalOn(kAnaMetalNo3D) && !anaMetalOn(kAnaMetalNoAccel));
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
	puts("metal policy: ok");
	return 0;
}
