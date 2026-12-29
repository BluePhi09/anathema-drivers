#!/bin/bash
# unset.sh for the cards driven by C code (rtw89, rtw88, ath9k, ath10k): each one's own made-up card, built with MemorySanitizer and looked at in
# all that it fetches (test/host/unset.h). RTW89_FW, RTW88_FW, ATH10K_FW=directories with their firmware, as for the run.sh of each; without one
# that card is left out and the script says so. ONLY="ath10k": some of them. NO_MUTANTS=1: without taking the cures out again. NICE=0 on a busy PC: some checks count seconds
cd "$(dirname "$0")/.." || exit 1
t=$(mktemp -d) || exit 1
trap 'rm -rf "$t"' EXIT
M="-O1 -g -w -fsanitize=memory -fsanitize-recover=memory -fsanitize-memory-track-origins"
echo 'int main(void) { return 0; }' > "$t/x.c"
clang $M "$t/x.c" -o "$t/x" 2>/dev/null && "$t/x" || { echo "unset_c.sh: SKIPPED, this clang has no MemorySanitizer"; exit 0; }
S=src/rtw89 bad=0
build() { # build TREE CARD: OUT/t
	local O=$t/$2 D N Z f L=; mkdir -p "$O"; : > "$O/list"
	add() { echo "nice -n 39 clang -DRTW_HOST_MMIO -std=gnu11 $M -fno-strict-aliasing -fno-omit-frame-pointer -c $1 $2 -o $O/$(basename $2 .c).o" >> "$O/list"; }
	cd "$1" || return 1
	case $2 in
	rtw89?) D="-I$S/include -DCARD_8852${2#rtw89}"
		for f in util cam efuse regd sar ps chan ser core mac80211 mac phy fw coex pci rtw8852{C,CE,C_rfk,C_rfk_table,C_table,A,AE,A_rfk,A_rfk_table,A_table}; do add "$D" $S/linux/${f,,}.c; done
		for f in $S/rtw89_{lnx,acpi,watch}.c test/rtw89/{os_host,test_pci}.c; do add "$D" $f; done ;;
	rtw88) N="-include src/rtw88/rtw88_names.h -I$S/include" Z="-include src/rtw88/rtw88_80211.h -Isrc/rtw88/include -I$S/include"
		for f in src/rtw88/linux/*.c src/rtw88/rtw88_card.c; do add "$Z" $f; done; add "$Z -DRTW88_EXTRA_C" src/rtw88/rtw88_mac.c
		for f in $S/rtw89_lnx.c test/rtw89/os_host.c test/rtw88/test_card.c; do add "$N" $f; done; L=-Wl,--wrap=ieee80211_stop_queue ;;
	ath10k) D="-include src/ath10k/ath10k_80211.h -Isrc/ath10k/include -I$S/include -Isrc/ath10k/athk/ath10k" N="-I$S/include -include src/ath10k/ath10k_names.h"
		for f in core pci ce bmi hw htc htt htt_rx htt_tx txrx wmi wmi-tlv mac p2p swap; do add "$D" src/ath10k/athk/ath10k/$f.c; done
		for f in src/ath10k/athk/regd.c src/ath10k/ath10k_{os,card}.c test/ath10k/card.c; do add "$D" $f; done; add "$D -DATH10K_EXTRA_C" src/ath10k/ath10k_mac.c
		for f in $S/rtw89_lnx.c test/rtw89/os_host.c test/ath10k/test_card.c; do add "$N" $f; done ;;
	ath9k) D="-Isrc/ath9k/hal -Isrc/ath9k/hal/ar9300 -Isrc/ath9k" N="-include src/ath9k/ath9k_names.h -I$S/include"
		for f in $(ls src/ath9k/hal/ah.c src/ath9k/hal/ah_regdomain.c src/ath9k/hal/ar9300/*.c src/ath9k/ath9k_hal_glue.c | grep -v '_sim.c\|tx99\|raw_adc\|txbf\|_mci.c\|_aic.c\|spectral\|_radar.c\|_paprd.c'); do add "$D" $f; done
		for f in $S/rtw89_lnx.c test/rtw89/os_host.c src/ath9k/ath9k_{drv,rate}.c test/ath9k/test_card.c; do add "$N" $f; done ;;
	esac
	for f in crypto/{aes,ccmp,cmac,sha2} wpa/pmf; do add "-Isrc/crypto" src/$f.c; done # the glue seals management frames itself
	add "" test/host/unset.c
	xargs -P "${J:-6}" -I% sh -c '% || exit 255' < "$O/list" && nice -n 39 clang $M "$O"/*.o $L -lpthread -o "$O/t"; }
one() { # one CARD VARIANT; exit code 0: every byte written, the card content
	MSAN_OPTIONS=halt_on_error=0:exitcode=0 RTW89_FW=$RTW89_FW RTW88_FW=$RTW88_FW ATH10K_FW=$t/fw CHIP=$2 CARD=$2 timeout 1200 nice -n ${NICE:-39} "$t/$1/t" > "$t/out" 2>/dev/null; local r=$?
	grep -a "UNSET\|unset:\|^FAIL\|checks" "$t/out"; return $r; }
mkdir -p "$t/fw" "$t/m/AnathemaWiFi"
[ -z "$ATH10K_FW" ] || for f in "$ATH10K_FW"/*.bin; do n=$(basename "$f" | tr '[:upper:]_' '[:lower:]-'); ln -sf "$(realpath "$f")" "$t/fw/$n"; done
mutant() { # mutant CARD VARIANT FILE SED
	local r; [ -z "$NO_MUTANTS" ] || return 0
	[ -d "$t/m/AnathemaWiFi/src" ] || { ln -s "$PWD/../shared" "$t/m/shared"; cp -R src test "$t/m/AnathemaWiFi/"; }
	sed -i "$4" "$t/m/AnathemaWiFi/$3"; cmp -s "$3" "$t/m/AnathemaWiFi/$3" && { echo "unset_c.sh: '$4' changes nothing in $3"; bad=1; return; }
	(build "$t/m/AnathemaWiFi" $1) && one $1 $2 > "$t/said"; r=$?; cp "$3" "$t/m/AnathemaWiFi/$3"
	[ $r != 0 ] && grep -q ^UNSET "$t/said" && echo "caught: $3: $4" || { echo "unset_c.sh: NOT caught ($r): $3: $4"; bad=1; }; }
for c in ${ONLY:-ath9k ath10k rtw88 rtw89C rtw89A}; do
	case $c in rtw89?) fw=$RTW89_FW v=-;; rtw88) fw=$RTW88_FW v="8821c 8822b 8822c 8723d 8723b";; ath10k) fw=$ATH10K_FW v="6174 6174old 6164 9377";; *) fw=none v=-;; esac
	[ -n "$fw" ] || { echo "unset_c.sh: $c NOT TESTED, no firmware given"; continue; }
	(build . $c) || { echo "unset_c.sh: $c does not build"; bad=1; continue; }
	for x in $v; do one $c $x || bad=1; done
	case $c in
	ath10k)	mutant ath10k 6174 src/ath10k/athk/ath10k/htc.c '/memset(skb->data, 0, size);/d'
		mutant ath10k 6174old src/ath10k/athk/ath10k/htt_tx.c '/^	ath10k_htt_tx_clear_tail(/d' ;;
	rtw88)	mutant rtw88 8822c src/rtw88/linux/fw.c 's/skb_put_zero(skb_new, n)/skb_put(skb_new, n)/'
		mutant rtw88 8822c src/rtw88/linux/tx.c '/memset(skb->data, 0, sizeof(struct ieee80211_hdr_3addr));/d' ;;
	esac
done
exit $bad
