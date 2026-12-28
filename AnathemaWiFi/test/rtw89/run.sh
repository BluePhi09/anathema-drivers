#!/bin/bash
# host tests of the Realtek driver, for the RTL8852CE and the RTL8852AE. RTW89_FW=directory with linux-firmware's
# rtw89/rtw8852c_fw-2.bin and rtw8852a_fw-1.bin (unpacked): without a chip's file only our helpers are tested. O=directory for the
# objects (kept, so that a second run is quick)
cd "$(dirname "$0")/../.." || exit 1
. test/red.sh; trap 'red_end test/rtw89/run.sh; exit $?' EXIT
R=src/rtw89; O=${O:-$(mktemp -d)}; mkdir -p "$O"
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer -I$R/include
 -Wall -Wno-pointer-sign -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-const-variable -Wno-address-of-packed-member
 -Wno-gnu-variable-sized-type-not-at-end -Wno-missing-braces -Wno-initializer-overrides"
OBJ=$O/os_host.o; FW=${RTW89_FW:-}; unset RTW89_FW
for f in util cam efuse regd sar ps chan ser core mac80211 mac phy fw coex pci rtw8852{c,ce,c_rfk,c_rfk_table,c_table,a,ae,a_rfk,a_rfk_table,a_table}; do
	[ "$O/$f.o" -nt $R/linux/$f.c ] && [ "$O/$f.o" -nt $R/rtw89_os.h ] && [ "$O/$f.o" -nt $R/rtw89_80211.h ] || nice -n 39 clang $F -c $R/linux/$f.c -o "$O/$f.o"
	OBJ="$OBJ $O/$f.o"
done
for f in crypto/{sha1,hmac,aes,ccmp,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31} wpa/{wpa,sae,pmf}; do
	nice -n 39 clang -g -w -fsanitize=address,undefined -Iinclude -Isrc/crypto -c src/$f.c -o "$O/wpa_${f##*/}.o"; OBJ="$OBJ $O/wpa_${f##*/}.o"; done
