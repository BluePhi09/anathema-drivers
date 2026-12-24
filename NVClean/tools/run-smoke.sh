#!/bin/sh
# run-smoke.sh: agpu-smoke on a real card, from a FAT32 stick, with the results on the stick. Put this file (as "t") and agpu-smoke into the
# stick's top folder, then in macOS, on the desktop:
#
#     sudo sh /Volumes/NAME/t            everything below but the fault
#     sudo sh /Volumes/NAME/t limits     only that part (basics, limits, speed, race, fault)
#
# Every line is on the stick before the next thing happens, so a freeze shows where it was. A part that fails or takes too long stops the
# parts after it. MIT licence.
D=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "This needs sudo:  sudo sh $0"; exit 1; }
[ -f "$D/agpu-smoke" ] || { echo "agpu-smoke is not beside $0"; exit 1; }
ONLY=$1
case "$ONLY" in ""|basics|limits|speed|race|fault) ;; *) echo "no part called $ONLY"; exit 1;; esac
N=nvclean-$(date +%m%d-%H%M%S).txt; R="$D/$N"
( echo > "$R" ) 2>/dev/null || { R=/private/var/root/$N; echo > "$R" || exit 1; echo "The stick cannot be written: the results go to $R"; }
T=/private/tmp/nvclean-smoke.$$; mkdir -m 700 "$T" && cp "$D/agpu-smoke" "$T/s" && chmod 755 "$T/s" || exit 1       # a program on FAT32 has no owner and no x bit of its own
save() { echo "$*" >> "$R"; sync; }
kernel() { dmesg 2>/dev/null | grep -a "nvclean\|NVRM\|Xid" | tail -n "$1" >> "$R"; sync; }
SUM=; BAD=
part() { # name, seconds it may take, what it does, arguments
	[ -n "$ONLY" ] && [ "$ONLY" != "$1" ] && return
	[ -n "$BAD" ] && { SUM="$SUM
$(printf '%-8s not run' "$1")"; return; }
	printf '%-8s %s ... ' "$1" "$3"; save ""; save "===== $1: RUNNING (agpu-smoke $4)"
	t=0; n=$1 max=$2
	"$T/s" $4 --log "$R" > "$T/out" 2>&1 &
	p=$!
	while kill -0 $p 2>/dev/null && [ $t -lt $max ]; do sleep 1; t=$((t + 1)); done
	if kill -0 $p 2>/dev/null; then kill -9 $p; w="FAIL  no end after $max s"; BAD=1
	else
		wait $p; e=$?
		case $e in
		0) w="PASS  $(tail -1 "$T/out" | sed 's/^agpu-smoke: //')";;
		2) w="FAIL  $(tail -1 "$T/out")"; BAD=1;;
		*) w="FAIL  ended with $e, $(grep -c ^FAIL "$T/out") failed: $(grep ^FAIL "$T/out" | head -2 | cut -c6-27 | sed 's/ *$//' | paste -sd, -)"; BAD=1;;
		esac
	fi
	echo "$w"; save "===== $n: $w"; [ -n "$BAD" ] && kernel 60
	SUM="$SUM
$(printf '%-8s %s' "$n" "$w")"
}
save "NVClean, agpu-smoke $(date -u '+%Y-%m-%d %H:%M:%S') UTC, macOS $(sw_vers -buildVersion), $(($(sysctl -n hw.memsize) / 1048576)) MiB of memory"
save "driver: $(tail -1 /private/var/db/nvclean.history 2>/dev/null | sed 's/ *$//')"
part basics 90 "channels, copies, compute, 3D, two programs" "--engines"
part limits 60 "each limit reached and given back" "--limits"
part speed  60 "copies and clears, 20 s" "--speed"
part race   60 "freeing things while they are used" "--race"
[ "$ONLY" = fault ] && part fault 60 "a bad address: Xid 31 is what it asks for" "--fault"
save ""; save "===== the driver's last messages"; kernel 40
{ echo; echo "RESULT $([ -n "$BAD" ] && echo FAIL || echo PASS)$SUM"
grep -a "^     the driver: \|limits: video fit\|limits: system fit" "$R" | cut -c1-190 | sed 's/^     the driver: //'
grep -a "^     speed: " "$R" | sed 's/^     speed: //; s/ (first.*//'; } > "$T/sum"
cat "$T/sum" >> "$R"; sync; cat "$T/sum"; echo; echo "All of it is in $R"
rm -rf "$T"; [ -z "$BAD" ]
