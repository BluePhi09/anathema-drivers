#!/bin/bash
# builds and runs open_test.cpp: open.sh OUT [CASE]...   SAN=thread or SAN=address,undefined: with that sanitizer. TWINS=1: with surface twins and fences, as NVClean is built
set -e
T=$(cd "$(dirname "$0")" && pwd); B=$1; N=$T/../../NVClean; mkdir -p "$B/inc"
while read -r x; do mkdir -p "$B/inc/${x%/*}"; echo '#include "kern.h"' > "$B/inc/$x"; done < "$N/tools/clientcheck/headers"
mkdir -p "$B/inc/mach"; for x in mach mach_time; do echo '#include "machshim.h"' > "$B/inc/mach/$x.h"; done
# as in build.sh, but for the class names' stand-ins
F="-std=gnu++17 -g -O2 -w ${SAN:+-fsanitize=$SAN} -I$B/inc -I$N/tools/clientcheck -I$T -Dkauth_cred_t=int -DNVCleanGPU=HSWGpuBase -DNVCleanGPUClient=AnathemaHSWClient -DNVCleanPanic=HSWPanicUnused -DAGPU_THIS_DRIVER=AGPU_DRIVER_HASWELL -DAGPU_CONNECTIONS=8,120 -DAGPU_USER_MEMORY=0x8000000ull -DAGPU_USER_QUARTERS=3 -DAGPU_USER_ID=hswUserOf -DAGPU_LEAVES -DAGPU_UNMAP_PART -DAGPU_SURFACE_MARKS"; [ -n "$TWINS" ] || F="$F -DAGPU_NO_SURFACE_FENCES"
for f in gpuclient gpusync gpulimit surffence; do nice -n 39 clang++ $F -c "$N/src/kext/$f.cpp" -o "$B/$f.o"; done
nice -n 39 clang++ $F "$T/open_test.cpp" "$T/../accel_hsw.cpp" "$T/../hgt.cpp" "$T/../hgt_eu.cpp" "$T/../hgt_parse.cpp" "$B"/{gpuclient,gpusync,gpulimit,surffence}.o -lpthread -o "$B/open_test"
"$B/open_test" "${@:2}"
