#!/bin/bash
# mutants_stall.sh: each rule about a machine that stood still taken out once; test/host/test_stall must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_stall: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_stall.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'a stand counts as silence' 'stood += now - from;' ';'
try 'a stand counts for ever' 'stoodFor = beacon;' 'stoodFor = beacon; if (0)'
try 'time before the last beacon counts as well' 'due > beacon ? due : beacon;' '0;'
try 'an access point that is gone is never missed' 'silence() > kBeaconLossMs) {' 'false) {'
try 'the wait after a stand is not repeated' 'if (!still || again || (events & mask))' 'if (true)'
try 'the watchdog looks at once' 'if (nowMs() - stoodUntil >= 1000)' 'if (true)'
try 'the watchdog never looks' 'if (nowMs() - stoodUntil >= 1000)' 'if (false)'
try 'the firmware is believed after a stand' 'const uint64_t heard = silence();' 'const uint64_t heard = nowMs() - lastBeaconMs;'
try 'the firmware is always believed' 'heard > kBeaconLossMs / 2;' 'true;'
try 'the firmware is never believed' '(got & EV_BEACON_LOSS) &&' 'false &&'
try 'a new key gets no time after a stand' 'nowMs() - now > kStandMs && !again' 'false'
[ $bad = 0 ] && echo "mutants_stall: $n of $n caught"
exit $bad
