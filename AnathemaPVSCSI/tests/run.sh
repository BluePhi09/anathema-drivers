#!/bin/bash
# AnathemaPVSCSI's portable part on a desk: the tests, then the same tests over deliberate mistakes, each of which must be caught.
set -e
cd "$(dirname "$0")"; O=$(mktemp -d "${TMPDIR:-/var/tmp}/anapv.XXXXXX"); trap 'rm -r -- "$O"' EXIT
LOW="nice -n 39"; command -v chrt >/dev/null && LOW="$LOW chrt -b 0"      # in front of every program: a nice further out can be undone
CXX="$LOW ${CXX:-g++} -std=gnu++17 -g -pthread -Wno-format-zero-length"
$CXX -O1 -Wall -Wextra -fsanitize=address,undefined test_pvscsi.cpp ../src/pvscsi.cpp -o "$O/t"
$LOW timeout 200 "$O/t"; GLIBC_TUNABLES=glibc.malloc.perturb=165 $LOW timeout 200 "$O/t"
# as the kext is built: clang at -O2 takes liberties that g++ at -O1 doesn't
$LOW clang++ -std=gnu++17 -O2 -pthread -w test_pvscsi.cpp ../src/pvscsi.cpp -o "$O/t2"; $LOW timeout 200 "$O/t2"
[ "$1" = quick ] && exit 0
one() {	# number, line of mistakes.txt: file, what to replace, what by
	IFS=$'\001' read -r file from to <<<"${2//$'\t'/$'\001'}"
	mkdir -p "$O/$1/src" "$O/$1/tests"; cp ../src/* "$O/$1/src/"
	python3 -I - "$O/$1/src/$file" "$from" "$to" <<'P' || { echo "DOESN'T FIT ANY MORE: $from"; return 0; }
import sys
p, a, b = sys.argv[1:]; a, b = (x.replace('\\n', '\n').replace('\\t', '\t') for x in (a, b)); s = open(p).read()
sys.exit(1) if not a or s.count(a) < 1 else open(p, 'w').write(s.replace(a, b, 1))
P
	$CXX -O0 -I "$O/$1/tests" "$O/$1/tests/t.cpp" "$O/$1/src/pvscsi.cpp" -o "$O/$1/m" 2>"$O/$1/err" || { echo "DOESN'T COMPILE: $from -> $to"; return 0; }
	if ($LOW timeout 60 "$O/$1/m") >"$O/$1/log" 2>&1; then echo "NOT CAUGHT: $from -> $to"; else echo "caught: $from [$(grep -ao 'FAIL [a-z]*' "$O/$1/log" | head -1)]"; fi
}
n=0
while IFS= read -r line; do
	[ -n "$line" ] || continue; n=$((n + 1)); mkdir -p "$O/$n/tests"; cp test_pvscsi.cpp "$O/$n/tests/t.cpp"
	while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-3}" ]; do wait -n || true; done
	one "$n" "$line" >>"$O/out" 2>/dev/null &
done < mistakes.txt
wait; cat "$O/out"; echo "$n mistakes, $(grep -c '^caught' "$O/out") caught"; ! grep -qv '^caught' "$O/out"
