#!/bin/bash
# What FreeBSD's iwmbtfw, rtlbtfw and ath3kfw, unchanged, do with our model: makes ../expected.txt and ../expected-qca.txt.
# run.sh FREEBSD FIRMWARE   (a checkout of FreeBSD's source with sys/ and usr.sbin/bluetooth; linux-firmware's intel/ibt-* and
# rtl_bt/* in one folder, the links of WHENCE included, and ar3k/*.dfu, which are enough with ONLY=qca)
set -eu
here=$(cd "$(dirname "$0")" && pwd); src=$1; fw=$2
tmp=$(mktemp -d); trap 'rm -r -- "$tmp"' EXIT
mkdir -p "$tmp/sys" "$tmp/netgraph/bluetooth/include"
cp "$src/sys/sys/queue_mergesort.h" "$tmp/sys/"
cp "$src/sys/netgraph/bluetooth/include/ng_hci.h" "$tmp/netgraph/bluetooth/include/"
for p in iwmbt rtlbt ath3k; do
	[ $p = ath3k ] || [ -z "${ONLY:-}" ] || continue
	${CC:-gcc} -w -O1 -D_GNU_SOURCE -include bluetooth.h -I"$here/inc" -I"$tmp" -o "$tmp/$p" "$src/usr.sbin/bluetooth/${p}fw/"*.c \
	    "$here/fakeusb.c" "$here/../model.c"
done
ls "$fw"/AthrBT_*.dfu > /dev/null
ln -s "$fw" "$tmp/ar3k"
for f in "$fw"/ramps_0x????????_??.dfu; do
	n=${f##*/ramps_}; rom=${n%_*}; mhz=${n#*_}; mhz=${mhz%.dfu}; clock=0; [ "$mhz" = 40 ] && clock=1
	[ -e "$fw/AthrBT_$rom.dfu" ] || continue
	for mode in 0x00 0x80; do
		sc="kind=qca vid=0x0cf3 pid=0xe004 chip=$rom revision=1 clock=$clock mode=$mode"
		r=$(SCENARIO="$sc file=$fw/AthrBT_$rom.dfu file2=$f" timeout 20 "$tmp/ath3k" -d ugen1.2 -f "$tmp" 2>&1 </dev/null | tail -1) || true
		echo "$rom $mhz $mode $r"
	done
done > "$here/../expected-qca.txt"
cat "$here/../expected-qca.txt"
[ -z "${ONLY:-}" ] || exit 0
python3 -I "$here/../scenarios.py" "$fw" | while read -r maker sc; do
	p=rtlbt; [ "$maker" = intel ] && p=iwmbt
	r=$(SCENARIO="$sc" timeout 20 "$tmp/$p" -d ugen1.2 -f "$fw" 2>&1 </dev/null | tail -1) || true
	echo "$maker $sc $r" | sed 's|file=[^ ]*/|file=|'
done > "$here/../expected.txt"
sed 's/^\([a-z]*\) .*RESULT \([a-z-]*\) .*resets=\(.*\)/\1 \2 resets \3/' "$here/../expected.txt" | sort | uniq -c
