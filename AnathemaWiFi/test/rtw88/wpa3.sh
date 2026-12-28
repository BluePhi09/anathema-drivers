#!/bin/bash
# WPA3 and protected management frames with the Wi-Fi 5 cards: test/rtw89/test_wpa3.cpp on wpa3_card.c. After run.sh has compiled (O, F
# from there); RTW88_FW, CHIPS as there; NO_MUTANTS=1 without the mutants, ONLY_LINK=1 only the card pulled out of a link.
set -e
cd "$(dirname "$0")/../.."
W=$O/wpa3; mkdir -p "$W"; N="-include src/rtw88/rtw88_names.h -Isrc/rtw89/include"
for f in crypto/{sha1,hmac,key_wrap,pkcs5_pbkdf2,ec_p256_m31} wpa/{wpa,sae}; do echo "$f"; done | xargs -P "${J:-4}" -I{} sh -c 'nice -n 39 clang -g -w -fsanitize=address,undefined -Iinclude -Isrc/crypto -c src/{}.c -o "$0/$(basename {}).o"' "$W"
nice -n 39 clang -g -O1 -w -fsanitize=address,undefined -c src/iwl/bss_params.c -o "$W/bss_params.o"
[ -d "$W/inc" ] || sh test/host/forward.sh "$W/inc"
nice -n 39 clang $F $N -c test/rtw88/wpa3_card.c -o "$W/card.o" & c=$!
nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_RTW88 -I"$W/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o "$W/test.o"
wait $c
nice -n 39 clang++ -fsanitize=address,undefined $(ls "$O"/*.o | grep -v '/test_card\.o') "$W"/*.o -lpthread -Wl,--wrap=ieee80211_stop_queue -o "$W/test_wpa3"
one() { CHIP=$1 PULL_LINK=$2 ASAN_OPTIONS=detect_leaks=0:handle_abort=1 timeout -s ABRT ${LIMIT:-600} "$W/test_wpa3"; }
r=0; p=; for c in ${CHIPS:-8821c 8822b 8822c 8723d 8723b}; do [ -n "${ONLY_LINK:-}" ] || { one $c "" > "$W/$c.txt" 2>&1 & p="$p $!:$c"; }
one $c 1 > "$W/$c-link.txt" 2>&1 & p="$p $!:$c-link"; done
for x in $p; do wait ${x%:*} || r=1; echo "${x#*:}"; cat "$W/${x#*:}.txt"; done
[ $r != 0 ] || [ -n "${NO_MUTANTS:-}" ] || [ ! -f test/rtw88/mutants_wpa3.sh ] || bash test/rtw88/mutants_wpa3.sh || r=1
exit $r
