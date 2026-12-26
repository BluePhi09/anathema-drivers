#!/bin/bash
# what azalia/ makes of the ALC1220 (test/alc1220.txt), without a machine: run.sh [CODEC_DUMP] prints it for another codec
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir "$T/IOKit"
printf '#include <stdint.h>\n#include <stdio.h>\n#define IOLog (printf)\n#define IODelay(x) (void)(x)\n' >"$T/IOKit/IOLib.h"
${CC:-cc} -w -g -fsanitize=address,undefined -fno-sanitize-recover=all -D_GNU_SOURCE -I"$T" -I"$H/../azalia" -o "$T/t" "$H/codec_dump.c" "$H/../azalia/azalia_codec.c" "$H/../azalia/azalia_widget.c"
# the tool frees nothing, as the driver keeps a codec for as long as it runs: no leak check
ASAN_OPTIONS=detect_leaks=0 "$T/t" "${1:-$H/alc1220.txt}" >"$T/out"; cat "$T/out"
[ $# -gt 0 ] && exit
for want in "init 0: Realtek ALC1220" "out 14 dac 02" "out 15 dac 03" "out 16 dac 04" "out 1b dac 05" "in 18 adc 08" \
            "dacs0: 02 04 03 05" "dacs1: 06" "fhp 1b dac 05" "volume group: 02 05 14 1b"; do
  grep -q "^$want" "$T/out" || { echo "FAILED: no '$want'" >&2; exit 1; }
done
# every widget is as it was before the sleep
if ! diff <(sed -n '/^mixers/,/^resume/p' "$T/out" | grep cfg) <(sed -n '/^resume/,$p' "$T/out" | grep cfg) >&2; then echo "FAILED: the codec is not the same after a sleep" >&2; exit 1; fi
echo "ok"
