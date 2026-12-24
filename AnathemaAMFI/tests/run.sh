#!/bin/bash
# Host tests: the trust cache (trustcache.c), devid.c, amfi_rules.c, screen.h and launchd_wait.c, with the sanitizers when the compiler has them.
#   tests/run.sh [FILE [HEX | !HEX ...]]   (arguments go to trustcache_test, see its header)
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cc=${CC:-cc}
flags="-std=c11 -O1 -g -Wall -Wextra -Werror"
# with AddressSanitizer and UBSan where the compiler has them (Apple's clang has no -fsanitize=address for every
# target, e.g. some macOS setups): then the builds go on without them and say so. ANX_SANITIZE=1 (CI) makes that an
# error instead. Asked once on an empty program, so a warning in our own code (macOS deprecates sprintf) fails the
# build with its message instead of quietly dropping the sanitizers.
san=-fsanitize=address,undefined
echo 'int main(void) { return 0; }' >"$T/probe.c"
if ! $cc $san -o "$T/probe" "$T/probe.c" 2>/dev/null; then
	[ "${ANX_SANITIZE:-}" != 1 ] || { echo "tests/run.sh: $cc cannot build with the sanitizers" >&2; exit 1; }
	echo "tests/run.sh: WARNING: tests built WITHOUT the sanitizers ($cc has no -fsanitize=address,undefined here)" >&2
	san=
fi
build() {
	local out=$1; shift
	$cc $flags $san -o "$out" "$@"
}
build "$T/tc" "$H/trustcache_test.c" "$H/../trustcache.c"
"$T/tc" "$@"
# Developer ID / App Store check (devid.c) on signatures made with our own throwaway root (mkdevid.py, needs `cryptography`)
python3 -I "$H/mkdevid.py" "$T/devid"
build "$T/dv" "$H/devid_test.c" "$H/../devid.c" "$H/../trustcache.c"
"$T/dv" "$T/devid"
# the exec hook itself (policy.c) against a made-up kernel: a refusal must come with its fatal description
mkdir "$T/sys" "$T/mach"
printf '#include <stdint.h>\n#include <stddef.h>\ntypedef uint64_t user_addr_t;\ntypedef int kern_return_t;\ntypedef void *task_t;\n#define KERN_SUCCESS 0\n' >"$T/mach/mach_types.h"
printf '#define SYSCTL_INT(p, n, name, ...) static int sysctl_##p##_##name\n#define SYSCTL_QUAD SYSCTL_INT\n#define SYSCTL_STRING SYSCTL_INT\n' >"$T/sys/sysctl.h"
build "$T/po" -I"$T" -Wno-unused-parameter -Wno-unused-variable "$H/policy_test.c" "$H/../devid.c" "$H/../trustcache.c"
"$T/po" "$T/devid"
# the AMFI interface's answers (amfi_rules.c) against a made-up kernel
build "$T/ar" "$H/amfi_rules_test.c" "$H/../amfi_rules.c"
"$T/ar"
# both readers of the XML entitlements on the same bytes (xml_walk.h)
build "$T/er" "$H/ents_readers_test.c" "$H/../devid.c" "$H/../trustcache.c" "$H/../amfi_rules.c"
"$T/er"
build "$T/sc" -I"$T" "$H/screen_test.c"
"$T/sc"
build "$T/lw" "$H/launchd_wait_test.c"
"$T/lw"
