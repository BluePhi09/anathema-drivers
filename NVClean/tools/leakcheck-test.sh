#!/usr/bin/env bash
# leakcheck.sh finds what it is there for, and nothing else
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
mkdir -p "$d/a" "$d/b/.git/logs"; echo "0 1 ann <ann@my-pc> clone" > "$d/b/.git/logs/HEAD"; echo 'the root of the tree' > "$d/a/x.c"; echo 'an Underflow' > "$d/b/y.c"; r=0
t() { # wanted exit code, names, text in the binary
	printf 'something\0%s\0' "$3" > "$d/bin"; local e=0; LEAK_NAMES=$2 bash "$T/leakcheck.sh" "$d/bin" "$d/a" "$d/b" /opt/build / > /dev/null 2>&1 || e=1
	[ $e = "$1" ] || { echo "FAILED: exit $e for names '$2' and '$3'"; r=1; }
}
t 0 "ann flow" "Display Underflow"
t 1 "ann flow" "(ann@flow) 2026"
t 1 "ann my-pc" "built on my-pc"
t 0 "root my-pc" "the root of it"
t 1 "root my-pc" "root@my-pc"
t 1 "root my-pc" "/opt/build/x.c"
t 1 "root my-pc" "/home/somebody/x.c"
t 0 "ann my-pc" "https://a/b"
[ $r = 0 ] && echo "leakcheck: ok"; exit $r
