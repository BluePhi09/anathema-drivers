#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test" "$tmp/probe.o" "$tmp/IOKit/IOReturn.h"; rmdir "$tmp/IOKit" "$tmp"' EXIT
mkdir "$tmp/IOKit"
echo 'typedef int IOReturn;' > "$tmp/IOKit/IOReturn.h"
flags=(-Wall -Wextra -Werror -I"$tmp")
"${CC:-cc}" -std=gnu11 "${flags[@]}" -c probe/radeon_probe.c -o "$tmp/probe.o"
for test in sdma scanout mapped radeon_copy; do
    "${CXX:-c++}" -std=gnu++17 -fno-rtti -fno-exceptions "${flags[@]}" "tests/${test}_test.cpp" "$tmp/probe.o" -o "$tmp/test"
    "$tmp/test"
done
