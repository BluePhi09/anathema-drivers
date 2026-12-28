#!/bin/bash
# adacheck: what an Ada card's start gets from the driver, on the build machine: nv_get_firmware out of nv.c against stand-ins, and a card
# that fails its start, by family.c and accelstate.h. usage: run.sh <output folder>
# SPDX-License-Identifier: MIT
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd)
S=$T/../../src
O=$1/adacheck
mkdir -p "$O"
awk 'index($0, "const void *NV_API_CALL nv_get_firmware(") == 1 { p = 1 } p { print } p && /^}/ { found = 1; exit } END { exit !found }' "$S/nvos/nv.c" > "$O/firmware.inc" ||
	{ echo "adacheck: nv_get_firmware is not in nv.c" >&2; exit 1; }
{ echo "#include <stdint.h>"; echo "#include <string.h>"; echo "typedef uint32_t NvU32; typedef uint64_t NvU64;"; echo "#include \"mk.h\""; echo "#include \"nvos/regs.h\""; echo "#include \"nvos/family.c\""; } > "$O/family.c"
cc -std=gnu11 -g -O1 -Wall -DNVC_HOSTCHECK -I"$S" -c -o "$O/family.o" "$O/family.c"
c++ -std=gnu++20 -g -O1 -Wall -Wno-unused-function -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-I"$O" -I"$S" -I"$1/ogkm/src/nvidia/arch/nvalloc/common/inc" -I"$1/ogkm/src/common/sdk/nvidia/inc" -o "$O/adacheck" "$T/adacheck.cpp" "$O/family.o"
"$O/adacheck"
