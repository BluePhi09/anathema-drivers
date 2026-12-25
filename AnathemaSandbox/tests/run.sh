#!/bin/bash
# builds the host tests (unimpl_test.c includes unimpl.c; calls_test.c the pure interface parts; kext_test.c sandbox.c
# itself on a fake kernel) and runs them, with
# AddressSanitizer and UBSan where the compiler has them (ANX_SANITIZE=1: fail when it has not)
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
san="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined"
echo 'int main(void) { return 0; }' >"$T/probe.c"
if ! ${CC:-cc} $san -o "$T/probe" "$T/probe.c" 2>/dev/null; then
  [ "${ANX_SANITIZE:-}" != 1 ] || { echo "tests/run.sh: no sanitizers in ${CC:-cc}" >&2; exit 1; }
  echo "tests/run.sh: WARNING: tests built WITHOUT the sanitizers" >&2
  san=
fi
for t in unimpl_test calls_test procs_test sbeval_test ext_test limits_test kext_test; do
  ${CC:-cc} -Wall -Wno-unknown-pragmas -Werror $san -pthread -I"$H/fake" -o "$T/$t" "$H/$t.c"
  "$T/$t"
done
