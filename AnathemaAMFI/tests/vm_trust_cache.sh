#!/bin/sh
# In-guest test of the build-time trust cache (clean-room spec tests.md T0-T4, T12; T7 is left to a person). Runs as
# root in a test machine built with the trust cache (r273 steps 81 + 70), for example the app-test machine through adb.
# Nothing here changes the system: the copies it makes live in a temporary directory it removes again.
#
# From the host (anthem's adb/push, as the app-test harness uses them; M is the machine):
#   anthem push $M $WORK/trustcache.tsv /private/var/tmp/trustcache.tsv
#   anthem push $M tools/m27/kext/AnathemaAMFI/tests/vm_trust_cache.sh /private/var/tmp/vm_trust_cache.sh
#   # 27.3 ships codesign for arm64 only and the image does not carry it; push an m27aot build of it if needed:
#   #   m27aot $WORK/root27/usr/bin/codesign -o codesign.x86 --portable --rt-objs $WORK/prebuilt/rt \
#   #          --entitlements <(m27aot --dump-ents $WORK/root27/usr/bin/codesign)
#   #   anthem push $M codesign.x86 /private/var/tmp/codesign
#   anthem adb $M "TC_TSV=/private/var/tmp/trustcache.tsv CODESIGN=/private/var/tmp/codesign sh /private/var/tmp/vm_trust_cache.sh"
#
# Prints PASS/FAIL/SKIP per check and exits 1 if anything failed. Run it once on an image built with M27_TRUST_CACHE=0
# too: there T2 must fail (the "before" column of tests.md).
set -u
TC_TSV=${TC_TSV:-/private/var/tmp/trustcache.tsv}
CODESIGN=${CODESIGN:-/usr/bin/codesign}
AIRPORTD=/usr/libexec/airportd
# recompiled programs beside airportd (all in aot_targets.txt)
OTHERS="/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder /System/Library/CoreServices/Dock.app/Contents/MacOS/Dock /usr/bin/log"
T=$(/usr/bin/mktemp -d /private/tmp/anx-tc.XXXXXX) || exit 1
trap '/bin/rm -rf "$T"' EXIT
fails=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; fails=$((fails + 1)); }
skip() { echo "SKIP $*"; }
sc() { /usr/sbin/sysctl -n "$1" 2>/dev/null; }

# ---------------------------------------------------------------- T0: the table is loaded and belongs to this volume
st=$(sc kern.anx_tc_status); n=$(sc kern.anx_tc_entries); u=$(sc kern.anx_tc_uuid)
vol=$(/usr/sbin/diskutil info / | /usr/bin/awk -F': *' '/Volume UUID/ {print $2; exit}')
echo "trust cache: status=${st:-none} entries=${n:-none} uuid=${u:-none} volume=$vol hits=$(sc kern.anx_tc_hits) misses=$(sc kern.anx_tc_misses)"
if [ "$st" = 0 ] && [ "${n:-0}" -gt 0 ]; then pass "T0 table loaded ($n entries)"; else fail "T0 table not loaded (status ${st:-no sysctl})"; fi
if [ -n "$u" ] && [ "$u" = "$vol" ]; then pass "T0 build uuid is this volume's"; else fail "T0 build uuid $u, volume $vol"; fi
if [ -f "$TC_TSV" ]; then
	want=$(/usr/bin/awk -F'\t' '$3 == "m27aot" || $3 == "apple" {n = split($4, a, ","); for (i = 1; i <= n; i++) print a[i]}' "$TC_TSV" | /usr/bin/sort -u | /usr/bin/wc -l | /usr/bin/tr -d ' ')
	[ "$want" = "$n" ] && pass "T0 entry count matches the build report" || fail "T0 $n entries, build report lists $want"
else skip "T0 no $TC_TSV (push the build's trustcache.tsv)"; fi

[ -x "$CODESIGN" ] || { skip "T1-T4, T12: no codesign at $CODESIGN (see the header)"; echo "failures: $fails"; [ $fails = 0 ]; exit; }

cdhash() { "$CODESIGN" -dvvv "$1" 2>&1 | /usr/bin/awk -F= '/^CDHash=/ {print $2; exit}'; }
req() { "$CODESIGN" -v -R="$2" "$1" >"$T/out" 2>&1; echo $?; }

# ---------------------------------------------------------------- T1: the cdhash agrees with the build list
h=$(cdhash "$AIRPORTD")
if [ -f "$TC_TSV" ]; then
	l=$(/usr/bin/awk -F'\t' '$1 == "usr/libexec/airportd" {print $3 " " $4}' "$TC_TSV")
	case "$l" in
	"m27aot 2:$h"*) pass "T1 airportd cdhash $h is the list's" ;;
	*) fail "T1 airportd cdhash $h, list says: $l" ;;
	esac
else skip "T1 no $TC_TSV"; fi

