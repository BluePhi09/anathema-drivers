#!/bin/sh
# install.sh: puts the Metal layer and NVK on the macOS disk, keeps what was there, and can take it all back. In the stick's folder it is "i":
#
#     sudo sh /Volumes/NAME/metal/i          install
#     sudo sh /Volumes/NAME/metal/i undo     take it back (also from the disk: sudo sh /private/var/db/anathema-metal/i undo)
#     sudo sh /Volumes/NAME/metal/i check    are all files there, and the right ones?
#
# Nothing of it is used before macOS starts with a kernel collection that has AnathemaMetalNub in it and with anametal=1 on the boot line, and then
# only by programs that ask for it. No restart is needed. "sums" beside this file: SHA-256, the file here, where it goes. MIT licence.
D=$(cd "$(dirname "$0")" && pwd); K=/private/var/db/anathema-metal; WANT=${METAL_FOR:-26C5056a}
# the folders carry the mark of their build, so the names come from the list: of the installed files if there are any, else of the ones here
L=$D/sums; [ -d $K/old ] && L=$K/sums; at() { awk -v e="$1" '{ n = length($3) - length(e); if (n > 0 && substr($3, n + 1) == e) print substr($3, 1, n) }' "$L"; }
LINK=$(at /libvulkan.1.4.363.dylib)/libvulkan.1.dylib; B=$(at /Contents/Info.plist)
case "$LINK $B" in "/Library/Anathema/Vulkan-"*" /System/Library/Extensions/AnathemaMetal-"*.bundle) ;; *) echo "The list of files is missing or damaged. Nothing changed."; exit 1;; esac
[ "$(id -u)" = 0 ] || { echo "This needs sudo:  sudo sh $0"; exit 1; }
sum() { shasum -a 256 "$1" 2>/dev/null | cut -c1-64; }
writable() { mount -uw / 2>/dev/null; touch /System/Library/Extensions/.w 2>/dev/null && rm -f /System/Library/Extensions/.w && return; echo "The system volume cannot be written; nothing changed."; exit 1; }
# next to the old file, then over it: a library written in place keeps the signature the kernel remembers, and is refused
put() { cp -X "$1" "$2.new" && chown root:wheel "$2.new" && chmod "$3" "$2.new" && [ "$(sum "$2.new")" = "$(sum "$1")" ] && mv -f "$2.new" "$2" && return; rm -f "$2.new"; return 1; }
dirs() { # makes the folders above $1 and writes the new ones down
	p=$(dirname "$1"); new=; while [ ! -d "$p" ]; do new="$p $new"; p=$(dirname "$p"); done
	for d in $new; do mkdir "$d" && chown root:wheel "$d" && chmod 755 "$d" && echo "$d" >> $K/dirs || return 1; done; }
back() { # everything as it was; says what it leaves alone
	bad=0; exec 3< $K/sums
	rm -f $LINK.new; while read -r s f t <&3; do n=$(echo "$t" | tr / _); rm -f "$t.new" # of an installation that was cut off
		if [ -f "$K/old/$n" ]; then m=755; case "$t" in *.dylib|*/MacOS/*) ;; *) m=644;; esac; put "$K/old/$n" "$t" $m || { echo "NOT put back: $t"; bad=1; }
		elif [ ! -e "$t" ]; then :
		elif [ "$(sum "$t")" = "$s" ]; then rm -f "$t" || bad=1
		else echo "changed since, left alone: $t"; fi; done; exec 3<&-
	if [ -f $K/link ]; then rm -f $LINK; [ -s $K/link ] && ln -s "$(cat $K/link)" $LINK; fi
	[ -f $K/dirs ] && for d in $(sort -r $K/dirs); do rmdir "$d" 2>/dev/null; done
	sync; return $bad; }
check() { bad=0; exec 3< "$1"; while read -r s f t <&3; do [ "$(sum "$t")" = "$s" ] || { echo "missing or different: $t"; bad=1; }; done; exec 3<&-; [ -e $LINK ] || { echo "missing: $LINK"; bad=1; }; return $bad; }
case "${1:-install}" in
install)
	[ -d $K/old ] && { check $K/sums && echo "ALREADY INSTALLED, all files are right." || echo "Installed before, but not complete: undo it first (sudo sh $0 undo)."; exit 1; }
	v=$(sw_vers -buildVersion); [ "$v" = "$WANT" ] || { echo "This is macOS $v; the files were tested on $WANT. Nothing changed."; exit 1; }
	n=0; exec 3< "$D/sums"; while read -r s f t <&3; do n=$((n + 1)); [ "$(sum "$D/$f")" = "$s" ] || { echo "$f on the stick is missing or damaged. Nothing changed."; exit 1; }; done; exec 3<&-
	[ $n -gt 5 ] || { echo "The list of files is damaged. Nothing changed."; exit 1; }
	writable; rm -rf $K; mkdir -p $K/part && chmod 700 $K && cp -X "$D/sums" $K/sums && cp -X "$0" $K/i || { echo "No room for the backup. Nothing changed."; exit 1; }
	exec 3< $K/sums; while read -r s f t <&3; do [ -e "$t" ] || continue; b="$K/part/$(echo "$t" | tr / _)"
		cp -p "$t" "$b" && [ "$(sum "$t")" = "$(sum "$b")" ] || { echo "No backup of $t. Nothing changed."; rm -rf $K; exit 1; }; done; exec 3<&-
	[ -e $LINK ] && [ ! -L $LINK ] && { echo "$LINK is a file of its own, not ours. Nothing changed."; rm -rf $K; exit 1; }
	readlink $LINK > $K/link 2>/dev/null || : > $K/link
	mv $K/part $K/old && sync
	exec 3< $K/sums; while read -r s f t <&3; do m=644; case "$t" in *.dylib|*/MacOS/*) m=755;; esac
		dirs "$t" && put "$D/$f" "$t" $m || { echo "$t could not be written; taking everything back."; exec 3<&-; back && rm -rf $K && echo "Nothing is left of it."; exit 1; }; done; exec 3<&-
	ln -s libvulkan.1.4.363.dylib $LINK.new && mv -f $LINK.new $LINK; sync
	check $K/sums || { echo "The files on the disk are not right; taking everything back."; back && rm -rf $K; exit 1; }
	echo "INSTALLED, $n files. What was there before: $(ls $K/old | wc -l | tr -d ' ') files, kept in $K/old."
	echo "Take it back with: sudo sh $K/i undo";;
undo) [ -d $K/old ] || { echo "Nothing to take back."; exit 1; }; writable
	back || { echo "NOT ALL OF IT IS BACK; the backup stays in $K/old."; exit 1; }
	[ -e $B ] && [ -z "$(ls $K/old | grep "AnathemaMetal-.*bundle")" ] && echo "left alone: $B"
	rm -rf $K; echo "TAKEN BACK. The disk is as before.";;
check) [ -d $K/old ] || { echo "Not installed."; exit 1; }; check $K/sums && echo "INSTALLED, all files are right.";;
*) sed -n '2,6p' "$0"; exit 1;;
esac
