#!/bin/bash
# mutants_wpa3.sh: what is this driver's own in WPA3 and protected management frames, and the main rules of the shared code as it is compiled
# here, taken out once each; test_wpa3 must notice every time (the rest: test/mutants_wpa3_rtw89.sh). From wpa3.sh (O, F).
# ONLY_M='some words': those with these words in their name
cd "$(dirname "$0")/../.." || exit 1
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; n=0
H="-O1 -g -std=gnu11 -w -fno-strict-aliasing -fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function -I src/ath9k/hal -I src/ath9k/hal/ar9300 -I src/ath9k"
one() {         # DIRECTORY, FILE, WHAT, the text, what it becomes
	local d=$1 e b
	grep -qF -- "${4%%$'\n'*}" "$2" || { echo "mutants_wpa3: '$4' is not in $2"; return 1; }
	mkdir -p "$d/AnathemaWiFi/o"; cp -r include src test "$d/AnathemaWiFi/"; cp -r ../shared "$d/"
	cp -p "$O"/hal/*.o "$O"/card/*.o "$d/AnathemaWiFi/o/"; cp -p "$O"/wpa3/*.o "$d/AnathemaWiFi/o/"; rm "$d/AnathemaWiFi/o/test_card.o"
	F_=$4 T=$5 perl -0777 -pe 'BEGIN { $f = $ENV{F_}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$2" > "$d/AnathemaWiFi/$2"
	! cmp -s "$2" "$d/AnathemaWiFi/$2" || { echo "mutants_wpa3: nothing changed: $3"; return 1; }
	(cd "$d/AnathemaWiFi" || exit 1
	b=$(basename "$2" .c)
	case $2 in
	*Backend.cpp) sh test/host/forward.sh "$d/inc" && nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_ATH9K -I"$d/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o o/test.o ;;
	*sta.c) nice -n 39 clang $F -Isrc/ath9k -c src/ath9k/ath9k_drv.c -o o/ath9k_drv.o && nice -n 39 clang $F -c test/ath9k/wpa3_card.c -o o/card.o ;;
	*ath9k_drv.c) nice -n 39 clang $F -Isrc/ath9k -c "$2" -o o/ath9k_drv.o ;;
	*) nice -n 39 clang $H -c "$2" -o "o/$b.o" ;;
	esac && nice -n 39 clang++ -fsanitize=address,undefined o/*.o -lpthread -o m) > "$d/err" 2>&1 || { echo "does not build: $3"; head -3 "$d/err"; return 1; }
	STOP=1 CHIP=${CHIP_:-AR9485} ASAN_OPTIONS=detect_leaks=0 timeout "${LIMIT:-600}" "$d/AnathemaWiFi/m" > "$d/log" 2>&1; e=$?
	[ $e != 0 ] || { echo "NOT caught: $3"; return 1; }
	grep -q "FAIL\|ERROR: \|KIT\|kit: " "$d/log" || { echo "ends with $e without a word: $3"; return 1; }
	echo "caught: $3: $(grep -am1 'FAIL\|ERROR: \|KIT\|kit: ' "$d/log" | cut -c1-120)"
}
try() {
	case $2 in *"${ONLY_M:-}"*) ;; *) return ;; esac
	n=$((n + 1)); while [ "$(jobs -rp | wc -l)" -ge "${J:-4}" ]; do sleep 0.2; done
	{ one "$r/$n" "$@" && touch "$r/$n.ok"; rm -rf "${r:?}/$n"; } &
}
K=src/ath9k/Ath9kBackend.cpp D=src/ath9k/ath9k_drv.c S=src/rtw89/rtw89_sta.c
try src/ath9k/ath9k_hal_glue.c 'the card tries its cipher on management frames' 'cfg.ath_hal_mfp_support = HAL_MFP_PASSTHRU;' ''
try src/ath9k/hal/ar9300/ar9300_recv_ds.c 'a frame the card does not call good keeps its key' 'if ((rxs->rs_status & ~HAL_RXERR_KEYMISS) == 0) {' 'if (0) {'
try $D 'sealed management frames are not sent' ' && !ieee80211_is_mgmt(fc)) ||' ') ||'
try $D 'management frames count as decrypted' 'if (ieee80211_is_data(h->frame_control) && ieee80211_has_protected(h->frame_control) && r->key != 0xff && !r->key_miss)' 'if (ieee80211_has_protected(h->frame_control))'
try $D 'nothing counts as decrypted' 'st->flag |= RX_FLAG_DECRYPTED;' ';'
try $K 'the table is not asked' 'protects = k.protects;' ''
try $K 'a card without it' '{ 0x0032, "Atheros AR9485 Wi-Fi 4", 0x18000, true }' '{ 0x0032, "Atheros AR9485 Wi-Fi 4", 0x18000, false }'
try $S 'nothing sealed' 'S.pmf.on && S.pmf.keyed && anx_pmf_is_robust(s->data, s->len)' 'false'
try $S 'one packet number for all' 'anx_ccmp_mgmt_seal(S.ptk->key, (u64)atomic64_inc_return(&S.ptk->tx_pn)' 'anx_ccmp_mgmt_seal(S.ptk->key, 7'
try $S 'forged farewells are believed' 'return false;
	case ANX_PMF_ASK:' 'return false;
	case ANX_PMF_ASK:
		return true;'
try $S 'what could not be opened is believed' '(!(flag & RX_FLAG_DECRYPTED) && !anx_ccmp_mgmt_open(S.ptk->key, f, s->len))' 'false'
try $S 'old packet numbers are taken' '		if (!anx_ccmp_replay_check(&S.rx_ptk, anx_ccmp_replay_counter(f, s->len), anx_ccmp_hdr_pn(f + 24))) {' '		if (false) {'
try $S 'the management group key is not kept' 'r = anx_pmf_set_igtk(&S.pmf, kid, ipn, key, 16);' 'r = 1;'
try $S 'its questions are not answered' '		S.sa.reply = true;' ''
wait
[ "$(ls "$r" | grep -c '\.ok$')" = $n ] && echo "mutants_wpa3: $n of $n caught" || { echo "mutants_wpa3: FAILED"; exit 1; }
