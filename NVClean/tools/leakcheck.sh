#!/usr/bin/env bash
# leakcheck.sh BINARY SOURCES1 SOURCES2 PATH...: no build path and no user or host name may be in a binary that is handed on.
# A name counts as a whole word only: on a computer called "flow" the build stopped at NVIDIA's own "Underflow". Where the sources
# have the word themselves (a user called root or test), it says nothing about this computer, and the paths have to do.
# Not in .git: a clone's log has the name of whoever cloned it.
# LEAK_NAMES="a b": other names than this computer's, for the test (leakcheck-test.sh)
set -euo pipefail
bin=$1 src=("$2" "$3"); shift 3
all=$(mktemp); trap 'rm -f "$all"' EXIT
strings -a "$bin" > "$all"
[ -s "$all" ] || { echo "leakcheck: no text in $bin" >&2; exit 1; }
bad=0
look() { local hit; hit=$(grep "$@" "$all" | head -5 || true); [ -z "$hit" ] || { echo "build paths or names in the binary:" >&2; echo "$hit" >&2; bad=1; }; }
look -E '/home/|/Users/|/mnt/'
for p in "$@"; do [ "${#p}" -lt 2 ] || look -F -e "$p"; done
for n in ${LEAK_NAMES-$(id -un) $(uname -n)}; do
	if grep -rqwF --exclude-dir=.git -e "$n" "${src[@]}"; then echo "leakcheck: the sources have the word \"$n\" too, only paths are looked for"; else look -wF -e "$n"; fi
done
exit $bad
