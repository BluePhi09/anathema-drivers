#!/bin/bash
# AnathemaSD's portable part on a desk: the tests, then the same tests over deliberate mistakes, each of which must be caught.
# RUN='nice -n 39 chrt -b 0' in front of every program, JOBS at once (3), LIMIT seconds of processor time for each: a busy PC must not make a mistake look caught.
set -e
cd "$(dirname "$0")"; O=$(mktemp -d "${TMPDIR:-/var/tmp}/anasd.XXXXXX"); trap 'rm -r -- "$O"' EXIT
CXX="$RUN ${CXX:-g++} -std=gnu++17 -O1 -g -Wall -Wextra -Wno-misleading-indentation -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined"
for k in sd:sdhc rtsx:rtsx witness:witness; do $CXX test_${k%:*}.cpp ../src/${k#*:}.cpp ../src/sdcard.cpp -o "$O/t"; timeout 300 $RUN "$O/t"; done
[ "$1" = quick ] && exit 0
SAN="-fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined"; CXX="${CXX%% -fsan*}"
one() { # NUMBER FILE FROM TO: one line about one mistake
	local d="$O/$1" t=sd h=sdhc s= r=0 more= k
	mkdir -p "$d/src" "$d/tests"; cp ../src/* "$d/src/"; cp test_*.cpp faults.h "$d/tests/"
	python3 -I - "$d/src/$2" "$3" "$4" <<'P' || { echo "DOESN'T FIT ANY MORE: $3"; return; }
import sys
p, a, b = sys.argv[1:]; a, b = a.replace('\\n', '\n').replace('\\t', '\t'), b.replace('\\n', '\n').replace('\\t', '\t'); s = open(p).read()
sys.exit(1) if s.count(a) < 1 else open(p, 'w').write(s.replace(a, b, 1))
P
	[ "$2" = rtsx.cpp ] && t=rtsx h=rtsx; [ "$2" = witness.cpp ] && t=witness h=witness s=$SAN      # its mistakes are mostly steps past an end
	case $2 in sdcard.*) more=rtsx:rtsx;; esac
	for k in $t:$h ${more}; do      # the part both kinds share: what one test lets through, the other may catch
		(cd "$d/tests" && $CXX $s test_${k%:*}.cpp ../src/${k#*:}.cpp ../src/sdcard.cpp -o m 2>m.log) || { echo "DOESN'T COMPILE: $3 -> $4"; return; }
		(cd "$d/tests" && ulimit -t "${LIMIT:-60}"; $RUN ./m >m.log 2>&1) || { r=$?; break; }
	done
	case $r in 0) echo "NOT CAUGHT: $3 -> $4";; 137|152) echo "caught, never ends: $3";; *) echo "caught: $3";; esac
	rm -- "$d/tests/m"
}
n=0
while IFS=$'\t' read -r file from to; do
	[ -n "$file" ] || continue
	n=$((n + 1)); one $n "$file" "$from" "$to" >> "$O/log" &
	while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-3}" ]; do wait -n || true; done
done < mistakes.txt
wait; cat "$O/log"; echo "$n mistakes, $(grep -c '^caught' "$O/log") caught"
[ "$(grep -c '^caught' "$O/log")" = $n ]
