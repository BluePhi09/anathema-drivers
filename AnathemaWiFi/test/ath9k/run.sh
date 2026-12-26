#!/bin/bash
# host tests of the driver for Atheros's AR9300 family over a made-up card (test_card.c). O=directory for the objects (kept), J=compilers at a time
set -e
cd "$(dirname "$0")/../.."
O=${O:-$(mktemp -d)}; export O; mkdir -p "$O/card"
bash test/ath9k/rate.sh; bash test/ath9k/hal.sh
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer
 -Wall -Wno-pointer-sign -Wno-unused-function -Wno-unused-variable -Wno-missing-braces -Wno-initializer-overrides -include src/ath9k/ath9k_names.h -Isrc/rtw89/include"
for f in src/rtw89/rtw89_lnx.c test/rtw89/os_host.c src/ath9k/ath9k_drv.c src/ath9k/ath9k_rate.c test/ath9k/test_card.c; do
	nice -n 39 clang $F -c $f -o "$O/card/$(basename $f .c).o" &
done
for i in 1 2 3 4 5; do wait -n; done
nice -n 39 clang -fsanitize=address,undefined "$O"/card/*.o $(ls "$O"/hal/*.o) -lpthread -o "$O/test_card"
ASAN_OPTIONS=detect_leaks=0 timeout 300 "$O/test_card"
