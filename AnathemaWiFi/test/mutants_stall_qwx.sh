#!/bin/bash
# mutants_stall_qwx.sh: each rule about a machine that stood still taken out once; test/host/test_stall_qwx.cpp (station code) or .c (the watchdog) must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers), NOINC (the folder with the empty libkern.h)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
bad=0; n=0
try() {         # FILE, WHAT, the text, what it becomes
	B=src/qwx/$1; shift
	grep -qF -- "$2" $B || { echo "mutants_stall_qwx: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	if [ $B = src/qwx/qwx_xnu.c ]; then
		clang -std=gnu11 -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections -I"$NOINC" -I"$t/src/qwx" \
		    "$t/test/host/test_stall_qwx.c" -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/m"
	else
		clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/qwx" "$t/test/host/test_stall_qwx.cpp" $OBJS -o "$t/m"
	fi || { echo "does not build: $1"; bad=1; cp $B "$t/$B"; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 100 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
	cp $B "$t/$B"
}
try QwxBackend.cpp 'no nap is ever long' 'return t > kStandMs ? t : 0;' 'return 0;'
try QwxBackend.cpp 'a command is not waited for again' 'if (nowNs() - since > ns + kStandMs * 1000000) {' 'if (false) {'
try QwxBackend.cpp 'an event is not waited for again' 'if (again || (events & mask) || nowMs() - start <= ms + kStandMs)' 'if (true)'
try QwxBackend.cpp 'a silent card is waited for twice' 'nowMs() - start <= ms + kStandMs' 'false'
try QwxBackend.cpp 'a new key gets no time after a stand' 'start += stood;' ';'
try QwxBackend.cpp 'nor its last report' 'moved += stood;' ';'
try QwxBackend.cpp 'a flush gets no time after a stand' 'nowMs() - stood;' 'nowMs();'
try qwx_xnu.c 'the watchdog counts the stand' 'sc->sc_tx_done_at += now - sc->sc_looked_at;' ''
try qwx_xnu.c 'every look starts the time anew' 'now - sc->sc_looked_at > 1000' '1'
try qwx_xnu.c 'overtaken frames are taken back at once' 'sc->sc_tx_look_at = now + 1000;		/* (nor' '/* (nor'
try QwxBackend.cpp 'a start does not ask whether the firmware failed' 'if (!r && qwx_card_is_dead(card)) {' 'if (false) {'
try QwxBackend.cpp 'up only when the news may be gone' 'up = true;                      /*' 'unlock(); up = true; lock(); /*'
[ $bad = 0 ] && echo "mutants_stall_qwx: $n of $n caught"
exit $bad
