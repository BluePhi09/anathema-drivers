#!/bin/sh
# run.sh: Vulkan (NVK) on a real card, from a FAT32 stick, with the results on the stick. Put this file (as "v"), nvkprobe, nvkwork and
# libvulkan_nouveau.dylib into the stick's top folder, then in macOS, on the desktop, once the display is up:
#
#     sudo sh /Volumes/NAME/v            probe, then copy
#     sudo sh /Volumes/NAME/v next       then these: sync, fill, sparse, image, compute, draw
#     sudo sh /Volumes/NAME/v PART       only that one (probe copy sync fill sparse image compute draw; fault, only when asked for)
#
# It works from the disk too (/Users/Shared): the results are then beside this file. Every line is saved before the next thing happens, so
# a freeze shows where it was. A part that fails or takes too long stops the parts after it. MIT licence.
D=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "This needs sudo:  sudo sh $0"; exit 1; }
for f in nvkprobe nvkwork libvulkan_nouveau.dylib; do [ -f "$D/$f" ] || { echo "$f is not beside $0"; exit 1; }; done
case "${1:-}" in "") PARTS="probe copy";; next) PARTS="sync fill sparse image compute draw";; probe|copy|sync|fill|sparse|image|compute|draw|fault) PARTS=$1;; *) echo "no part called $1"; exit 1;; esac
S=$(date +%m%d-%H%M%S); N=nvk-$S.txt; R="$D/$N"; O="$D/nvk-$S"
( echo > "$R" ) 2>/dev/null || { R=/private/var/root/$N; O=/private/var/root/nvk-$S; echo > "$R" || exit 1; echo "The stick cannot be written: the results go to $R"; }
T=/private/tmp/nvk.$$; mkdir -m 700 "$T" "$T/files" && cp "$D/nvkprobe" "$D/nvkwork" "$D/libvulkan_nouveau.dylib" "$T/" && chmod 755 "$T/nvkprobe" "$T/nvkwork" || exit 1
save() { echo "$*" >> "$R"; sync; }
kernel() { dmesg 2>/dev/null | grep -a "nvclean\|NVRM\|Xid" | tail -n "$1" >> "$R"; sync; }
SUM=; BAD=
part() { # name
	[ -n "$BAD" ] && { SUM="$SUM
$(printf '%-8s not run' "$1")"; return; }
	n=$1; max=60; printf '%-8s ... ' "$n"; save ""; save "===== $n: RUNNING"
	if [ "$n" = probe ]; then set -- "$T/nvkprobe" "$T/libvulkan_nouveau.dylib"; else set -- "$T/nvkwork" "$T/libvulkan_nouveau.dylib" "$n" --out "$T/files"; fi
	# straight into the results, so that what a freeze leaves is there; `tick` gets it to the stick
	at=$(wc -c < "$R"); ( cd "$T" && exec "$@" ) >> "$R" 2>&1 &
	p=$!; t=0
	while kill -0 $p 2>/dev/null && [ $t -lt $max ]; do sync; sleep 1; t=$((t + 1)); done
	if kill -0 $p 2>/dev/null; then kill -9 $p; wait $p 2>/dev/null; w="FAIL  no end after $max s"; BAD=1
	else
		wait $p; e=$?; tail -c +$((at + 1)) "$R" > "$T/out"
		if [ $e = 0 ] && [ "$n" = probe ] && ! grep -q "^ok   device" "$T/out"; then w="FAIL  no GPU found"; BAD=1
		elif [ $e = 0 ]; then w="PASS  $(grep -a "^nvkwork: \|^     0: " "$T/out" | tail -1 | sed 's/^nvkwork: //; s/^     0: //')"
		else w="FAIL  ended with $e: $(grep -a "^FAIL" "$T/out" | head -2 | cut -c6-90 | sed 's/  */ /g' | paste -sd';' -)"; BAD=1; fi
	fi
	echo "$w"; save "===== $n: $w"; [ -n "$BAD" ] && kernel 60
	SUM="$SUM
$(printf '%-8s %s' "$n" "$w")"
}
save "NVK on NVClean, $(date -u '+%Y-%m-%d %H:%M:%S') UTC, macOS $(sw_vers -buildVersion)"
save "driver: $(tail -1 /private/var/db/nvclean.history 2>/dev/null | sed 's/ *$//')"
save "files: $(cd "$T" && shasum -a 256 nvkprobe nvkwork libvulkan_nouveau.dylib | cut -c1-12 | paste -sd' ' -)"
for p in $PARTS; do part $p; done
save ""; save "===== the driver's last messages"; kernel 40
[ -n "$(ls "$T/files")" ] && { cp -R "$T/files" "$O" && echo "Pictures and wrong data: $O" >> "$R"; }
{ echo; echo "RESULT $([ -n "$BAD" ] && echo FAIL || echo PASS)$SUM"; } > "$T/sum"
cat "$T/sum" >> "$R"; sync; cat "$T/sum"; echo; echo "All of it is in $R"
rm -rf "$T"; [ -z "$BAD" ]
