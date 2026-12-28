#!/bin/bash
# Back to the stronger access point: the controller's own scan, join and link code, taken out of the source, between a made-up card
# and a made-up macOS that joins the strongest after a loss. test_back.sh FOLDER [COMPILER FLAGS]; SRC=FILE another AnxWiFiController.cpp;
# test_back.sh FOLDER mutants: with each part of the rule taken out, which it must notice. SPDX-License-Identifier: BSD-3-Clause
set -e; cd "$(dirname "$0")"; t=$1; shift; S=${SRC:-../src/AnxWiFiController.cpp} H=${HDR:-../include/anx_back_to_strong.h}
body() { awk -v f="AnxWiFiController::$1(" 'index($0, f) && !/^\t/ {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$S"; }
build() {
	{ body stopScan; body onScanDone; body backLook; body backMove; body postJoinFailure; body onLink; body lqmStart; body lqmTick
	  body reqScan; body reqScanAbort; body joinBegins; body reqAssociate; body reqLeave
	  body setStationMac; body giveStationMac; } > "$t/back.inc"
	cp "$H" "$t/anx_back_to_strong.h"
	sed -n "s/.*case kEvqFatal: \(.*\) ALOG(.*/#define FATAL \1 onLink(kLinkDown, e)/p" "$S" > "$t/fatal.inc"
	${CXX:-clang++} -std=gnu++17 -Wall -Wno-unused -Werror "$@" -I"$t" -I../include -I../../AnathemaWiFi/include test_back.cpp -o "$t/test_back"
}
if [ "$1" = mutants ]; then
	n=0 bad=0 s0=$S h0=$H; F="-g -fsanitize=address,undefined"; mkdir -p "$t/m"; t=$t/m
	build $F; "$t/test_back" || { echo "fails without a mutant"; exit 1; }
	while IFS='|' read -r what file edit; do
		n=$((n + 1)) S=$s0 H=$h0; [ $file = H ] && f=$h0 || f=$s0
		perl -0pe "$edit" "$f" > "$t/mut"; cmp -s "$f" "$t/mut" && { echo "changes nothing: $what"; bad=1; continue; }
		[ $file = H ] && H=$t/mut || S=$t/mut
		build $F > "$t/out" 2>&1 || { echo "does not build: $what"; bad=1; continue; }
		if timeout 120 "$t/test_back" > "$t/out" 2>&1; then echo "NOT caught: $what"; bad=1; else echo "caught: $what: $(grep -am1 'back: \|ERROR' "$t/out" | cut -c1-100 | grep . || echo "for no known reason, look at it")"; fi
	done <<'M'
the threshold is 5 dB higher|H|s/kWeak = -75/kWeak = -70/
the threshold is 5 dB lower|H|s/kWeak = -75/kWeak = -82/
7 dB are enough|H|s/kBetter = 12/kBetter = 7/
one look is enough|H|s/\+\+hits < 2/++hits < 1/
no pause|H|s/notBeforeMs = now \+ pause;//
both looks in one tick's time|H|s/kAgainMs = 4000/kAgainMs = 100/
the way to the new one is not shown|H|s/moved = awaiting = helping = true/moved = awaiting = true/
its channel is not added|S|s/\tback.lead\(&q, uptimeMs\(\)\);\n//
the pause never grows|H|s/pause = 2 \* pause > kPauseMaxMs[^;]*;//
the pause never shrinks again|H|s/now - movedMs >= kCalmMs/false/
one weak reading is enough|H|s/avg = \(\(readings[^;]*;/avg = 16 * rssi;/
the first reading weighs as much as all before|H|s/\(\(readings - 1\) \* avg \+ 16 \* rssi\) \/ readings/(avg ? 3 * avg + 16 * rssi : 64 * rssi) \/ 4/
other protection counts|H|s/if \(open \? [^\n]*\n\t\t\treturn;/(void)0;/
WPA3 is not known|S|s/back.wpa3 = wpa3;//
WPA2 after WPA3 failed is taken for WPA3|S|s/ && link.security != kWiFiSecWPA2PSK//
other names count|H|s/ \|\| memcmp\(r.ssid, name, nameLen\)//
a refusing one is tried again and again|H|s/else if \(memcmp\(bssid, target, 6\)\)\n\t\t\t\tleaveAlone\(target, now\);//
a network macOS does not come back to is left again|H|s/strayUntilMs = now \+ kLeftAloneMaxMs/strayUntilMs = 0/
sleep counts as not coming back|S|s/case kEvqFatal: looking = false; back.left\(\);/case kEvqFatal: looking = false;/;s/(void AnxWiFiController::stopScan\(\)\n\{\n)/$1/;s/if \(phase == kConnected\)\n\t\tback.left\(\);//
always every channel|H|s/all = !lookedAll \|\| now - allMs >= allWait/all = true/
never every channel again|H|s/all = !lookedAll \|\| now - allMs >= allWait/all = !lookedAll/
looks never get rarer|H|s/lookWait = 2 \* lookWait[^;]*;//
the switch does nothing|H|s/off \|\| !linked/!linked/;s/linked && !off/linked/
macOS hears the real reason|S|s/\t\tif \(moving && phase == kConnected\)\n\t\t\treason = 4;[^\n]*\n//
the loss is told before the card has left|S|s/\tbe->disconnect\(3\);\n\}\n/\tbe->disconnect(3); onLink(kLinkDown, 4);\n}\n/
a card that never says it left|S|s/if \(moving && uptimeMs\(\) - movingMs > 8000\)/if (false)/
only the average counts, not the last reading|H|s/ && last <= kWeak//
a scan of macOS is refused during a look|S|s/scanWaits = r == kWiFiErrBusy && looking/scanWaits = false/
a waiting scan never starts|S|s/if \(scanActive && scanWaits\) \{\n\t\t\tscanWaits = false;/if (false) {/
a waiting scan waits for ever for a lost look|S|s/\t\tif \(scanActive && scanWaits\)\n\t\t\tstopScan\(\);\n//
a lost look blocks all others|S|s/if \(iface && looking && uptimeMs\(\)/if (false && uptimeMs()/
a join gives up at a look not yet begun|S|s/i < 20 && r == kWiFiErrBusy/i < 0 \&\& r == kWiFiErrBusy/
a loss leaves the look running|S|s/\t\tif \(looking\)\n\t\t\tbe->abortScan\(\);[^\n]*\n//
a new address leaves the old link up|S|s/\t\t\tbe->disconnect\(3\);\n\t\t\}\n\t\treturn kIOReturnSuccess;/\t\t}\n\t\treturn kIOReturnSuccess;/
a join does not wait for the address|S|s/if \(int e = giveStationMac\(\)\)/if (int e = 0)/;s/if \(phase == kIdle\)\n\t\tstationMac.give\(be\);//
the scans of macOS never count|S|s/if \(back.ended\(false, uptimeMs\(\)\)\)/if (false)/
M
	[ $bad = 0 ] && echo "back: $n of $n mutants caught"; exit $bad
fi
build "$@"; "$t/test_back"
