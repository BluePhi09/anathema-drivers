#!/bin/bash
# Host tests: run.sh [FIRMWARE [seeds]]   (see oracle/run.sh for the folder; without it only the files made by hand)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -r -- "$tmp"' EXIT
for t in hand btfw; do
	${CC:-gcc} -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-format-truncation \
	    -o "$tmp/$t" "$here/test_$t.c" "$here/model.c" "$here"/../btfw.c "$here"/../btfw_intel.c "$here"/../btfw_rtl.c
done
"$tmp/hand"
[ $# -gt 0 ] || exit 0
for s in $(seq 1 "${2:-1}"); do "$tmp/btfw" "$1" "$here/expected.txt" "$s"; done
