#!/bin/bash
# mutants_start.sh: each rule about a firmware that fails during a start, and each check for memory, taken out once; the start test must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_start: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_start_mt76.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 100 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'nobody asks whether it failed' 'up = !fwDied;' 'up = true;'
try 'the news is not kept' 'fwDied = true;' ';'
try 'the next start still sees it' '	fwDied = false;' ''
try 'a started card does not hear it' 'events |= EV_FW_ERROR;' ';'
try 'asked first, up later' 'up = !fwDied;' 'r = fwDied; IOLockUnlock(evLock); IOLockLock(evLock); up = !r;'
try 'a lock that is not there' 'if (!mcuLock || !evLock || !txLock || !pnLock || !remapLock)' 'if (false)'
try 'no work loop' 'if (!wl)' 'if (false)'
try 'no timer' 'if (!poller || ' 'if ('
[ $bad = 0 ] && echo "mutants_start: $n of $n caught"
exit $bad
