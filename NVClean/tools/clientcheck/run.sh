#!/usr/bin/env bash
# run.sh NVC_WORK [-v]: builds and runs pipecheck (pipecheck.cpp), copycheck (copycheck.cpp) and clientcheck (clientcheck.cpp). GPUCLIENT=file tests another gpuclient.cpp. SAN=1: with
# the address and undefined-behaviour sanitizers, on larger stacks. FAMILY=gb205, turing, ampere or ada: the model is such a card.
# USERMEM=1: with BO_FROM_USER, as AnathemaHSW builds it
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); W=$1; O=${OUT:-$W/out/clientcheck${SAN:+-san}}; mkdir -p "$O/inc/mach"
while read -r h; do mkdir -p "$O/inc/${h%/*}"; echo '#include "kern.h"' > "$O/inc/$h"; done < "$T/headers"
for h in mach mach_time; do echo '#include "machshim.h"' > "$O/inc/mach/$h.h"; done
make -s -f "$T/../../build/nvos.mk" NV="$W/ogkm" OUT="$O" "$O/rm.o"
F=(-O2 -g -Wall -Wno-unused-parameter -Wno-unknown-warning-option -I"$O/inc" -I"$T" -DSTACK=${SAN:+16*}16384 ${SAN:+-fsanitize=address,undefined -fno-sanitize-recover=undefined} ${USERMEM:+-DAGPU_USER_MEMORY=0x8000000ull})
clang "${F[@]}" -D_GNU_SOURCE -DSMOKE_THREADS -Dmain=smoke_main -Dprintf=smoke_printf -c "$T/../agpu-smoke.c" -o "$O/smoke.o" &
HAVE=; for f in gpusync gpulimit surffence; do [ -f "$T/../../src/kext/$f.cpp" ] || continue; HAVE="$HAVE $O/$f.o"; clang++ "${F[@]}" -std=gnu++17 -Wno-unused-private-field -c "$T/../../src/kext/$f.cpp" -o "$O/$f.o" & done
clang++ "${F[@]}" -std=gnu++17 -Wno-unused-private-field -Wno-keyword-macro -Wno-inconsistent-missing-override ${GPUCLIENT:+-DGPUCLIENT="\"$GPUCLIENT\""} \
	-c "$T/clientcheck.cpp" -o "$O/clientcheck.o"
clang++ -std=gnu++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wno-format \
	-Wno-unused-parameter -Wno-unused-function -I"$O/inc" -I"$T" -I"$T/../../../AnathemaAccel" "$T/pipecheck.cpp" -o "$O/pipecheck" -lpthread
# four screens at work at once, under the thread checker: it ends with 66 when two threads touch something without a lock
clang++ -std=gnu++17 -O1 -g -fsanitize=thread -Wall -Wno-format -Wno-unused-parameter -Wno-unused-function \
	-I"$O/inc" -I"$T" -I"$T/../../../AnathemaAccel" "$T/pipecheck.cpp" -o "$O/pipecheck-threads" -lpthread
clang++ -std=gnu++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wno-format \
	-Wno-unused-parameter -Wno-unused-function -I"$O/inc" -I"$T" "$T/copycheck.cpp" -o "$O/copycheck" -lpthread
"$O/pipecheck"
"$O/pipecheck-threads" threads
"$O/copycheck"
wait
clang++ ${SAN:+-fsanitize=address,undefined} -o "$O/clientcheck" "$O"/{clientcheck,smoke,rm}.o $HAVE -lpthread
"$O/clientcheck" "${@:2}"
