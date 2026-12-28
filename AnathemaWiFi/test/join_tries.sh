#!/bin/bash
# join_tries.sh: test_join_tries.cpp on every maker's driver, then with each part of the rule taken out, which it must notice.
# SRC=folder of another AnathemaWiFi: its sources instead of ours, no mutants. ONLY="INTEL MEDIATEK": these drivers only
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi; S=${SRC:-.}; bad=0; n=0
mkdir -p "$t/test" "$d/o"; cp -r "$S/include" "$S/src" "$t/"; cp -r test/host "$t/test/"; cp -r "$S/../shared" "$d/"; cp -r "$S/../portable" "$d/" 2>/dev/null
sh "$t/test/host/forward.sh" "$d/inc"
# the two calls below which the made-up card sits can't be replaced from outside: in this copy they can
sed -i 's/^\tint mcu(uint32_t cmd, const void/\tvirtual int mcu(uint32_t cmd, const void/; s/^\tint sendMgmt(uint8_t fc0, const uint8_t \*body, uint32_t len);/\tvirtual&/; s/^\tvirtual\tint/\tvirtual int/' "$t/src/mt76/Mt76Backend.cpp"
[ "$(cmp -l "$S/src/mt76/Mt76Backend.cpp" "$t/src/mt76/Mt76Backend.cpp" 2>/dev/null | wc -l)" -gt 0 ] && [ "$(grep -c '^	virtual int \(mcu\|sendMgmt\)(' "$t/src/mt76/Mt76Backend.cpp")" = 2 ] || { echo "join_tries: the MediaTek seam is not where it was"; exit 1; }
sed -i 's/IwlGen1Backend final/IwlGen1Backend/' "$t/src/iwl/gen1/IwlGen1.inc"
F="-w -g -O1 -fsanitize=address,undefined"
for f in src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c src/iwl/{fw,iwl_devices,bss_params,amrr}.c src/iwl/gen3/pnvm.c; do clang $F -Isrc/crypto -Isrc/iwl -c $f -o "$d/o/$(basename $f).o" || exit 1; done
for f in src/mt76/mt76_fw.c src/mt76/mt76_air.c; do clang $F -c $f -o "$d/o/m-$(basename $f).o" || exit 1; done
# what Rtw89Backend asks the chip's part besides the join: nothing here calls it with an answer that matters
for f in rtw_os_firmware rtw_os_lock rtw_os_unlock rtw_sta_{channel_rule,get,info,poll,probe,protect,radio_off,remove,scan,scan_abort,set_key,set_mgmt_key,start,start_anew,stop,tx}; do echo "long $f(void) { return 0; }"; done > "$d/rest.c"
clang -w -c "$d/rest.c" -o "$d/o/rest.o" || exit 1
one() {         # DRIVER -> the program's own result; 9: does not build
	local o="$d/o/*.c.o" i=iwl; case $1 in MEDIATEK) i=mt76;; QUALCOMM) i=qwx;; REALTEK) i=rtw89;; esac
	[ $1 = MEDIATEK ] || o=$(ls "$d"/o/[!m]*.o)
	clang++ -std=gnu++17 $F -fno-access-control -D$1 -I"$d/inc" -I"$t/src/crypto" -I"$t/src/$i" -I"$t/src/iwl" "$t/test/host/test_join_tries.cpp" $o -o "$d/$1" || return 9
	ASAN_OPTIONS=detect_leaks=0 timeout 300 "$d/$1" > "$d/$1.txt" 2>&1
}
A=${ONLY:-INTEL INTEL1 MEDIATEK QUALCOMM REALTEK}
for c in $A; do echo "== $c"; one $c || { [ -s "$d/$c.txt" ] || echo "$c: nothing ran"; bad=1; }; cat "$d/$c.txt" 2>/dev/null; done
[ -n "$SRC" ] || [ $bad = 1 ] && exit $bad
mut() {         # DRIVERS, FILE, WHAT, the text, what it becomes
	local c r; cp src/$2 "$d/was"; cp "$t/src/$2" "$d/seam"
	grep -qF -- "$4" "$t/src/$2" || { echo "join_tries: '$4' is not in $2"; bad=1; return; }
	F_=$4 T_=$5 perl -0pi -e '$f = $ENV{F_}; $t = $ENV{T_}; s/\Q$f\E/$t/g' "$t/src/$2"
	for c in $1; do n=$((n + 1)); one $c 2>/dev/null; r=$?; [ $r != 9 ] || { echo "does not build: $c, $3"; bad=1; }; [ $r != 0 ] || { echo "NOT caught: $c, $3"; bad=1; }; done
	cp "$d/seam" "$t/src/$2"
}
mut "$A" mlme/join_tries.h 'five tries' 'kJoinTries = 6' 'kJoinTries = 5'
mut "$A" mlme/join_tries.h 'waits too long' 'kJoinAnswerMs = 400' 'kJoinAnswerMs = 700'
mut "INTEL INTEL1 MEDIATEK" mlme/join_tries.h 'the stay is never renewed' 'return now - since + kJoinAnswerMs > stayMs;' 'return false;'
for x in iwl/IwlBackend:INTEL mt76/Mt76Backend:MEDIATEK qwx/QwxBackend:QUALCOMM rtw89/Rtw89Backend:REALTEK; do f=${x%:*}.cpp c=${x#*:}
	mut $c $f 'a leave waits' 'req == REQ_JOIN || req == REQ_DISCONNECT' 'req == REQ_JOIN'
	mut $c $f 'another join waits' 'req == REQ_JOIN || req == REQ_DISCONNECT' 'req == REQ_DISCONNECT'
	mut $c $f 'a scan ends it' 'req == REQ_JOIN || req == REQ_DISCONNECT' 'req != REQ_NONE'
	mut $c $f 'switching off waits' 'return r || !up' 'return r || false'
	mut $c $f 'a called off join forgets the network' 'if (!ok && joinCancelled())' 'if (false)'
done
mut REALTEK rtw89/Rtw89Backend.cpp 'a WPA3 network is asked' 'if (!psk)' 'if (false)'
mut REALTEK rtw89/Rtw89Backend.cpp 'a count is believed' 'if (4 * k > l - o)' 'if (false)'
mut REALTEK wpa/wpa3_join.h 'a WPA3 network is asked all the same' 'if (r < 0) {' 'if (false) {'
mut REALTEK rtw89/Rtw89Backend.cpp 'the stronger one though it wants WPA3' '|| less > 0 ||' '||'
mut REALTEK rtw89/Rtw89Backend.cpp 'WPA2 beside WPA3 is refused too' '(sec & kWiFiSecWPA3SAE) && !(sec & kWiFiSecWPA2PSK)' '(sec & kWiFiSecWPA3SAE)'
mut REALTEK rtw89/Rtw89Backend.cpp 'WPA3 alone is the last choice for WPA3 too' '!best || p.security == kWiFiSecWPA3SAE ? 0' '!best ? 0'
[ $bad = 0 ] && echo "join_tries: $n of $n mutants caught"
exit $bad
