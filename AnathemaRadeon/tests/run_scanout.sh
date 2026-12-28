#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
mkdir "$tmp/IOKit" "$tmp/sys" "$tmp/linux"
echo '#include <stdint.h>' > "$tmp/linux/types.h"
trap 'rm -f "$tmp/apu" "$tmp/linux/types.h" "$tmp/present_source.inc" "$tmp/read_pipes.inc" "$tmp/replay" "$tmp/test" "$tmp/probe.o" "$tmp/IOKit/IOReturn.h" "$tmp/sys/param.h" "$tmp/sys/systm.h"; rmdir "$tmp/linux" "$tmp/IOKit" "$tmp/sys" "$tmp"' EXIT
echo 'typedef int IOReturn;' > "$tmp/IOKit/IOReturn.h"
flags=(-Wall -Wextra -Werror -I"$tmp")
"${CC:-cc}" -std=gnu11 "${flags[@]}" -c probe/radeon_probe.c -o "$tmp/probe.o"
for test in sdma scanout mapped radeon_copy present_pages; do
    "${CXX:-c++}" -std=gnu++17 -fno-rtti -fno-exceptions "${flags[@]}" "tests/${test}_test.cpp" "$tmp/probe.o" -o "$tmp/test"
    "$tmp/test"
    if [[ $test == radeon_copy ]]; then
        "${CXX:-c++}" -std=gnu++17 "${flags[@]}" tests/xtx_replay.cpp "$tmp/probe.o" -o "$tmp/replay"
        "$tmp/test" --emit-xtx | "$tmp/replay"
        status=0
        "$tmp/test" --emit-apu > "$tmp/apu"
        "$tmp/replay" < "$tmp/apu" || status=$?
        [[ $status == 1 ]] || { echo "unexpected APU replay status $status" >&2; exit 1; }
        if [[ ${1:-} == --xtx-stdin ]]; then "$tmp/replay"; fi
    fi
done
# Only standard C types, formatting and page rounding are needed by the planner.
cat > "$tmp/sys/param.h" <<'STUB'
// SPDX-License-Identifier: MIT
#include <stdint.h>
#define PAGE_SIZE 4096ULL
#define roundup2(v, a) (((v) + (a) - 1) & ~((a) - 1))
STUB
printf '%s\n' '// SPDX-License-Identifier: MIT' '#include <stdio.h>' '#include <string.h>' > "$tmp/sys/systm.h"
"${CC:-cc}" -std=gnu11 "${flags[@]}" tests/desktop_guard.c lkpi/fbguard.c -o "$tmp/test"
"$tmp/test"
"${CC:-cc}" -std=gnu11 "${flags[@]}" tests/guard_read.c -o "$tmp/test"
"$tmp/test"
"${CXX:-c++}" -std=gnu++17 -fno-rtti -fno-exceptions "${flags[@]}" tests/boot_surface_test.cpp "$tmp/probe.o" -o "$tmp/test"
"$tmp/test"

# Compile the real callers with host stand-ins. A renamed or missing function
# must break the build rather than silently falling back to a test copy.
sed -n '/^static struct present_source {/,/^} sources\[/p; /^present_source_for(/,/^}/p' AnathemaRadeon.cpp | sed 's/^present_source_for(/static int present_source_for(/' > "$tmp/present_source.inc"
sed -n '/^read_pipe_reg(/,/^}/p; /^read_pipes(/,/^}/p' xkpi_guard.c | sed 's/^read_/static int read_/' > "$tmp/read_pipes.inc"
"${CXX:-c++}" -std=gnu++17 "${flags[@]}" tests/present_source_test.cpp -o "$tmp/test"
"$tmp/test"
"${CC:-cc}" -std=gnu11 "${flags[@]}" tests/read_pipes.c lkpi/fbguard.c -o "$tmp/test"
"$tmp/test"
