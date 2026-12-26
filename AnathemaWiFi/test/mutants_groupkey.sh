#!/bin/bash
# mutants_groupkey.sh: each rule about a new group key taken out once; test/host/test_groupkey must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_groupkey: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_groupkey.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'the numbers are not looked at' 'known && anx_ccmp_replay_check(&rxGtk, ctr, pn)' 'known'
try 'not looked at when the chip names no key' 'known && anx_ccmp_replay_check(&rxGtk, ctr, pn)' 'known && (!keyId || anx_ccmp_replay_check(&rxGtk, ctr, pn))'
try 'a chip that names no key is not believed' '(keyId == idx || !keyId)' '(keyId == idx)'
try 'a wrong key number is believed' '(keyId == idx || !keyId)' '(keyId >= 0)'
try 'the numbers never start anew' '(had && (same || !gone))' '(had)'
try 'the same key starts anew' '(had && (same || !gone))' '(had && !gone)'
try 'anew though the old key is still there' '(had && (same || !gone))' '(had && same)'
try 'the old key stays in the chip' 'gone = removeGroupKey() == kWiFiOK;' ';'
try 'the ring is not read before' 'b->rxRing(b->rx[1]);' ';'
try 'no rest for the last frames' 'IOSleep(kGroupKeyRestMs);' ';'
try 'the same key is put in again' 'if (same && idx == gtkIdx && gtkIn)' 'if (false)'
try 'a refused key counts as put in' 'gtkIn = !r;' 'gtkIn = true;'
try 'the start number is ignored' 'uint64_t start = rsc ? anx_ccmp_pn_le(rsc) : 0;' 'uint64_t start = 0;'
try 'a new key wipes the pairwise numbers' 'anx_ccmp_replay_reset(&b->rxGtk, from);' 'anx_ccmp_replay_reset(&b->rxGtk, from); anx_ccmp_replay_reset(&b->rxPtk, 0);'
try 'frames to us alone go by the group numbers' 'anx_ccmp_replay_check(&rxPtk, ctr, pn)' 'anx_ccmp_replay_check(&rxGtk, ctr, pn)'
[ $bad = 0 ] && echo "mutants_groupkey: $n of $n caught"
exit $bad
