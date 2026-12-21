#!/bin/bash
# builds tests/quarantine_test.c against quarantine.c on the host (no kernel headers: tests/run.sh gives the few mach
# types it uses) and runs it
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir "$T/mach"
printf '#include <stdint.h>\n#include <stddef.h>\ntypedef uint64_t user_addr_t;\ntypedef int kern_return_t;\ntypedef void *task_t;\n#define KERN_SUCCESS 0\n' >"$T/mach/mach_types.h"
${CC:-cc} -Wall -Werror -Wno-unused-function -I"$T" -o "$T/t" "$H/quarantine_test.c"
"$T/t"
