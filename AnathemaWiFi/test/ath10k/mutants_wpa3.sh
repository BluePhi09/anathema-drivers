#!/bin/bash
# mutants_wpa3.sh: what is this driver's own in WPA3 and protected management frames, and the main rules of the shared code as it is compiled
# here, taken out once each; test_wpa3 must notice every time. From wpa3.sh (O, S). ONLY_M='some words': those with these words in their name
cd "$(dirname "$0")/../.." || exit 1
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; n=0
one() {         # DIRECTORY, FILE, WHAT, the text, what it becomes
	local d=$1 e b
	grep -qF -- "${4%%$'\n'*}" "$2" || { echo "mutants_wpa3: '$4' is not in $2"; return 1; }
	mkdir -p "$d/AnathemaWiFi/o"; cp -r include src test "$d/AnathemaWiFi/"; cp -r ../shared "$d/"
	cp -p "$O"/san/*.o "$d/AnathemaWiFi/o/"; rm "$d/AnathemaWiFi/o/test_card.o"; cp -p "$O"/wpa3/*.o "$d/AnathemaWiFi/o/"
	F_=$4 T=$5 perl -0777 -pe 'BEGIN { $f = $ENV{F_}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$2" > "$d/AnathemaWiFi/$2"
	! cmp -s "$2" "$d/AnathemaWiFi/$2" || { echo "mutants_wpa3: nothing changed: $3"; return 1; }
	(cd "$d/AnathemaWiFi" || exit 1
	b=$(basename "$2" .c)
	case $2 in
	*Backend.cpp) sh test/host/forward.sh "$d/inc" && nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_ATH10K -I"$d/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o o/test.o ;;
	*sta.c) nice -n 39 clang $S -include src/ath10k/ath10k_names.h -Isrc/rtw89/include -c test/ath10k/wpa3_card.c -o o/wpa3_card.o ;;
	*) nice -n 39 clang $S -include src/ath10k/ath10k_80211.h -Isrc/ath10k/include -Isrc/rtw89/include -Isrc/ath10k/athk/ath10k -c "$2" -o "o/$b.o" ;;
	esac && nice -n 39 clang++ -fsanitize=address,undefined o/*.o -lpthread -o m) > "$d/err" 2>&1 || { echo "does not build: $3"; head -3 "$d/err"; return 1; }
	STOP=1 CARD=6174 ATH10K_FW="$O/fw" ASAN_OPTIONS=detect_leaks=0:handle_abort=1 timeout -s ABRT "${LIMIT:-900}" "$d/AnathemaWiFi/m" > "$d/log" 2>&1; e=$?
	[ $e != 0 ] || { echo "NOT caught: $3"; return 1; }
	grep -q "FAIL\|ERROR: \|KIT\|kit: " "$d/log" || { echo "ends with $e without a word: $3"; return 1; }
	[ $e != 124 ] || { echo "hangs, not counted: $3"; return 1; }
	echo "caught: $3: $(grep -am1 'FAIL\|ERROR: \|KIT\|kit: ' "$d/log" | cut -c1-120)"
}
try() {
	case $2 in *"${ONLY_M:-}"*) ;; *) return ;; esac
	n=$((n + 1)); while [ "$(jobs -rp | wc -l)" -ge "${J:-4}" ]; do sleep 0.2; done
	{ one "$r/$n" "$@" && touch "$r/$n.ok"; rm -rf "${r:?}/$n"; } &
}
K=src/ath10k/Ath10kBackend.cpp C=src/ath10k/ath10k_card.c W=src/ath10k/athk/ath10k/wmi.c M=src/ath10k/athk/ath10k/mac.c S_=src/rtw89/rtw89_sta.c
try $K 'the firmware is never asked' '		firmwareKnown();' ''
try $C 'the firmware says no' 'test_bit(ATH10K_FW_FEATURE_MFP_SUPPORT, ar->normal_mode_fw.fw_file.fw_features)' 'false'
try $W 'a wrong code counts as decrypted' '!(rx_status & WMI_RX_STATUS_ERR_MIC) && ' ''
try $M 'the firmware is not told about the protection' 'arg->peer_flags |= ar->wmi.peer_flags->pmf;' ';'
try $S_ 'the driver is not told about the protection' 'S.sta->mfp = true;' ''
try $S_ 'sealed twice' 'if (RTW_CARD_SEALS_MGMT) {' 'if (false) {'
try $S_ 'sent in clear' 'S.pmf.on && S.pmf.keyed && anx_pmf_is_robust(s->data, s->len)' 'false'
try $S_ 'no packet number' 'anx_ccmp_mgmt_number((u64)atomic64_inc_return(&S.ptk->tx_pn), s->data, 24 + len);' 's->data[1] |= 0x40;'
try $S_ 'one packet number for all' 'anx_ccmp_mgmt_number((u64)atomic64_inc_return(&S.ptk->tx_pn), ' 'anx_ccmp_mgmt_number(7, '
try $S_ 'what could not be opened is believed' '(!(flag & RX_FLAG_DECRYPTED) && !anx_ccmp_mgmt_open(S.ptk->key, f, s->len))' 'false'
try $S_ 'old packet numbers are taken' '		if (!anx_ccmp_replay_check(&S.rx_ptk, anx_ccmp_replay_counter(f, s->len), anx_ccmp_hdr_pn(f + 24))) {' '		if (false) {'
try $S_ 'forged farewells are believed' 'return false;
	case ANX_PMF_ASK:' 'return false;
	case ANX_PMF_ASK:
		return true;'
try $S_ 'the management group key is not kept' 'r = anx_pmf_set_igtk(&S.pmf, kid, ipn, key, 16);' 'r = 1;'
try $S_ 'its questions are not answered' '		S.sa.reply = true;' ''
wait
[ "$(ls "$r" | grep -c '\.ok$')" = $n ] && echo "mutants_wpa3: $n of $n caught" || { echo "mutants_wpa3: FAILED"; exit 1; }