for f in rtw89_lnx rtw89_acpi rtw89_watch; do nice -n 39 clang $F -c $R/$f.c -o "$O/$f.o"; OBJ="$OBJ $O/$f.o"; done
nice -n 39 clang -g -fsanitize=address -c test/rtw89/os_host.c -o "$O/os_host.o"
nice -n 39 clang -g -c test/host/unset.c -o "$O/unset.o"; OBJ="$OBJ $O/unset.o"
sh test/host/forward.sh "$O/inc"
bash ../AnxWiFi80211/test/test_iface_stop.sh "$O"
bash ../AnxWiFi80211/test/test_unload.sh "$O"
nice -n 39 clang -g -O1 -w -fsanitize=address,undefined -c src/iwl/bss_params.c -o "$O/bss_params.o"
export ASAN_OPTIONS=detect_leaks=0
# the list of cards, against Realtek's tables and the Info.plists
nice -n 39 clang $F -c $R/rtw89_sta.c -o "$O/sta.o"
nice -n 39 clang $F -c test/rtw89/test_cards.c -o "$O/test.o"
nice -n 39 clang -fsanitize=address,undefined $OBJ "$O/sta.o" "$O/test.o" -lpthread -o "$O/test_cards"
"$O/test_cards"
# what a card can say that cannot be: indexes, lengths and counts (a card that is gone reads as all ones)
nice -n 39 clang $F -I$R/linux -c test/rtw89/test_bounds.c -o "$O/test.o"
nice -n 39 clang -fsanitize=address,undefined ${OBJ/"$O/pci.o"/} "$O/sta.o" "$O/test.o" -lpthread -o "$O/test_bounds"
"$O/test_bounds"
# the RTL8852A's fuse bank is chosen only from an answer that can be right
nice -n 39 clang $F -I$R/linux -c test/rtw89/test_fuse.c -o "$O/test.o"
nice -n 39 clang -fsanitize=address,undefined ${OBJ/"$O/efuse.o"/} "$O/sta.o" "$O/test.o" -lpthread -o "$O/test_fuse"
"$O/test_fuse"
nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -I"$O/inc" test/rtw89/test_select.cpp -lpthread -o "$O/test_select"
"$O/test_select"
for card in 8852C 8852A; do
	echo "RTL${card}E:"; D=-DCARD_$card; fw=
	for f in ${FW:+"$FW/rtw${card,,}_fw"-*.bin}; do [ ! -f "$f" ] || fw=$FW; done
	for t in rtw89 pci; do
		nice -n 39 clang $F $D -c test/rtw89/test_$t.c -o "$O/test.o"
		nice -n 39 clang -fsanitize=address,undefined $OBJ "$O/test.o" -lpthread -o "$O/test_$t"
		env ${fw:+RTW89_FW="$fw"} "$O/test_$t"
	done
	# the backend on top of it, while keys change and the link ends (ASan with real threads and no leaks looked for, as above)
	nice -n 39 clang $F $D -c test/rtw89/sending_card.c -o "$O/sending_card.o"
	nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control ${SENDING_FLAGS:-} $D -I"$O/inc" -Isrc/iwl -c test/rtw89/test_sending.cpp -o "$O/test_sending.o"
	nice -n 39 clang++ -fsanitize=address,undefined $OBJ "$O"/{sending_card,bss_params,test_sending}.o -lpthread -o "$O/test_sending"
	env ${fw:+RTW89_FW="$fw"} "$O/test_sending"
	# WPA3 and protected management frames, with a whole access point
	nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control $D -I"$O/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o "$O/test_wpa3.o"
	nice -n 39 clang++ -fsanitize=address,undefined $OBJ "$O"/{sending_card,bss_params,test_wpa3}.o -lpthread -o "$O/test_wpa3"
	env ${fw:+RTW89_FW="$fw"} "$O/test_wpa3"
	# (each part of it taken out once, six at a time)
	if [ $card = 8852C ] && [ -n "$fw" ]; then
		p=; for i in 1 2 3 4 5 6; do PART=$i/6 O=$O RTW89_FW=$fw bash test/mutants_wpa3_rtw89.sh > "$O/mutants_wpa3.$i" 2>&1 & p="$p $!"; done
		bad=0; for i in $p; do wait "$i" || bad=1; done
		grep -hv '^caught' "$O"/mutants_wpa3.[1-6]; [ $bad = 0 ]
	fi
	# no password and no key stays in memory
	S="-DREALTEK -DRTW_HOST_MMIO $D -I$O/inc -Isrc/iwl"; L="$OBJ $O/sending_card.o $O/bss_params.o"
	nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control $S test/host/test_secrets.cpp $L -lpthread -o "$O/test_secrets"
	ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0 "$O/test_secrets"
	[ $card != 8852C ] || FLAGS=$S LINK=-lpthread nice -n 39 bash test/mutants_secrets.sh REALTEK rtw89 $L
	# and the machine going to sleep, or the driver being unloaded, while the card starts
	nice -n 39 clang $F $D -c test/rtw89/sleeping_card.c -o "$O/sleeping_card.o"
	nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control $D -I"$O" -I"$O/inc" -Isrc/iwl -c test/rtw89/test_sleep_start.cpp -o "$O/test_sleep_start.o"
	nice -n 39 clang++ -fsanitize=address,undefined $OBJ "$O"/{sleeping_card,bss_params,test_sleep_start}.o -lpthread -o "$O/test_sleep_start"
	env ${fw:+RTW89_FW="$fw"} "$O/test_sleep_start"
	# the radio switch, and a card whose registers read zero for a while
	nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control $D -I"$O" -I"$O/inc" -Isrc/iwl -c test/rtw89/test_radio.cpp -o "$O/test_radio.o"
	nice -n 39 clang++ -fsanitize=address,undefined $OBJ "$O"/{sleeping_card,bss_params,test_radio}.o -lpthread -o "$O/test_radio"
	env ${fw:+RTW89_FW="$fw"} "$O/test_radio"
	# RTW89_TRACE_TO=file: the commands of one session of the RTL8852CE, to compare with a trace of Linux
	[ -z "${RTW89_TRACE_TO:-}" ] || [ $card != 8852C ] || RTW89_FW=$fw RTW89_TRACE=$RTW89_TRACE_TO "$O/test_pci"
	[ -z "$fw" ] || CARD=$card OBJ=$OBJ O=$O RTW89_FW=$fw bash test/rtw89/mutants_lost.sh
	[ -z "$fw" ] || CARD=$card OBJ=$OBJ O=$O RTW89_FW=$fw bash test/rtw89/mutants_stand.sh
	[ -z "$fw" ] || CARD=$card OBJ=$OBJ O=$O RTW89_FW=$fw bash test/rtw89/mutants_work.sh
done
