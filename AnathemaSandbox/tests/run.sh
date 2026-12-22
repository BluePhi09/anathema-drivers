#!/bin/bash
# builds the host tests (unimpl_test.c includes unimpl.c; calls_test.c the pure interface parts) and runs them
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
for t in unimpl_test calls_test procs_test sbeval_test ext_test; do
  ${CC:-cc} -Wall -Werror -o "$T/$t" "$H/$t.c"
  "$T/$t"
done
