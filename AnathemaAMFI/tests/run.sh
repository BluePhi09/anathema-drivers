#!/bin/bash
# Host tests: tests/quarantine_test.c against quarantine.c (no kernel headers: the few mach types it uses are given
# here), then the trust cache test (trustcache.c), with the sanitizers when the compiler has them.
#   tests/run.sh [FILE [HEX | !HEX ...]]   (arguments go to trustcache_test, see its header)
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir "$T/mach"
printf '#include <stdint.h>\n#include <stddef.h>\ntypedef uint64_t user_addr_t;\ntypedef int kern_return_t;\ntypedef void *task_t;\n#define KERN_SUCCESS 0\n' >"$T/mach/mach_types.h"
${CC:-cc} -Wall -Werror -Wno-unused-function -I"$T" -o "$T/t" "$H/quarantine_test.c"
"$T/t"
cc=${CC:-cc}
flags="-std=c11 -O1 -g -Wall -Wextra -Werror"
if ! $cc $flags -fsanitize=address,undefined -o "$T/tc" "$H/trustcache_test.c" "$H/../trustcache.c" 2>/dev/null; then
	$cc $flags -o "$T/tc" "$H/trustcache_test.c" "$H/../trustcache.c"
fi
"$T/tc" "$@"
# Developer ID / App Store check (devid.c) on signatures made with our own throwaway root (mkdevid.py, needs `cryptography`)
python3 -I "$H/mkdevid.py" "$T/devid"
if ! $cc $flags -fsanitize=address,undefined -o "$T/dv" "$H/devid_test.c" "$H/../devid.c" "$H/../trustcache.c" 2>/dev/null; then
	$cc $flags -o "$T/dv" "$H/devid_test.c" "$H/../devid.c" "$H/../trustcache.c"
fi
"$T/dv" "$T/devid"
# the AMFI interface's answers (amfi_rules.c) against a made-up kernel
if ! $cc $flags -fsanitize=address,undefined -o "$T/ar" "$H/amfi_rules_test.c" "$H/../amfi_rules.c" 2>/dev/null; then
	$cc $flags -o "$T/ar" "$H/amfi_rules_test.c" "$H/../amfi_rules.c"
fi
"$T/ar"
