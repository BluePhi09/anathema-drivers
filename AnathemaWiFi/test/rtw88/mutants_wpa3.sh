#!/bin/bash
# mutants_wpa3.sh: what is this backend's own in WPA3 and protected management frames, and the main rules of the shared code as it is
# compiled here, taken out once each; test_wpa3 must notice every time (the rest: test/mutants_wpa3_rtw89.sh). From wpa3.sh (O, F, RTW88_FW).
# (MFP_CAPABLE and SW_MGMT_TX in Realtek's files have no reader here: rtw89_sta.c seals management frames for every card. Not tested.)
# ONLY_M='some words': those with these words in their name
cd "$(dirname "$0")/../.." || exit 1
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; n=0
N="-include src/rtw88/rtw88_names.h -Isrc/rtw89/include"; Z="-include src/rtw88/rtw88_80211.h -Isrc/rtw88/include -Isrc/rtw89/include"
one() {         # DIRECTORY, FILE, WHAT, the text, what it becomes
	local d=$1 e o
	grep -qF -- "$4" "$2" || { echo "mutants_wpa3: '$4' is not in $2"; return 1; }
	mkdir -p "$d/AnathemaWiFi/o"; cp -r include src test "$d/AnathemaWiFi/"; cp -r ../shared "$d/"; cp -p "$O"/*.o "$O"/wpa3/*.o "$d/AnathemaWiFi/o/"; rm "$d/AnathemaWiFi/o/test_card.o"
	F_=$4 T=$5 perl -0777 -pe 'BEGIN { $f = $ENV{F_}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$2" > "$d/AnathemaWiFi/$2"
	(cd "$d/AnathemaWiFi" || exit 1
	case $2 in
	*Backend.cpp|*.h) sh test/host/forward.sh "$d/inc" && nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_RTW88 -I"$d/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o o/test.o ;;
	*sta.c) nice -n 39 clang $F $N -w -c test/rtw88/wpa3_card.c -o o/card.o ;;
	*) o=$(basename "$2" .c); nice -n 39 clang $F $Z -w -c "$2" -o "o/$o.o" ;;
	esac && nice -n 39 clang++ -fsanitize=address,undefined o/*.o -lpthread -Wl,--wrap=ieee80211_stop_queue -o m) > "$d/err" 2>&1 || { echo "does not build: $3"; head -3 "$d/err"; return 1; }
	STOP=1 PULL_LINK=${LINK:-} CHIP=${CHIP_:-8821c} ASAN_OPTIONS=detect_leaks=0 timeout "${LIMIT:-600}" "$d/AnathemaWiFi/m" > "$d/log" 2>&1; e=$?
	[ $e != 0 ] || { echo "NOT caught: $3"; return 1; }
	grep -q "FAIL\|ERROR: \|KIT\|kit: " "$d/log" || { echo "ends with $e without a word: $3"; return 1; }
	echo "caught: $3: $(grep -am1 'FAIL\|ERROR: \|KIT\|kit: ' "$d/log" | cut -c1-120)"
}
try() {
	case $2 in *"${ONLY_M:-}"*) ;; *) return ;; esac
	n=$((n + 1)); while [ "$(jobs -rp | wc -l)" -ge "${J:-4}" ]; do sleep 0.2; done
	{ one "$r/$n" "$@" && touch "$r/$n.ok"; rm -rf "${r:?}/$n"; } &
}
K=src/rtw88/Rtw88Backend.cpp S=src/rtw89/rtw89_sta.c L=src/rtw88/linux
try $L/rx.c 'a wrong check value counts as decrypted' ' &&
			      !pkt_stat->icv_err' ''
try $L/rx.c 'what the card left closed counts as decrypted' '!swdec && ' ''
try $L/rx.c 'nothing counts as decrypted' 'if (pkt_stat->decrypted)' 'if (false)'
try $L/tx.c 'data goes out in clear' 'sec_type = 0x03;' 'sec_type = 0;'
try $K 'the table is not asked' 'protects = k.protects;' ''
try $K 'a card without it' '"rtw8821c_fw.bin", true }, { 0xc821, "Realtek RTL8821CE Wi-Fi 5", "rtw8821c_fw.bin", true }' '"rtw8821c_fw.bin", false }, { 0xc821, "Realtek RTL8821CE Wi-Fi 5", "rtw8821c_fw.bin", false }'
try $S 'nothing sealed' 'S.pmf.on && S.pmf.keyed && anx_pmf_is_robust(s->data, s->len)' 'false'
try $S 'one packet number for all' 'anx_ccmp_mgmt_seal(S.ptk->key, (u64)atomic64_inc_return(&S.ptk->tx_pn)' 'anx_ccmp_mgmt_seal(S.ptk->key, 7'
try $S 'forged farewells are believed' 'return false;
	case ANX_PMF_ASK:' 'return false;
	case ANX_PMF_ASK:
		return true;'
try $S 'what the card could not open is believed' '(!(flag & RX_FLAG_DECRYPTED) && !anx_ccmp_mgmt_open(S.ptk->key, f, s->len))' 'false'
try $S 'old packet numbers are taken' '		if (!anx_ccmp_replay_check(&S.rx_ptk, anx_ccmp_replay_counter(f, s->len), anx_ccmp_hdr_pn(f + 24))) {' '		if (false) {'
try $S 'the management group key is not kept' 'r = anx_pmf_set_igtk(&S.pmf, kid, ipn, key, 16);' 'r = 1;'
try $S 'its questions are not answered' '		S.sa.reply = true;' ''
LINK=1 CHIP_=8723b try src/rtw88/rtw88_card.c 'a card pulled out is never noticed' 'W.failed >= COMMANDS_MIN' 'false'
wait
[ "$(ls "$r" | grep -c '\.ok$')" = $n ] && echo "mutants_wpa3: $n of $n caught" || { echo "mutants_wpa3: FAILED"; exit 1; }
