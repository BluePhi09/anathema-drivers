#!/bin/bash
# WPA3 and protected management frames with the AR9300 family: test/rtw89/test_wpa3.cpp on wpa3_card.c. After run.sh with the same O (its
# objects). CHIPS="AR9380 ..." for some of them only, NO_MUTANTS=1 without the mutants
set -e
cd "$(dirname "$0")/../.."
O=${O:?the directory run.sh used}; export O; W=$O/wpa3; mkdir -p "$W"
export F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer -include src/ath9k/ath9k_names.h -Isrc/rtw89/include"
for f in crypto/{sha1,hmac,key_wrap,pkcs5_pbkdf2,ec_p256_m31} wpa/{wpa,sae}; do echo "$f"; done | xargs -P "${J:-4}" -I{} sh -c 'nice -n 39 clang -g -w -fsanitize=address,undefined -Iinclude -Isrc/crypto -c src/{}.c -o "$0/$(basename {}).o"' "$W"
nice -n 39 clang -g -O1 -w -fsanitize=address,undefined -c src/iwl/bss_params.c -o "$W/bss_params.o"
[ -d "$W/inc" ] || sh test/host/forward.sh "$W/inc"
nice -n 39 clang $F -c test/ath9k/wpa3_card.c -o "$W/card.o" & c=$!
nice -n 39 clang $F -Isrc/ath9k -c src/ath9k/ath9k_drv.c -o "$W/ath9k_drv.o" & d=$!
nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_ATH9K -I"$W/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o "$W/test.o"
wait $c; wait $d
nice -n 39 clang++ -fsanitize=address,undefined $(ls "$O"/card/*.o | grep -v '/test_card\.o\|/ath9k_drv\.o') "$O"/hal/*.o "$W"/*.o -lpthread -o "$W/test_wpa3"
one() { CHIP=$1 PULL_LINK=$2 ASAN_OPTIONS=detect_leaks=0:handle_abort=1 timeout -s ABRT "${LIMIT:-600}" "$W/test_wpa3"; }
r=0; p=; for c in ${CHIPS:-AR9380 AR9485 AR9580 AR9462 QCA9565 AR1111}; do one $c "" > "$W/$c.txt" 2>&1 & p="$p $!:$c"
one $c 1 > "$W/$c-link.txt" 2>&1 & p="$p $!:$c-link"; done
for x in $p; do wait ${x%:*} || r=1; echo "${x#*:}"; cat "$W/${x#*:}.txt"; done
[ $r != 0 ] || [ -n "${NO_MUTANTS:-}" ] || [ ! -f test/ath9k/mutants_wpa3.sh ] || bash test/ath9k/mutants_wpa3.sh || r=1
exit $r
