#!/bin/bash
# AnathemaSD's portable part on a desk: the tests, then the same tests over deliberate mistakes, each of which must be caught.
set -e
cd "$(dirname "$0")"; O=$(mktemp -d "${TMPDIR:-/var/tmp}/anasd.XXXXXX"); trap 'rm -r -- "$O"' EXIT
CXX="${CXX:-g++} -std=gnu++17 -O1 -g -Wall -Wextra -Wno-misleading-indentation -fsanitize=address,undefined -fno-sanitize=alignment"
for k in sd:sdhc rtsx:rtsx witness:witness; do $CXX test_${k%:*}.cpp ../src/${k#*:}.cpp ../src/sdcard.cpp -o "$O/t"; timeout 120 "$O/t"; done
[ "$1" = quick ] && exit 0
CXX="${CXX%% -fsan*}"; CXX="${CXX/-O1 -g/-O0}"
mkdir "$O/src" "$O/tests"; cp test_*.cpp "$O/tests/"; bad=0
while IFS=$'\t' read -r file from to; do
	[ -n "$file" ] || continue
	cp ../src/* "$O/src/"
	python3 -I - "$O/src/$file" "$from" "$to" <<'P' || { echo "mistake doesn't fit any more: $from"; exit 1; }
import sys
p, a, b = sys.argv[1:]; a, b = a.replace('\\n', '\n').replace('\\t', '\t'), b.replace('\\n', '\n'); s = open(p).read()
sys.exit(1) if s.count(a) < 1 else open(p, 'w').write(s.replace(a, b, 1))
P
	t=sd h=sdhc; [ "$file" = rtsx.cpp ] && t=rtsx h=rtsx; [ "$file" = witness.cpp ] && t=witness h=witness
	(cd "$O/tests" && $CXX test_$t.cpp ../src/$h.cpp ../src/sdcard.cpp -o m 2>m.log) || { echo "doesn't compile: $from -> $to"; exit 1; }
	if (cd "$O/tests" && timeout 10 ./m >m.log 2>&1); then echo "NOT CAUGHT: $from -> $to"; bad=1; else echo "caught: $from"; fi
done < mistakes.txt
exit $bad
