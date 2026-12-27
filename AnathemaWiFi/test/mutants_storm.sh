#!/bin/bash
# mutants_storm.sh: each rule of shared/irq_storm_wifi.h, and of its use in mt76, qwx and rtw89, taken out once; test/host/storm.h (in
# test_hole, test_lost_qwx, test_storm_rtw) must notice every time. From run.sh: OBJS_MT, OBJS_QWX (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
bad=0; n=0
try() {         # mt76|qwx|rtw89, FILE, WHAT, the text, what it becomes
	grep -qF -- "$4" "$2" || { echo "mutants_storm: '$4' is not in $2"; bad=1; return; }
	F=$4 T=$5 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' "$2" > "$t/$2"
	n=$((n + 1)); local test=test_hole objs=$OBJS_MT
	[ "$1" = qwx ] && { test=test_lost_qwx; objs=$OBJS_QWX; }
	[ "$1" = rtw89 ] && { test=test_storm_rtw; objs=; }
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/$1" "$t/test/host/$test.cpp" $objs -o "$t/m" || exit 1
	ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > "$t/out" 2>&1
	grep -q "^FAIL $1, storm" "$t/out" || { echo "NOT caught ($1): $3"; bad=1; }
	cp "$2" "$t/$2"
}
H=../shared/irq_storm_wifi.h
try mt76 $H 'macOS goes on taking what the driver does not want' '	anaStormMessages(pci, false);' ';'
try mt76 $H 'interrupts put together count as one' 'count > 0 ? (uint32_t)count : 1' '1'
try mt76 $H 'work does not count' 'came > found ? came - found : 0' 'came'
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
try mt76 src/mt76/Mt76Backend.cpp 'reads the rings, then lets the card interrupt' 'storming = anaStormTick(&storm, nowMs() * 1000000, pci, irq);' 'storming = quiet; if (quiet) look(); storming = anaStormTick(&storm, nowMs() * 1000000, pci, irq); quiet = false; if (!storming) { t->setTimeoutMS(100); return; }'
try mt76 src/mt76/Mt76Backend.cpp 'what the card reports stays set after a storm' '	uint32_t found = look();' '	uint32_t found = rxPass();'
try qwx src/qwx/QwxBackend.cpp 'reads the rings, then lets the card interrupt' '	if (timer)' '	if (0)'
try qwx src/qwx/QwxBackend.cpp 'frames are no work' 'count, found, pci' 'count, 0, pci'
R=src/rtw89/rtw89_xnu.cpp
try rtw89 $R 'interrupts are not counted' 'card.polling && anaStormCount(' '0 && anaStormCount('
try rtw89 $R 'frames are no work' 'count, found, card' 'count, 0, card'
try rtw89 $R 'the rings wait' '		card.poller->setTimeoutMS(1);' ';'
try rtw89 $R 'looks as seldom as ever' 'storming ? 1 : ' ''
try rtw89 $R 'reads the rings, then lets the card interrupt' '	bool storming = anaStorm' '	work(true); bool storming = !anaStormTick(&card.storm, rtw_os_now_ns(), card.pci, card.irq); if (storming) { card.poller->setTimeoutMS(100); return; } storming = anaStorm'
try rtw89 $R 'the next driver gets no message' '	anaStormOver(&card.storm, card.pci, nullptr);' ';'
try qwx src/qwx/QwxBackend.cpp 'looks as seldom as ever' 'storm.end ? 1 : ' ''
[ $bad = 0 ] && echo "mutants_storm: $n of $n caught"
exit $bad