# ---------------------------------------------------------------- T2: anchor apple and the own DR pass
for f in "$AIRPORTD" $OTHERS; do
	[ -f "$f" ] || { skip "T2 no $f"; continue; }
	r=$(req "$f" "anchor apple")
	[ "$r" = 0 ] && pass "T2 anchor apple: $f" || fail "T2 anchor apple: $f (exit $r: $(/usr/bin/head -1 "$T/out"))"
	"$CODESIGN" -v "$f" >"$T/out" 2>&1 && pass "T2 own designated requirement: $f" || fail "T2 own DR: $f ($(/usr/bin/head -1 "$T/out"))"
done
dr=$("$CODESIGN" -d -r- "$AIRPORTD" 2>&1 | /usr/bin/grep 'designated =>')
case "$dr" in *'anchor apple'*) pass "T2 airportd carries Apple's DR: $dr" ;; *) fail "T2 airportd DR: $dr" ;; esac

# ---------------------------------------------------------------- T3: trust is by cdhash, not by path
# file offset of __TEXT,__text in a thin x86_64 Mach-O (little-endian guest; plain od and dd, no developer tools)
u32() { /usr/bin/od -An -tu4 -j "$2" -N4 "$1" | /usr/bin/tr -d ' '; }
str16() { /bin/dd if="$1" bs=1 skip="$2" count=16 2>/dev/null | /usr/bin/tr -d '\000'; }
text_off() {
	ncmds=$(u32 "$1" 16); off=32; i=0
	while [ "$i" -lt "$ncmds" ]; do
		cmd=$(u32 "$1" "$off"); size=$(u32 "$1" $((off + 4)))
		if [ "$cmd" = 25 ] && [ "$(str16 "$1" $((off + 8)))" = __TEXT ]; then
			ns=$(u32 "$1" $((off + 64))); j=0
			while [ "$j" -lt "$ns" ]; do
				s=$((off + 72 + j * 80))
				[ "$(str16 "$1" "$s")" = __text ] && { u32 "$1" $((s + 48)); return 0; }
				j=$((j + 1))
			done
		fi
		off=$((off + size)); i=$((i + 1))
	done
	return 1
}
/bin/cp "$AIRPORTD" "$T/airportd-copy"
r=$(req "$T/airportd-copy" "anchor apple")
[ "$r" = 0 ] && pass "T3 unchanged copy at another path passes" || fail "T3 unchanged copy fails (exit $r)"
/bin/cp "$AIRPORTD" "$T/airportd-x"
if to=$(text_off "$T/airportd-x"); then
	at=$((to + 64))
	b=$(/usr/bin/od -An -tu1 -j "$at" -N1 "$T/airportd-x" | /usr/bin/tr -d ' ')
	printf "\\$(printf %o $(((b + 1) % 256)))" | /bin/dd of="$T/airportd-x" bs=1 seek="$at" conv=notrunc 2>/dev/null
	"$CODESIGN" -s - -f --preserve-metadata=identifier,entitlements,requirements "$T/airportd-x" >"$T/out" 2>&1 ||
		fail "T3 re-signing the tampered copy failed: $(/usr/bin/head -1 "$T/out")"
	echo "tampered copy: byte at $at changed, cdhash $(cdhash "$T/airportd-x") (original $h)"
	r=$(req "$T/airportd-x" "anchor apple")
	[ "$r" != 0 ] && pass "T3 tampered copy fails anchor apple (exit $r)" || fail "T3 tampered copy passes anchor apple"
else fail "T3 no __TEXT,__text in $AIRPORTD"; fi

# ---------------------------------------------------------------- T4: anchor apple generic stays false
r=$(req "$AIRPORTD" "anchor apple generic")
[ "$r" != 0 ] && pass "T4 anchor apple generic still fails (exit $r)" || fail "T4 anchor apple generic passes"

# ---------------------------------------------------------------- T12: an Apple identifier on other code gets nothing
/bin/cp /usr/bin/true "$T/spoof"
"$CODESIGN" -s - -f -i com.apple.airport.airportd "$T/spoof" >"$T/out" 2>&1 || fail "T12 signing failed: $(/usr/bin/head -1 "$T/out")"
r=$(req "$T/spoof" 'identifier "com.apple.airport.airportd" and anchor apple')
[ "$r" != 0 ] && pass "T12 spoofed identifier fails (exit $r)" || fail "T12 spoofed identifier passes"

echo "hits=$(sc kern.anx_tc_hits) misses=$(sc kern.anx_tc_misses)"
echo "T7 (by hand): forget nothing, reboot, join the saved Wi-Fi network; then"
echo "  log show --last 10m --predicate 'subsystem == \"com.apple.securityd\"' | grep -i -e partition -e airportd"
echo "  should show airportd as apple: (not cdhash:) and no -25308; security dump-keychain -a /Library/Keychains/System.keychain"
echo "failures: $fails"
[ "$fails" = 0 ]
