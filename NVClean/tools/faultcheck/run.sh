#!/bin/bash
# faultcheck: functions of the IOKit side, taken out of the driver's own sources and run on the build machine against
# stand-ins for the kernel. usage: run.sh <output folder>
# SPDX-License-Identifier: MIT
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd)
S=$T/../../src
O=$1/faultcheck
mkdir -p "$O"
# from the line that begins with $2 to the next "}" in the first column
part() {
	awk -v f="$2" 'index($0, f) == 1 { p = 1 } p { print } p && /^}/ { found = 1; exit } END { exit !found }' "$S/$1" ||
		{ echo "faultcheck: $2 is not in $1" >&2; exit 1; }
}
{
	part kext/mk.cpp "void mk_timer_free("
	part kext/fb.cpp "IOService *NVCleanFB::probe("
	part kext/fb.cpp "IOReturn NVCleanFB::getDDCBlock("
	part kext/gpu.cpp "bool NVCleanGPU::begin("
} > "$O/parts.inc"
c++ -std=gnu++17 -g -O1 -Wall -Wno-format -Wno-unused-function -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$O" -I"$S" -o "$O/faultcheck" "$T/faultcheck.cpp"
"$O/faultcheck"
