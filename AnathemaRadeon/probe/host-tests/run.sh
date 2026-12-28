#!/bin/bash
# Host tests for the parser (radeon_probe.c) with ASan/UBSan. usage: tools/m27/kext/AnathemaRadeon/probe/host-tests/run.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); out=$(mktemp -d)
clang -std=gnu11 -Wall -Wextra -Wno-gnu-empty-struct -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$here/.." "$here/test.c" "$here/../radeon_probe.c" -o "$out/test"
"$out/test"; rm -rf "$out"
