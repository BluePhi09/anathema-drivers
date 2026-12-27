#!/bin/bash
# mutants_stand.sh: each rule about a PC that stood still (stand.h) taken out once; test_pci must notice every time. Called by run.sh:
# O and OBJ, its objects, CARD, RTW89_FW. They wait most of the time, so all of them run at once
cd "$(dirname "$0")/../.." || exit 1
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; n=0
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing"
one() {         # DIRECTORY, FILE, the text, what it becomes: ends as the test does, 99 if there was none
	local d=$1/AnathemaWiFi f o obj=$OBJ
	mkdir -p "$d/test"; cp -r ../shared "$1/"; cp -r include src "$d/"; cp -r test/rtw89 test/host "$d/test/"
	F=$3 T=$4 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' "$2" > "$d/$2"
	f="$F -I$d/src/rtw89/include"; o=$(basename "$2" .c)
	[ "$o" = rtw89_sta ] || { nice -n 39 clang $f -c "$d/$2" -o "$1/$o.o" && obj=${obj/"$O/$o.o"/"$1/$o.o"}; } || return 99
	nice -n 39 clang $f -DCARD_$CARD -c "$d/test/rtw89/test_pci.c" -o "$1/t.o" && nice -n 39 clang -fsanitize=address,undefined $obj "$1/t.o" -lpthread -o "$1/m" || return 99
	STAND_ONLY=1 ASAN_OPTIONS=detect_leaks=0 timeout 400 "$1/m" > "$1/log" 2>&1
}
try() {         # FILE, WHAT, the text, what it becomes
	n=$((n + 1)); local i=$n
	grep -qF -- "$3" "$1" || { echo "mutants_stand: '$3' is not in $1"; return; }
	{ mkdir "$r/$i"; one "$r/$i" "$1" "$3" "$4"; e=$?
	  if [ $e = 99 ]; then echo "does not build: $2"
	  elif [ "$i" = 1 ]; then [ $e = 0 ] && touch "$r/ok$i" || { echo "mutants_stand: the unchanged driver fails too ($e)"; grep -a FAIL "$r/$i/log" | head -3; }
	  elif grep -aqE '^FAIL (test_stand|silent)' "$r/$i/log"; then touch "$r/ok$i"; [ -z "${WHY:-}" ] || echo "$2: $(grep -a -m 1 ^FAIL "$r/$i/log")"
	  else echo "NOT caught: $2 ($e)"; fi; } &
}
S=src/rtw89/rtw89_sta.c L=src/rtw89/rtw89_lnx.c H=src/rtw89/rtw89_watch.c
try $S 'nothing' 'static bool silent_twice(void)' 'static bool silent_twice(void)'
try $L 'an answer that a stand cut off is lost' 'if (now - end < STOOD_NS)' 'if (true)'
try $L 'every wait is made twice' 'if (now - end < STOOD_NS)' 'if (false)'
try $S 'one look is enough for a silent firmware' 'now - S.silent_at >= NSEC_PER_SEC / 2' 'true'
try $S 'a silent firmware is never given up' 'now - S.silent_at >= NSEC_PER_SEC / 2' 'false'
try $H 'the stand counts as how long this firmware takes' 'W.longest = min_t(u64, max(W.longest, rtw_os_now_ns() - W.since), SILENT_NS)' 'W.longest = max(W.longest, rtw_os_now_ns() - W.since)'
wait; ok=$(ls "$r" | grep -c '^ok')
echo "rtw89 mutants_stand, RTL${CARD}E: $((ok - 1)) of $((n - 1)) caught"; [ "$ok" = "$n" ]
