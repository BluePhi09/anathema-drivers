#!/bin/bash
# SPDX-License-Identifier: MIT
# Host tests for the parser (radeon_probe.c) with ASan/UBSan. usage: tools/m27/kext/AnathemaRadeon/probe/host-tests/run.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); out=$(mktemp -d)
clang -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  "$here/dcn32_log.c" -o "$out/dcn32-log"
"$out/dcn32-log"
clang -std=gnu11 -Wall -Wextra -Wno-gnu-empty-struct -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$here/.." "$here/test.c" "$here/../radeon_probe.c" -o "$out/test"
"$out/test"
clang -std=gnu11 -Wall -Wextra -Wno-gnu-empty-struct -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  -DRADEON_P0_APERTURE_ONLY=1 -I"$here/.." "$here/test.c" "$here/../radeon_probe.c" -o "$out/aperture"
"$out/aperture"
clang -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  "$here/xtx_firmware.c" -o "$out/xtx-fw"
"$out/xtx-fw"
clang -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  "$here/xtx_smu_plan.c" -o "$out/xtx-plan"
"$out/xtx-plan"
rm -rf "$out"
