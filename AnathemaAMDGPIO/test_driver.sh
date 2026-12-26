#!/bin/bash
# test_driver.sh: amdgpio.cpp itself as a program, on a made-up IOKit (../shared/test_iokit.h): a start that fails at each
# place, two first clients, a chip that does not answer, wrong reads, lost writes, an unload. SRC=DIR: the driver in another folder
set -euo pipefail
cd "$(dirname "$0")"
SRC=$(cd "${SRC:-.}" && pwd); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit/acpi"
for h in $(sed -n 's/^#include <\(IOKit.*\)>/\1/p' "$SRC/amdgpio.cpp"); do : > "$O/$h"; done
sed -e 's/acpi->evaluateInteger/static_cast<Nub *>(provider)->evaluateInteger/; s/nub->getProperty(gIOInterruptSpecifiersKey)/specsOf(nub)/; s/provider->\(mapDevice\|getRegistryEntryID\)/static_cast<Nub *>(provider)->\1/' \
    -e 's/return \*(volatile uint32_t \*)(sc_base + off)/return chipRead(off)/; s/\*(volatile uint32_t \*)(sc_base + off) = v/chipWrite(off, v)/' \
    -e 's/^class AnathemaAMDGPIO : .* {/&\npublic:/' -e "s|#include \"\(.*\)\"|#include \"$SRC/\1\"|" "$SRC/amdgpio.cpp" > "$O/driver.inc"
${CXX:-clang++} -std=gnu++17 -g -O1 -Wall -Wno-unused-function -Wno-format -Wno-inconsistent-missing-override -Wno-unused-private-field \
    -fsanitize=address,undefined -fno-sanitize=vptr,alignment -I"$O" -o "$O/t" test_driver.cpp -pthread
ASAN_OPTIONS=detect_leaks=0 timeout 100 "$O/t"      # it stays in the kernel for ever; the test counts itself
