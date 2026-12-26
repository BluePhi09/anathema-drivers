#!/bin/bash
# test_driver.sh [CASE ...]: AnathemaPS2.cpp itself as a program, on a made-up IOKit (../shared/test_iokit.h) and a made-up
# keyboard controller (test_driver.cpp). SRC=DIR: the driver in another folder
set -euo pipefail
cd "$(dirname "$0")"
SRC=$(cd "${SRC:-.}" && pwd); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit/acpi" "$O/IOKit/hid" "$O/pexpert"
for h in $(sed -n 's/^#include <\(.*\)>/\1/p' "$SRC/AnathemaPS2.cpp"); do : > "$O/$h"; done
sed -e 's/^class AnathemaPS2 : public IOService {/&\npublic:/' -e '/^static inline .* \(inb_\|outb_\)(/d' -e "s|#include \"\(.*\)\"|#include \"$SRC/\1\"|" "$SRC/AnathemaPS2.cpp" > "$O/driver.inc"
${CXX:-clang++} -std=gnu++17 -g -O1 -Wall -Wno-unused-parameter -Wno-unused-function -Wno-inconsistent-missing-override \
    -Wno-unused-private-field -fsanitize=address,undefined -fno-sanitize=vptr -I"$O" -o "$O/t" test_driver.cpp -pthread
${KEEP:+cp "$O/t" "$KEEP"}
timeout 100 "$O/t" "$@"
