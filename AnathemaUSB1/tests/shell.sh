#!/bin/bash
# Host test of AnathemaUSB1.cpp with every allocation refused once. ./shell.sh; V=1 shows the driver's log; SRC=FILE another AnathemaUSB1.cpp
set -e -o pipefail
cd "$(dirname "$0")"
out=${OUT:-$(mktemp -d)}
sed -E '/^#include <(IOKit|kern)/d; s#"\.\./shared/anx_off.h"#<stdarg.h>#; s#\*\(volatile uint32_t \*\)(\([^;]*getVirtualAddress\(\) \+ [A-Za-z_]+\))#MMIO\1#' "${SRC:-../AnathemaUSB1.cpp}" > "$out/usb1_shell.inc"
[ "$(grep -c MMIO "$out/usb1_shell.inc")" = 3 ] || { echo "the register accesses changed: shell.sh finds not 3 of them"; exit 1; }
mkdir -p "$out/IOKit/pci"; for f in IOKit/pci/IOPCIDevice.h IOKit/IOBufferMemoryDescriptor.h IOKit/IOMessage.h IOKit/IOWorkLoop.h; do : > "$out/$f"; done
W="-std=gnu++17 -Wall -Wextra -Wno-unused-parameter -Wno-class-memaccess -Wno-unknown-warning-option -Wno-unused-function -Wno-overloaded-virtual -Wno-missing-field-initializers"
nice -n 39 clang++ $W -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -I.. -I. -I"$out" shell.cpp shell_model.cpp -o "$out/shell" -pthread
ulimit -c 0; export ASAN_OPTIONS=detect_leaks=0      # the devices of fake.h; what the driver takes is counted by the test
timeout "${LIMIT:-120}" "$out/shell" ${V:+-v}
