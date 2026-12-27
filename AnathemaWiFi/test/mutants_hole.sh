#!/bin/bash
# mutants_hole.sh: each rule about a receive place skipped by the card taken out once; test/host/test_hole must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_hole: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_hole.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'nobody looks' '		rxHole(r);' '		;'
try 'the place is not given back' '	d[r.tail].ctrl = MT_PREP(MT_DMA_CTL_SD_LEN0, kRxBuf);' ';'
try 'the rest of a packet passes for a new one' '	r.skip = true;' ';'
try 'no wait for a late word' 'if (nowMs() - r.holeSince < 200)' 'if (0)'
try 'an odd index is believed' 'if (at >= r.n || at == r.tail' 'if (at == r.tail'
try 'an idle ring is skipped' 'if (at >= r.n || at == r.tail' 'if (at >= r.n'
try 'the card is not told of the room' '	wr(r.reg + 8, (r.tail + r.n - 1) % r.n);' ';'
try 'a lost interrupt: the rings are read, the cause stays' '	uint32_t found = look();' '	uint32_t found = rxPass();'
try 'the cause is cleared, the enable not written again' '		wr(MT_WFDMA0_HOST_INT_ENA, irqMask);' '		;'
try 'after a lost interrupt the next look is far away' '			pollSoon = 200;' '			;'
try 'the quick looks never end' '		pollSoon--;' '		;'
try 'given up for dead after 0.1 s' 'pollOnly >= 200)' 'pollOnly >= 20)'
[ $bad = 0 ] && echo "mutants_hole: $n of $n caught"
exit $bad
