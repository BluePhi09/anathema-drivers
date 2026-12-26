#!/bin/bash
# mutants_storm.sh: each rule of shared/irq_storm.h, and of its use in mt76 and qwx, taken out once; test/host/storm.h (in
# test_hole and test_lost_qwx) must notice every time. From run.sh: OBJS_MT, OBJS_QWX (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
bad=0; n=0
try() {         # mt76|qwx, FILE, WHAT, the text, what it becomes
	grep -qF -- "$4" "$2" || { echo "mutants_storm: '$4' is not in $2"; bad=1; return; }
	F=$4 T=$5 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' "$2" > "$t/$2"
	n=$((n + 1)); local test=test_hole objs=$OBJS_MT
	[ "$1" = qwx ] && { test=test_lost_qwx; objs=$OBJS_QWX; }
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/$1" "$t/test/host/$test.cpp" $objs -o "$t/m" || exit 1
	ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > "$t/out" 2>&1
	grep -q "^FAIL $1, storm" "$t/out" || { echo "NOT caught ($1): $3"; bad=1; }
	cp "$2" "$t/$2"
}
H=../shared/irq_storm.h
try mt76 $H 'macOS goes on taking what the driver does not want' '	anaStormMessages(pci, false);' ';'
try mt76 $H 'interrupts put together count as one' 'count > 0 ? (uint32_t)count : 1' '1'
try mt76 $H 'the count never starts anew' '	if (now - s->burstAt >= 1000000000ull) {' '	if (0) {'
try mt76 $H 'the card may use its wire' '| 0x400' '| 0'
try mt76 $H 'a card that is gone is written to' 'control == 0xffff || ' ''
try mt76 $H 'no messages after the storm' '	anaStormMessages(pci, true);' ';'
try mt76 $H 'the source stays off' '	if (irq) irq->enable();' ';'
try mt76 $H 'it never ends' 'if (s->end && now >= s->end)' 'if (0)'
for b in mt76/Mt76 qwx/Qwx; do
	try ${b%/*} src/${b}Backend.cpp 'interrupts are not counted' 'if (anaStormCount(&storm' 'if (0 && anaStormCount(&storm'
	try ${b%/*} src/${b}Backend.cpp 'the timer does not end it' 'anaStormTick(&storm' '0 && anaStormTick(&storm'
	try ${b%/*} src/${b}Backend.cpp 'the rings wait' '		poller->setTimeoutMS(1);' ';'
done
try qwx src/qwx/QwxBackend.cpp 'looks as seldom as ever' 'storm.end ? 1 : ' ''
[ $bad = 0 ] && echo "mutants_storm: $n of $n caught"
exit $bad
