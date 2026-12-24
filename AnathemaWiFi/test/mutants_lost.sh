#!/bin/bash
# mutants_lost.sh: each rule about reports that got lost taken out once; test/host/test_lost must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_lost: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_lost.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'nobody takes lost ones back in the wait' 'takeBack(now, kTxQuietMs) : 0' '0 : 0'
try 'no frame is sent behind the last one' 'sendNull() == kWiFiOK' 'false'
try 'the empty frame is marked encrypted' 'return sendFrame(buf, 24, 24, TX_EAPOL, false' 'buf[1] |= 0x40; return sendFrame(buf, 24, 24, TX_EAPOL, true'
try 'taken back though nothing overtook it' '(int32_t)(txDoneNth[tokenSent[t].mgmt] - tokenSent[t].nth) <= 0)' 'false)'
try 'a second is all a new key gets' 'txDrained(2500, false)' 'txDrained(1000, false)'
try 'the wait for a new key is taken as done' 'return !data;' 'return true;'
try 'a lost management report is waited for' 'if (!data && (!mgmt || !mgmtToo || still >= kTxQuietMs))' 'if (!data && (!mgmt || !mgmtToo))'
[ $bad = 0 ] && echo "mutants_lost: $n of $n caught"
exit $bad
