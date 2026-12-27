#!/bin/bash
# mutants_lost.sh: each rule about lost release reports and slow links taken out once; test_sending must notice every time
# (or test_radio, for the rules about a new start).
# Called by run.sh: O and OBJ, its objects, CARD, RTW89_FW
cd "$(dirname "$0")/../.." || exit 1
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; d=$r/AnathemaWiFi; bad=0; n=0
mkdir -p "$d/test"; cp -r ../shared "$r/"; cp -r include src "$d/"; cp -r test/rtw89 test/host "$d/test/"; sh "$d/test/host/forward.sh" "$d/inc"
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -I$d/src/rtw89/include"
try() {         # FILE, WHAT, the text, what it becomes, [the test: sending or radio]
	local t=${5:-sending} c=sending_card; [ $t = sending ] || c=sleeping_card
	grep -qF -- "$3" "$1" || { echo "mutants_lost: '$3' is not in $1"; bad=1; return; }
	F=$3 T=$4 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' "$1" > "$d/$1"
	n=$((n + 1))
	nice -n 39 clang $F -DCARD_$CARD -c "$d/test/rtw89/$c.c" -o "$d/card.o" &&
	nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_$CARD -I"$O" -I"$d/inc" -I"$d/src/iwl" -c "$d/test/rtw89/test_$t.cpp" -o "$d/t.o" &&
	nice -n 39 clang++ -fsanitize=address,undefined $OBJ "$O/bss_params.o" "$d/card.o" "$d/t.o" -lpthread -o "$d/m" ||
	    { echo "does not build: $2"; bad=1; }
	! KEYS=50 ASAN_OPTIONS=detect_leaks=0 timeout 200 "$d/m" > /dev/null 2>&1 || { echo "NOT caught: $2"; bad=1; }
	cp "$1" "$d/$1"
}
S=src/rtw89/rtw89_sta.c; B=src/rtw89/Rtw89Backend.cpp
# nothing taken out: it must pass, or whatever fails below proves nothing
try $S 'nothing' 'static bool leave(int reason)' 'static bool leave(int reason)' > "$r/control"
grep -q '^NOT caught: nothing$' "$r/control" && n=0 bad=0 || { echo "mutants_lost: the unchanged driver fails too"; exit 1; }
if [ $CARD = 8852A ]; then		# this card's own: it leaves the CCMP header to the driver. (The rest is the same code for both cards)
	try $S 'no CCMP header' 'if (key && key->flags & IEEE80211_KEY_FLAG_GENERATE_IV)' 'if (false)'
	try $S 'the CCMP header without its bit' '0x20 | key->keyidx << 6' 'key->keyidx << 6'
	[ $bad = 0 ] && echo "rtw89 mutants_lost, RTL8852AE: $n of $n caught"
	exit $bad
fi
try $S 'lost reports are waited for' '++S.wait.idle >= SETTLE / 10' 'false'
try $S 'the card is not asked' '!rtw_tx_idle(S.hw)' 'false'
try $S 'nothing is thrown away on leaving' '(card_drop(), !card_empty())' 'true'
try $B 'nothing is thrown away for a new key' '(rtw_sta_drop(), txDrained(500))' 'false'
try $B 'half a second is all a new key gets' 'txDrained(2000)' 'txDrained(300)'
try $B 'what stays counts as gone' '(rtw_sta_drop(), txDrained(500))' '(txDrained(500), true)'
try $S 'full rings stay full' 'if (++S.look.idle < 2)' 'if (true)'
try $S 'a card that keeps its frames goes on' 'S.look.still == STUCK + 3' 'false'
try $S 'the queue gets as long as it likes' 'S.in_flight >= S.meter.limit' 'false'
try $S 'nobody goes on once there is room' 'if (S.capped && S.in_flight < S.meter.limit && !S.stopped)' 'if (false)'
try $S 'what waits goes out under the old key' 'S.changing = S.joined;' ''
try $B 'a new start waits for the end of a scan' 'if (!got && rightAgain())' 'if (false)' radio
try $B 'a new start whenever the driver wants one' '|| !deaf.restartRight(nowMs())' '' radio
[ $bad = 0 ] && echo "rtw89 mutants_lost: $n of $n caught"
exit $bad
