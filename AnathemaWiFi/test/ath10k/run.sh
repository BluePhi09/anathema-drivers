#!/bin/bash
# host tests of the driver for Qualcomm's QCA6174 and QCA9377 over a made-up card (card.c, test_card.c). O=directory for the objects (kept),
# ATH10K_FW=directory with linux-firmware's ath10k files (names as in WHENCE or flat). ONLY="6174 9377": some cards, QUICK=1: one build, CASES="rekey mute": only these faults.
# Once with the sanitizers, once as the kext is compiled (-O2) with freed memory overwritten
LOW="nice -n 39"; command -v chrt >/dev/null && LOW="$LOW chrt -b 0"	# right in front of the program: whoever starts this may have a priority of its own
set -e
cd "$(dirname "$0")/../.."
O=${O:-$(mktemp -d)}; mkdir -p "$O"
exec 8> "$O/lock"; flock -n 8 || { echo "ath10k: $O is in use"; exit 1; }
[ -n "$ATH10K_FW" ] || { echo "ath10k: no ATH10K_FW, nothing tested"; exit 0; }
mkdir -p "$O/fw"
for f in "$ATH10K_FW"/*.bin; do
	n=$(basename "$f" | tr '[:upper:]_' '[:lower:]-')
	ln -sf "$(realpath "$f")" "$O/fw/$n"
done
build() {	# DIRECTORY, OPT, SAN
	mkdir -p "$1"
	local C="nice -n 39 chrt -i 0 clang -DRTW_HOST_MMIO -std=gnu11 -g $2 $3 -w -fno-strict-aliasing -fno-omit-frame-pointer -c"
	local D="-include src/ath10k/ath10k_80211.h -Isrc/ath10k/include -Isrc/rtw89/include -Isrc/ath10k/athk/ath10k"
	local N="-Isrc/rtw89/include -include src/ath10k/ath10k_names.h" f
	{ for f in core pci ce bmi hw htc htt htt_rx htt_tx txrx wmi wmi-tlv mac p2p swap; do echo "$C $D src/ath10k/athk/ath10k/$f.c -o $1/$f.o"; done
	  echo "$C $D src/ath10k/athk/regd.c -o $1/regd.o"
	  for f in src/ath10k/ath10k_os src/ath10k/ath10k_card test/ath10k/card; do echo "$C $D $f.c -o $1/$(basename $f).o"; done
	  echo "$C $D -DATH10K_EXTRA_C src/ath10k/ath10k_mac.c -o $1/ath10k_mac.o"
	  for f in src/rtw89/rtw89_lnx test/rtw89/os_host test/host/unset test/ath10k/test_card; do echo "$C $N $f.c -o $1/$(basename $f).o"; done
	  for f in crypto/aes crypto/ccmp crypto/cmac crypto/sha2 wpa/pmf; do echo "$C -Iinclude -Isrc/crypto src/$f.c -o $1/wpa_${f#*/}.o"; done; } |
		xargs -P "${J:-6}" -I% sh -c '% || exit 255'
	nice -n 39 clang ${3:+-fsanitize=address,undefined} "$1"/*.o -lpthread -o "$1/test_card"
}
said() {	# the shared code's lines name this card
	! grep -aq 'rtw89: ' "$1/test_card" || { echo "FAIL a line of the shared code calls this card rtw89"; return 1; }
	echo "ok   the shared code's lines say ath10k"
}
one() { ATH10K_FW="$O/fw" ASAN_OPTIONS=detect_leaks=0 GLIBC_TUNABLES=glibc.malloc.perturb=165 timeout "${LIMIT:-600}" $LOW "$1/test_card"; }
run() {
	[ -n "$CASES" ] || for c in ${ONLY:-6174 6174old 6164 9377}; do CARD=$c one "$1"; done
	for c in ${CASES-variant cut noboard noready dead slow rekey nokey noscanend mute loop again odd stray undone nobmi ahead goes nonsense nomem refill wants stand}; do CARD=6174 CASE=$c one "$1"; done
}
build "$O/san" -O1 "-fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function"; said "$O/san"; run "$O/san"
[ -n "$QUICK" ] || { build "$O/o2" -O2 ""; run "$O/o2"; [ -n "$CASES" ] || STARVED=1 CARD=6174old one "$O/o2"; }	# last: a PC so busy that threads stand still
[ -n "$CASES" ] || O=$O bash test/ath10k/wpa3.sh		# WPA3 and protected management frames, with mutants of its own
