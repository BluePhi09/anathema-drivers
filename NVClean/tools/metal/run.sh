#!/bin/sh
# run.sh: Metal on a real card, from a FAT32 stick, with the results on the stick. In the stick's folder it is "m". On the desktop, once "i" has installed the
# files and macOS was started with the collection and boot line of the test plan:
#
#     sudo sh /Volumes/NAME/metal/m            all parts: state gate compute runtime render picture window speed ending desktop
#     sudo sh /Volumes/NAME/metal/m PART...    only these
#
# The Metal programs run as the user who is logged in, not as root. Each case is a process of its own with a time limit, and its line is on the stick before the
# next one starts, so a freeze shows where it was. A part ends after 5 wrong results, and a part with a wrong result stops the parts after it (METAL_GO_ON=1: neither);
# only "desktop", which just looks, still runs. A case that does not end, a lost device or a new error of the card stops at once. A part in which the machine died
# is left out the next time, unless it is named. METAL_GPU=llvmpipe tests the layer in a VM without a card, on the processor. MIT licence.
D=$(cd "$(dirname "$0")" && pwd); [ "$(id -u)" = 0 ] || { echo "This needs sudo:  sudo sh $0"; exit 1; }
ALL="state gate compute runtime render picture window speed ending desktop"; PARTS=${*:-$ALL}; GPU=${METAL_GPU:-NVIDIA}
for p in $PARTS; do case " $ALL " in *" $p "*) ;; *) echo "no part called $p; there are: $ALL"; exit 1;; esac; done
GO=${METAL_GO_ON:-}; DIED=
[ $# -gt 0 ] || for f in "$D"/metal-*.txt; do # a file without a RESULT: the machine died in its last part, or somebody stopped it
	[ -f "$f" ] && ! grep -a -q "^RESULT" "$f" && x=$(grep -a "^===== .*: RUNNING" "$f" | tail -1 | sed 's/^===== \(.*\): RUNNING.*/\1/') && [ -n "$x" ] && DIED="$DIED $x"; done
U=${SUDO_USER:-}; { [ -n "$U" ] && [ "$U" != root ]; } || U=$(stat -f %Su /dev/console); I=$(id -u "$U") && [ "$I" != 0 ] || { echo "nobody is logged in on the screen"; exit 1; }
S=$(date +%m%d-%H%M%S); N=metal-$S.txt; R="$D/$N"; O="$D"
( echo > "$R" ) 2>/dev/null || { R=/private/var/root/$N; O=/private/var/root; echo > "$R" || exit 1; echo "The stick cannot be written: the results go to $R"; }
T=/private/tmp/metal.$$; mkdir -m 755 "$T" && cp -X "$D"/bin/* "$T/" && chmod 755 "$T"/* && tar xzf "$D/cases.tgz" -C "$T" && chown -R "$U" "$T" || { echo "no room for the test programs"; exit 1; }
save() { echo "$*" >> "$R"; sync; }
xids() { dmesg 2>/dev/null | grep -a -c "Xid"; }
kernel() { dmesg 2>/dev/null | grep -a "nvclean\|NVRM\|Xid\|anathema-mnub" | tail -n "$1" >> "$R"; sync; }
ws() { pgrep -x WindowServer | paste -sd' ' -; }
as() { launchctl asuser "$I" sudo -u "$U" env ANATHEMA_METAL=1 ANATHEMA_METAL_VK="$GPU" "$@"; }
SUM=; BAD=; X0=$(xids); WS=$(ws)
run() { # LIMIT NAME COMMAND...: 0 right, 1 wrong; what it printed is in $T/out
	max=$1; n=$2; shift 2; printf '%s: ' "$n" >> "$R"; sync
	( cd "$T" && "$@" ) > "$T/out" 2>&1 < /dev/null & p=$!; t=0
	while kill -0 $p 2>/dev/null && [ $t -lt $((max * 5)) ]; do sleep 0.2; t=$((t + 1)); done
	if kill -0 $p 2>/dev/null; then pkill -9 -U "$I" -f "^$T/" ; kill -9 $p; wait $p 2>/dev/null; BAD="$n did not end in $max s"; save "NO END after $max s"; cat "$T/out" >> "$R"; return 1; fi
	wait $p; e=$?; [ "$(xids)" -gt "$X0" ] && BAD="$n: the card reported an error (Xid)"
	[ $e = 100 ] && BAD="$n: no Metal device"; [ $e -gt 128 ] && echo "ended with $e" >> "$T/out"
	grep -a -q "device lost\|DEVICE_LOST\|device removed" "$T/out" && [ $e != 0 ] && BAD="$n: the program lost the card"
	return $e; }
ok=0; no=0; nos=
note() { # RESULT TEXT
	if [ "$1" = 0 ]; then ok=$((ok + 1)); save "ok   $2"; else no=$((no + 1)); nos="$nos $n"; save "FAIL $2"; [ -s "$T/out" ] && tail -n 12 "$T/out" | cut -c1-400 >> "$R"; sync; fi; }
line() { grep -a "^PASS\|^FAIL" "$T/out" | tail -1 | cut -c6-200; }
many() { [ -z "$GO" ] && [ $no -ge 5 ] && save "5 wrong results: the rest of this part is left out"; } # true: enough
one() { l=$1; shift; run "$l" "$@"; r=$?; note $r "$(line)"; [ -z "$BAD" ] && ! many; }
part() {
	[ -n "$BAD" ] && { SUM="$SUM
$(printf '%-8s not run' "$1")"; return; }
	case " $DIED " in *" $1 "*) SUM="$SUM
$(printf '%-8s left out: the last run ended in it. To run it: sudo sh %s %s' "$1" "$0" "$1")"; save "===== $1: left out, the last run ended in it"; return;; esac
	[ -n "$ANY" ] && [ -z "$GO" ] && [ "$1" != desktop ] && { SUM="$SUM
$(printf '%-8s not run, because a part before it failed' "$1")"; return; }
	P=$1; ok=0; no=0; nos=; more=; printf '%-8s ... ' "$P"; save ""; save "===== $P: RUNNING"
	case $P in
	state)
		: > "$T/out"; n=bootline; sysctl -n kern.bootargs | tr ' ' '\n' | grep -q '^anametal=1$'; note $? "anametal=1 is on the boot line"
		n=service; ioreg -r -c AnathemaMetalNub -d 1 > "$T/out"; p=$(sed -n 's/.*\/\(AnathemaMetal-[0-9a-f]*\)\.bundle\/Contents\/Info\.plist$/\1/p' "$D/sums"); grep -q "\"MetalPluginName\" = \"$p\"" "$T/out"; note $? "the kernel names this build's Metal layer (AnathemaMetalNub, $p)"
		[ "$GPU" != NVIDIA ] || { n=driver; ioreg -r -c NVCleanGPU -d 1 > "$T/out"; grep -q NVCleanGPUUp "$T/out"; note $? "NVClean has the card up"; }
		n=files; sh "$D/i" check > "$T/out" 2>&1; note $? "the installed files are right"; [ $no = 0 ] || BAD="something is missing, see above";;
	gate)
		run 60 "not asked for" launchctl asuser "$I" sudo -u "$U" "$T/mtldevs"; grep -q "^MTLCreateSystemDefaultDevice -> nil" "$T/out"; note $? "a program that does not ask for it gets no Metal device"
		[ -z "$BAD" ] && { run 60 "asked for" as ANATHEMA_METAL_LOG=1 "$T/mtldevs"; cat "$T/out" >> "$R"; ! grep -q "^MTLCreateSystemDefaultDevice -> nil" "$T/out" && grep -q "Vulkan device: .*$GPU" "$T/out"; r=$?
			more=$(sed -n "s/.*Vulkan device: \(.*\), subgroups.*/\1/p" "$T/out" | head -1); note $r "a program that asks gets: $more"; [ $r = 0 ] || BAD="no Metal device of the card"; };;
	compute) for c in "$T"/cases/*/case.mf; do n=$(basename "$(dirname "$c")"); one 60 "$n" as "$T/mtltest" "$c" || break; done;;
	runtime) for c in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 42 44 56; do one 90 "$c" as "$T/rttest" $c || break; done;;
	render) for c in tri g1 stagein wind path tex t2 fconst linked selfread queuespi texperf surfperf perf; do # one name can be many cases
			run 90 "$c" as "$T/r2test" -n 1000 $c; r=$?; save ""; grep -a "^PASS\|^FAIL\|^time" "$T/out" | cut -c1-240 >> "$R"
			a=$(grep -a -c "^PASS" "$T/out"); b=$(grep -a -c "^FAIL" "$T/out"); ok=$((ok + a)); no=$((no + b)); [ "$b" = 0 ] || nos="$nos $c"
			if [ $r != 0 ] && [ "$b" = 0 ]; then no=$((no + 1)); nos="$nos $c"; tail -n 12 "$T/out" | cut -c1-400 >> "$R"; fi; sync; [ -z "$BAD" ] && ! many || break; done;;
	picture) run 60 mtlpic as "$T/mtlpic" "$T/pic.png" 1920 1080; r=$?; note $r "$(grep -a "^pic" "$T/out" | tail -1)"; [ -s "$T/pic.png" ] && cp -X "$T/pic.png" "$O/metal-$S.png" && more="metal-$S.png";;
	window) run 60 mtlwin as "$T/mtlwin" --seconds 10 --size 1280x800; r=$?; cat "$T/out" >> "$R"; note $r "a window for 10 s"; more=$(grep -a -i "fps\|frames" "$T/out" | tail -1 | cut -c1-90);;
	speed) for c in compute draw; do run 120 "$c" as "$T/mtlbench" $c; r=$?; save ""; grep -a "^bench" "$T/out" >> "$R"; note $r "mtlbench $c"; [ -z "$BAD" ] || break; done;;
	ending) for c in 41 43; do one 90 "$c" as "$T/rttest" $c || break; done;; # late on purpose: a program too long for the watchdog, one that ends with work on the card
	desktop) : > "$T/out"; n=windowserver; w=$(ws); [ -n "$w" ] && [ "$w" = "$WS" ]; note $? "WindowServer never restarted ($WS, now $w)"
		n=software; ! lsof -p "$(echo $w | tr ' ' ,)" 2>/dev/null | grep -q "libanametal\|libvulkan"; note $? "the desktop is still drawn by the processor (no Metal layer in WindowServer)";;
	esac
	w="$ok passed, $no failed"; [ $no = 0 ] && [ -z "$BAD" ] && w="PASS  $w" || w="FAIL  $w:$nos"; [ -n "$more" ] && w="$w ($more)"; [ -n "$BAD" ] && w="$w; STOPPED: $BAD"
	echo "$w" | cut -c1-150; save "===== $P: $w"; [ -n "$BAD" ] && kernel 60
	[ $no = 0 ] && [ -z "$BAD" ] || ANY=1
	SUM="$SUM
$(printf '%-8s %s' "$P" "$(echo "$w" | cut -c1-150)")"; }
ANY=
caffeinate -d -i -u -t 3600 -w $$ > /dev/null 2>&1 &     # a sleeping or locked screen would show nothing of the window
save "Metal on NVK on NVClean, $(date -u '+%Y-%m-%d %H:%M:%S') UTC, macOS $(sw_vers -buildVersion), as $([ "$I" -ge 500 ] && echo "the logged-in user" || echo "uid $I")"
save "driver: $(tail -1 /private/var/db/nvclean.history 2>/dev/null | sed 's/ *$//')"
save "files: $(cut -c1-12,65- "$D/sums" | awk '{print $1, $2}' | sed 's/ .*\// /' | grep "dylib\|AnathemaMetalGate" | paste -sd';' -)"
for p in $PARTS; do part "$p"; done
save ""; save "===== the driver's last messages"; kernel 40
{ echo; echo "RESULT $([ -n "$ANY$BAD" ] && echo FAIL || echo PASS)$SUM"; } > "$T/sum"
cat "$T/sum" >> "$R"; sync; cat "$T/sum"; echo; echo "All of it is in $R"
rm -rf "$T"; [ -z "$ANY$BAD" ]
