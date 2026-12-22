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
# with AddressSanitizer and UBSan where the compiler has them (Apple's clang has no -fsanitize=address for every
# target, e.g. some macOS setups): then the build goes on without them and says so. ANX_SANITIZE=1 (CI) makes that an
# error instead.
build() {
	local out=$1; shift
	if $cc $flags -fsanitize=address,undefined -o "$out" "$@" 2>/dev/null; then return; fi
	[ "${ANX_SANITIZE:-}" != 1 ] || { echo "tests/run.sh: $cc cannot build $(basename "$out") with the sanitizers" >&2; exit 1; }
	echo "tests/run.sh: WARNING: $(basename "$out") built WITHOUT the sanitizers ($cc has no -fsanitize=address,undefined here)" >&2
	$cc $flags -o "$out" "$@"
}
build "$T/tc" "$H/trustcache_test.c" "$H/../trustcache.c"
"$T/tc" "$@"
# Developer ID / App Store check (devid.c) on signatures made with our own throwaway root (mkdevid.py, needs `cryptography`)
python3 -I "$H/mkdevid.py" "$T/devid"
build "$T/dv" "$H/devid_test.c" "$H/../devid.c" "$H/../trustcache.c"
"$T/dv" "$T/devid"
# the AMFI interface's answers (amfi_rules.c) against a made-up kernel
build "$T/ar" "$H/amfi_rules_test.c" "$H/../amfi_rules.c"
"$T/ar"
