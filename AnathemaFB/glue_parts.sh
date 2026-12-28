#!/bin/bash
# cuts the functions glue_test.cpp runs out of AnathemaFB.cpp, into the folder $1
set -e
cd "$(dirname "$0")"
# start(): until the framebuffer runs
sed -n '/^bool AnathemaFB::start(/,/kFBVirtio || hw.kind == kFBSvga || hw.kind == kFBBochs || hw.kind == kFBAmd) {/p' AnathemaFB.cpp | sed '$d' > "$1/fb_parts.inc"
[ -s "$1/fb_parts.inc" ] || { echo "glue_parts: no start in AnathemaFB.cpp"; exit 1; }
printf '\treturn true;\n}\n' >> "$1/fb_parts.inc"
# the first open shows a group to its accelerator
sed -n '/^IOReturn AnathemaFB::enableController()/,/^}/p' AnathemaFB.cpp | grep -q '^	showToAccelerator();' || { echo "glue_parts: enableController doesn't show the outputs to the accelerator"; exit 1; }
for f in showToAccelerator irqFilter mirrorLook flipTick pullLeft monitorBack swapLeft noMonitor probeAsk setAttributeForConnection plugSettled registerForInterruptType unregisterInterrupt getDDCBlock setCursorImage close requestProbe; do
	sed -n "/^[a-zA-Z0-9_]* AnathemaFB::$f(/,/^}/p" AnathemaFB.cpp > "$1/one.inc"
	[ -s "$1/one.inc" ] || { echo "glue_parts: no $f in AnathemaFB.cpp"; exit 1; }
	cat "$1/one.inc" >> "$1/fb_parts.inc"
done
grep 'struct IrqClient {\|typedef FBIrqClient\|IrqClient irqClient\[2\];' AnathemaFB.cpp > "$1/fb_client.inc"
[ -s "$1/fb_client.inc" ] || { echo "glue_parts: no irqClient in AnathemaFB.cpp"; exit 1; }
# who lets the machine sleep: the rule, and that both the kernel and the start-up job are told by it
grep '^	bool \(restoresPicture\|hd4600Wakes\)()' AnathemaFB.cpp > "$1/fb_sleep.inc" || { echo "glue_parts: no restoresPicture in AnathemaFB.cpp"; exit 1; }
[ "$(grep -c 'registerPowerDriver(this, restoresPicture() ? canSleep : keepsAwake, 3);\|"AnathemaSystemSleep", restoresPicture() ? kOSBooleanTrue : kOSBooleanFalse' AnathemaFB.cpp)" = 2 ] ||
	{ echo "glue_parts: the sleep rule isn't what the kernel and the start-up job are told"; exit 1; }
