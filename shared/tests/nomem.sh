#!/bin/bash
# nomem.sh [NAME ...]: fault case 8 of the small drivers on ../test_nomem.h: every request for memory refused in turn, in
# the driver's own source, as a program. SRC=FILE: another version of that driver (one NAME). Touches no hardware.
set -euo pipefail
cd "$(dirname "$0")"; K=$(cd ../.. && pwd)
O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
F="-std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=vptr,function"
declare -A DIR=([usbconsole]=AnathemaUSBConsole [usbmap]=AnathemaUSBMap [cppc]=AnathemaCPPC)
rc=0
for n in "${@:-usbconsole usbmap cppc}"; do for n in $n; do
  d=$K/${DIR[$n]}; src=${SRC:-$d/${DIR[$n]}.cpp}; mkdir -p "$O/$n"
  # Apple's headers are empty, ../test_iokit.h stands for them all
  sed -nE 's/^#include <([^>]*\/[^>]*)>.*/\1/p' "$src" | while read -r h; do mkdir -p "$O/$n/$(dirname "$h")"; : > "$O/$n/$h"; done
  # the processor's own instructions go (but for cppc.h's question who made it), and an address here is no kernel's
  sed 's/^    __asm__.*cpuid.*/    r[0] = 0x80000008; r[1] = leaf ? 1u << 27 : 0x68747541;/; /__asm__/d; s/< 0xffffff8000000000ull/< 4096/' "$src" > "$O/$n/driver.inc"
  ${CXX:-clang++} $F -I"$O/$n" -I"$d" -o "$O/$n/t" "nomem_$n.cpp"
  ASAN_OPTIONS=detect_leaks=0 "$O/$n/t" || { rc=1; echo "$n: FAILED"; }
done; done
exit $rc
