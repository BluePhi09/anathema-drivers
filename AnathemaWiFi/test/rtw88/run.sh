#!/bin/bash
# host tests of the driver for Realtek's Wi-Fi 5 cards, over a made-up card (test_card.c). RTW88_FW=directory with linux-firmware's
# rtw88/*_fw.bin, unpacked: without it everything is compiled and nothing tested, which ends with 2. CHIPS="8821c ..." for some of them only,
# ONLY=wpa3: that part alone. O=directory for the objects (kept, so that a second run is quick), J=compilers at a time
set -e
cd "$(dirname "$0")/../.."
O=${O:-$(mktemp -d)}; mkdir -p "$O"; export O
export J=${J:-4} F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer
 -Wall -Wno-pointer-sign -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-const-variable -Wno-address-of-packed-member
 -Wno-gnu-variable-sized-type-not-at-end -Wno-missing-braces -Wno-initializer-overrides"
N="-include src/rtw88/rtw88_names.h -Isrc/rtw89/include"; Z="-include src/rtw88/rtw88_80211.h -Isrc/rtw88/include -Isrc/rtw89/include"
# (an object is kept while neither its source nor any header is newer)
export HN=$(ls -t src/rtw88/*.h src/rtw88/*/*.h src/rtw89/*.h src/rtw89/*/*.h include/*.h test/rtw89/*.h test/host/*.h 2>/dev/null | head -n 1)
{
	for f in src/rtw88/linux/*.c src/rtw88/rtw88_card.c; do echo "$(basename $f .c) $Z -c $f"; done
	echo "rtw88_mac $Z -DRTW88_EXTRA_C -c src/rtw88/rtw88_mac.c"
	echo "rtw89_lnx $N -c src/rtw89/rtw89_lnx.c"
	for f in crypto/aes crypto/ccmp crypto/cmac crypto/sha2 wpa/pmf; do echo "wpa_${f#*/} -w -Isrc/crypto -c src/$f.c"; done
	echo "os_host $N -c test/rtw89/os_host.c"
	echo "test_card $N -c test/rtw88/test_card.c"
	echo "unset -c test/host/unset.c"
} | xargs -P "${J:-4}" -L 1 sh -c 'o=$O/$0.o; for s; do :; done; [ "$o" -nt "$s" ] && [ "$o" -nt "$HN" ] && [ "$0" != test_card ] || nice -n 39 clang $F "$@" -o "$o"'
nice -n 39 clang -fsanitize=address,undefined "$O"/*.o -lpthread -Wl,--wrap=ieee80211_stop_queue -o "$O/test_card"
mkdir -p "$O/odd"; nice -n 39 clang $F $N -c test/rtw88/test_odd.c -o "$O/odd/test_odd.o"; objs=(); for f in "$O"/*.o; do [ "$f" = "$O/test_card.o" ] || objs+=("$f"); done
export OL="-lpthread -Wl,--wrap=ieee80211_stop_queue -Wl,--wrap=r88_rtw_os_alloc"
nice -n 39 clang -fsanitize=address,undefined "${objs[@]}" "$O/odd/test_odd.o" $OL -o "$O/test_odd"
[ "${ONLY:-}" = wpa3 ] || bash test/rtw88/efuse.sh			# the card's fuses are only ever read; needs no firmware
[ -n "${RTW88_FW:-}" ] || { echo "rtw88: NOT TESTED, only compiled: RTW88_FW=directory with rtw8821c_fw.bin and its like is missing" >&2; exit 2; }
[ "${ONLY:-}" != wpa3 ] || exec bash test/rtw88/wpa3.sh		# only that part
r=0; if grep -aq 'rtw89: ' "$O/test_card"; then echo "FAIL a line of the shared code calls this card rtw89"; r=1; else echo "ok   the shared code's lines say rtw88"; fi
for c in ${CHIPS:-8821c 8822b 8822c 8723d 8723b}; do CHIP=$c ASAN_OPTIONS=detect_leaks=0 "$O/test_card" || r=1; done
# a card that says odd things, refuses memory or never gets ready: nothing hangs, floods the log or stays broken after off and on. The quick
# parts; ODD="messages frames indexes registers starts paths scan fuses frozen slow lost memory" for all of them (some take minutes)
for c in ${CHIPS:-8821c 8822b 8822c 8723d 8723b}; do for p in ${ODD:-messages frames indexes scan short slow lost starts paths}; do CHIP=$c ODD=$p ASAN_OPTIONS=detect_leaks=0 "$O/test_odd" || r=1; done; done
bash test/rtw88/wpa3.sh || r=1
[ $r != 0 ] || [ -n "${NO_MUTANTS:-}" ] || bash test/rtw88/mutants.sh || r=1
exit $r
