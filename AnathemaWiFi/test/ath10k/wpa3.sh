#!/bin/bash
# WPA3 and protected management frames with the QCA6174 family: test/rtw89/test_wpa3.cpp on wpa3_card.c. After run.sh with the same O (its
# objects and firmware files). The QCA6174's newer firmware can do it; with the others the test sees that they stay with WPA2.
# CARDS="6174 9377" for some of them only, NO_MUTANTS=1 without the mutants
set -e
cd "$(dirname "$0")/../.."
O=${O:?the directory run.sh used}; export O; W=$O/wpa3; mkdir -p "$W"
S="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer"
for f in crypto/{sha1,hmac,key_wrap,pkcs5_pbkdf2,ec_p256_m31} wpa/{wpa,sae}; do echo "$f"; done | xargs -P "${J:-4}" -I{} sh -c 'nice -n 39 clang -g -w -fsanitize=address,undefined -Iinclude -Isrc/crypto -c src/{}.c -o "$0/$(basename {}).o"' "$W"
nice -n 39 clang -g -O1 -w -fsanitize=address,undefined -c src/iwl/bss_params.c -o "$W/bss_params.o"
[ -d "$W/inc" ] || sh test/host/forward.sh "$W/inc"
nice -n 39 clang $S -include src/ath10k/ath10k_names.h -Isrc/rtw89/include -c test/ath10k/wpa3_card.c -o "$W/wpa3_card.o" & c=$!
nice -n 39 clang $S -Dcard_sent=card_outbox -Dcard_faults=card_complaints -include src/ath10k/ath10k_80211.h -Isrc/ath10k/include -Isrc/rtw89/include -Isrc/ath10k/athk/ath10k -c test/ath10k/card.c -o "$W/card.o" & d=$!
nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -DCARD_ATH10K -I"$W/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o "$W/test.o"
wait $c; wait $d; export S
nice -n 39 clang++ -fsanitize=address,undefined $(ls "$O"/san/*.o | grep -v '/test_card\.o\|/card\.o') "$W"/*.o -lpthread -o "$W/test_wpa3"
one() { local no=1; [ "$1" != 6174 ] || no=; env ${no:+NO_WPA3=1} CARD=$1 PULL_LINK=$2 ATH10K_FW="$O/fw" ASAN_OPTIONS=detect_leaks=0:handle_abort=1 timeout -s ABRT "${LIMIT:-900}" "$W/test_wpa3"; }
r=0; p=; for c in ${CARDS:-6174 6174old 6164 9377}; do one $c "" > "$W/$c.txt" 2>&1 & p="$p $!:$c"
[ $c != 6174 ] || { one $c 1 > "$W/$c-link.txt" 2>&1 & p="$p $!:$c-link"; }; done
for x in $p; do wait ${x%:*} || r=1; echo "${x#*:}"; cat "$W/${x#*:}.txt"; done
[ $r != 0 ] || [ -n "${NO_MUTANTS:-}" ] || [ ! -f test/ath10k/mutants_wpa3.sh ] || bash test/ath10k/mutants_wpa3.sh || r=1
exit $r
