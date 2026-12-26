#!/bin/bash
# test_driver.sh: AnathemaCPPC.cpp itself as a program on ../shared/test_iokit.h: start, sleeps, unload, odd registers.
# SRC=FILE: another version of it. Touches no register of this PC.
set -euo pipefail
cd "$(dirname "$0")"
O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit" "$O/pexpert"; : > "$O/IOKit/IOLib.h"; : > "$O/IOKit/IOService.h"; : > "$O/pexpert/pexpert.h"
sed 's/^    __asm__.*cpuid.*/    r[0] = 0x80000008; r[1] = leaf ? 1u << 27 : 0x68747541;/; /__asm__/d' "${SRC:-AnathemaCPPC.cpp}" > "$O/driver.inc"
${CXX:-clang++} -std=gnu++17 -w -I"$O" -I. -o "$O/t" test_driver.cpp
"$O/t"
