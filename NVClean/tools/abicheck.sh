#!/bin/bash
# abicheck.sh [DRIVER_HEADER LAYER_HEADER]: NVClean and the Metal layer each keep a copy of the GPU interface's header (the layer is built
# alone). They must be the same, and a number keeps its meaning for ever: two additions once took the same number 1.4 (METAL_OFF
# here, the busy marks there), and WindowServer waited for the card at every picture. abinumbers.txt holds the numbers given out so
# far: a new one is a new line at the end of both, an old line never changes.
# SPDX-License-Identifier: MIT
H=$(cd "$(dirname "$0")/.." && pwd); D=${1:-$H/src/uapi/AnathemaGPU.h}; L=${2:-$H/../../metal/runtime/agpu.h}; N=$H/tools/abinumbers.txt
no() { echo "abicheck: FAILED, $*" >&2; exit 1; }
[ -f "$D" ] && [ -f "$L" ] && [ -s "$N" ] || no "a file is missing: $D $L $N"
# the layer's copy starts with two lines that say so
diff -u "$D" <(tail -n +3 "$L") || no "the driver and the Metal layer mean different things: copy the driver's header over"
list=$(sed -n 's/^ \* \(1\.[0-9]\)/\1/p' "$D")
diff -u "$N" - <<<"$list" || no "the list of interface numbers is not abinumbers.txt: old lines stay as they are, a new one goes into both"
i=0; while read -r n names; do i=$((i + 1)); [ "$n" = "1.$i" ] && [ -n "$names" ] || no "line $i of the list is \"$n $names\""; done <<<"$list"
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
{ echo '#include <stdint.h>'; echo "#include \"$(cd "$(dirname "$D")" && pwd)/$(basename "$D")\""; echo "_Static_assert(AGPU_ABI_MAJOR == 1 && AGPU_ABI_MINOR == $i, \"AGPU_ABI_MINOR is not the last number of the list\");"
  while read -r n names; do for x in $names; do echo "_Static_assert(${x%=*} == ${x#*=}, \"$n $x\");"; done; done <<<"$list"; } > "$T/t.c"
cc -std=gnu11 -fsyntax-only "$T/t.c" || no "a name of the list has another value"
echo "abicheck: ok, $i numbers"
