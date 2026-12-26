#!/bin/bash
# What FreeBSD's iwmbtfw and rtlbtfw, unchanged, do with our model: makes ../expected.txt.
# run.sh FREEBSD FIRMWARE   (a checkout of FreeBSD's source with sys/ and usr.sbin/bluetooth; linux-firmware's intel/ibt-* and
# rtl_bt/* in one folder, the links of WHENCE included)
set -eu
here=$(cd "$(dirname "$0")" && pwd); src=$1; fw=$2
tmp=$(mktemp -d); trap 'rm -r -- "$tmp"' EXIT
mkdir -p "$tmp/sys" "$tmp/netgraph/bluetooth/include"
cp "$src/sys/sys/queue_mergesort.h" "$tmp/sys/"
cp "$src/sys/netgraph/bluetooth/include/ng_hci.h" "$tmp/netgraph/bluetooth/include/"
for p in iwmbt rtlbt; do
	${CC:-gcc} -w -O1 -D_GNU_SOURCE -include bluetooth.h -I"$here/inc" -I"$tmp" -o "$tmp/$p" "$src/usr.sbin/bluetooth/${p}fw/"*.c \
	    "$here/fakeusb.c" "$here/../model.c"
done
python3 -I "$here/../scenarios.py" "$fw" | while read -r maker sc; do
	p=rtlbt; [ "$maker" = intel ] && p=iwmbt
	r=$(SCENARIO="$sc" timeout 20 "$tmp/$p" -d ugen1.2 -f "$fw" 2>&1 </dev/null | tail -1) || true
	echo "$maker $sc $r" | sed 's|file=[^ ]*/|file=|'
done > "$here/../expected.txt"
sed 's/^\([a-z]*\) .*RESULT \([a-z-]*\) .*resets=\(.*\)/\1 \2 resets \3/' "$here/../expected.txt" | sort | uniq -c
