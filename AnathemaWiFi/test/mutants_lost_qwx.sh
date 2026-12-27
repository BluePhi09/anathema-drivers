#!/bin/bash
# mutants_lost_qwx.sh: the same as mutants_lost.sh for the Qualcomm driver; test/host/test_lost_qwx (WHICH=reserve: test_reserve_qwx) must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/qwx/QwxBackend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_lost_qwx: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/qwx" "$t/test/host/test_${WHICH:-lost}_qwx.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'a frame that stays is not thrown away' '(txDrained(2000) || txEmpty())' 'txDrained(2000)'
try 'a second is all a new key gets' 'txDrained(2000)' 'txDrained(1000)'
try 'leaving with frames in the card' '!txDrained(1000) && !txEmpty()' 'false'
try 'leaving with a lost report starts it anew' '!txDrained(1000) && !txEmpty()' '!txDrained(1000)'
try 'nothing is thrown away' 'int r = qwx_card_tx_flush(card);' 'int r = 0;'
try 'taken back though the empty frame was not reported' 'sent && all == old &&' 'sent &&'
try 'what the watchdog took back is forgotten' 'return !doubt;' 'return true;'
try 'the empty frame is sent once' 'i < 3; i++' 'i < 1; i++'
WHICH=reserve
try 'the memory goes with the kext' 'leaveReserve(true);' ';'
try 'not left again when the card has gone' 'leaveReserve(!loose || pci->isInactive());' 'leaveReserve(false);'
try 'left though a card may write to it' 'leaveReserve(!loose || pci->isInactive());' ';'
try 'a card that is gone counts as one that may write' ' || pci->isInactive()' ''
try 'anything under that name is taken' 'OSSafeReleaseNULL(o);' ';'
[ $bad = 0 ] && echo "mutants_lost_qwx: $n of $n caught"
exit $bad
