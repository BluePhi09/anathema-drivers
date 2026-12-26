#!/bin/bash
# test_driver.sh: AnathemaI2CHID.cpp itself as a program, on a made-up IOKit (../shared/test_iokit.h) and a made-up touchpad (test_driver.cpp).
# SRC=DIR: the driver in another folder
set -euo pipefail
cd "$(dirname "$0")"
SRC=$(cd "${SRC:-.}" && pwd); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit/acpi" "$O/IOKit/pci" "$O/IOKit/hid" "$O/kern" "$O/pexpert"
for h in $(sed -n 's/^#include <\(.*\)>/\1/p' "$SRC/AnathemaI2CHID.cpp"); do : > "$O/$h"; done
# the bus is played above the registers, and the test looks into the class
sed -e 's/dw_init(&c->bus/play_init(c, \&c->bus/; s/dw_transfer(&c->bus/play_transfer(c, \&c->bus/' \
    -e 's/^class AnathemaI2CHID : public IOService {/&\npublic:/' -e "s|#include \"\(.*\)\"|#include \"$SRC/\1\"|" \
    "$SRC/AnathemaI2CHID.cpp" > "$O/driver.inc"
${CXX:-clang++} -std=gnu++17 -g -O1 -Wall -Wno-unused-parameter -Wno-inconsistent-missing-override -Wno-unused-private-field \
    -fsanitize=address,undefined -fno-sanitize=vptr -I"$O" -o "$O/t" test_driver.cpp -pthread
timeout 100 "$O/t" "$@"
