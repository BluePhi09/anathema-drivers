#!/bin/bash
# host tests of the driver for Intel's cards of 2011/2012 over a made-up card (card.h, test_card.c). O=directory for the objects (kept), FW=folder with the real firmware files.
# Once with the sanitizers, once as the kext is compiled (-O2) with freed memory overwritten
LOW="nice -n 39"; command -v chrt >/dev/null && LOW="$LOW chrt -b 0"	# right in front of the program: whoever starts this may have a priority of its own
set -e
cd "$(dirname "$0")/../.."
O=${O:-$(mktemp -d)}
card() {	# DIRECTORY, OPT, SAN
	mkdir -p "$1/card"
	local F="-DRTW_HOST_MMIO -std=gnu11 -g $2 $3 -fno-strict-aliasing -fno-omit-frame-pointer
	 -Wall -Wno-pointer-sign -Wno-unused-function -Wno-unused-variable -Wno-missing-braces -Wno-initializer-overrides -include src/dvm/dvm_names.h -Isrc/rtw89/include -Isrc -Isrc/ath9k"
	for f in src/rtw89/rtw89_lnx.c test/rtw89/os_host.c test/host/unset.c src/dvm/dvm_drv.c src/ath9k/ath9k_rate.c test/dvm/test_card.c; do
		nice -n 39 clang $F -c $f -o "$1/card/$(basename $f .c).o" &
	done
	nice -n 39 clang -DRTW_HOST_MMIO -g $2 $3 -fno-strict-aliasing -fno-omit-frame-pointer -Wall -include src/dvm/dvm_names.h -Isrc -Isrc/crypto -c src/dvm/dvm_hw.c -o "$1/card/dvm_hw.o" &
	nice -n 39 clang -g $2 $3 -fno-omit-frame-pointer -Wall -Isrc/crypto -c src/dvm/dvm_ccmp.c -o "$1/card/dvm_ccmp.o" &
	nice -n 39 clang -g $2 $3 -fno-omit-frame-pointer -Wall -Isrc/crypto -c src/crypto/aes.c -o "$1/card/aes.o" &
	for f in crypto/ccmp crypto/cmac crypto/sha2 wpa/pmf; do	# protected management frames, which rtw89_sta.c does for every family
		nice -n 39 clang -g -w $2 $3 -Iinclude -Isrc/crypto -c src/$f.c -o "$1/card/wpa_${f#*/}.o" &
	done
	for i in 1 2 3 4 5 6 7 8 9 10 11 12 13; do wait -n; done
	nice -n 39 clang ${3:+-fsanitize=address,undefined} "$1"/card/*.o -lpthread -o "$1/test_card"
	[ -n "$BUILD" ] || MADE="$1" ASAN_OPTIONS=detect_leaks=0 GLIBC_TUNABLES=glibc.malloc.perturb=165 timeout 1200 $LOW "$1/test_card"
}
mkdir -p "$O"
nice -n 39 clang -g -Wall -Wextra -fsanitize=address,undefined -Isrc/crypto src/dvm/dvm_ccmp.c src/crypto/aes.c test/dvm/test_ccmp.c -o "$O/ccmp"; "$O/ccmp"
card "$O" -O1 "-fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function"
[ -z "$BUILD" ] || exit 0
card "$O/o2" -O2 ""
MADE="$O/o2" CARDS=1 STARVED=1 GLIBC_TUNABLES=glibc.malloc.perturb=165 timeout 600 $LOW "$O/o2/test_card"	# a PC so busy that the made-up card's thread stands still again and again
