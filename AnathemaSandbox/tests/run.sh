#!/bin/bash
# builds tests/unimpl_test.c (which includes unimpl.c) on the host and runs it
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
${CC:-cc} -Wall -Werror -o "$T/t" "$H/unimpl_test.c"
"$T/t"
