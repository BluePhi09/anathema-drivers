#!/bin/bash
# nomem.sh [NAME ...]: fault case 8 of the small drivers on ../test_nomem.h: every request for memory refused in turn, in
# the driver's own source, as a program. KEEP=FOLDER: the programs stay there. SRC=FILE: another version of that driver (one NAME); for
# acpiplatform and hsw a folder. That one runs on ACPICA itself, half a minute to compile. Touches no hardware.
# A driver that asks for ever is ended at 3 GB: one wrong version of ACPICA once took all the memory of the PC.
set -euo pipefail
cd "$(dirname "$0")"; K=$(cd ../.. && pwd)
if [ -n "${KEEP:-}" ]; then O=$KEEP; mkdir -p "$O"; else O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT; fi
F="-std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=vptr,function"
declare -A DIR=([usbconsole]=AnathemaUSBConsole [usbmap]=AnathemaUSBMap [cppc]=AnathemaCPPC [acpiplatform]=AnathemaACPIPlatform [hsw]=AnathemaHSW)
rc=0
for n in "${@:-usbconsole usbmap cppc acpiplatform hsw}"; do for n in $n; do
  d=$K/${DIR[$n]}; src=${SRC:-$d/${DIR[$n]}.cpp}; mkdir -p "$O/$n"; more=()
  if [ "$n" = acpiplatform ]; then
    s=$(realpath "${SRC:-$d}"); src=$O/$n/all.cpp; cat "$s/platform.cpp" "$s/osl.cpp" "$s/events.cpp" > "$src"; mkdir -p "$O/$n/o"
    # the classes' made-up sizes and the processor's port instructions go; the test has its own
    sed '/_pad[0-9]*\[/d; /static_assert(sizeof/d' "$s/anacpi.h" > "$O/$n/anacpi.h"
    sed -i 's/__asm__ volatile("cpuid".*/b = 0;/' "$src"
    grep -h '#include <' "$s/anacpi.h" > "$src.h"
    A="-w -g -O1 -fsanitize=address -U__linux__ -D_APPLE -I$s/acpica/include"
    printf '%s\n' "$s"/acpica/components/*/*.c | xargs -P 6 -I{} sh -c "${CC:-clang} $A -c {} -o $O/$n/o/\$(basename {} .c).o"
    more=(-I"$s/acpica/include" "$O/$n"/o/*.o); grep -q anacpiPCIReady "$s/anacpi.h" && more+=(-DHAS_PCI_READY)
  fi
  if [ "$n" = hsw ]; then       # with the engine's code and the user client's backend; registers are the simulated chip's
    s=$(realpath "${SRC:-$d}"); src=$O/$n/all.cpp; d=$s
    cat "$s/AnathemaHSW.cpp" "$s/gpu.cpp" | sed '/#include.*NVClean/d; /uint8_t \*cs_get_cdhash(/d; s/\*(volatile uint32_t \*)((volatile uint8_t \*)c + r) = v;/simWr(r, v);/; s/\*(volatile uint32_t \*)((volatile uint8_t \*)c + r);/simRd(r);/' > "$src"
    more=("$s"/hgt.cpp "$s"/hgt_eu.cpp "$s"/hgt_parse.cpp "$s"/accel_hsw.cpp)
  fi
  # Apple's headers are empty, ../test_iokit.h stands for them all
  sed -nE 's/^#include <([^>]*\/[^>]*)>.*/\1/p' "$src" $([ -e "$src.h" ] && echo "$src.h") | while read -r h; do mkdir -p "$O/$n/$(dirname "$h")"; : > "$O/$n/$h"; done
  # the processor's own instructions go (but for cppc.h's question who made it), and an address here is no kernel's
  sed 's/^    __asm__.*cpuid.*/    r[0] = 0x80000008; r[1] = leaf ? 1u << 27 : 0x68747541;/; /__asm__/d; s/< 0xffffff8000000000ull/< 4096/' "$src" > "$O/$n/driver.inc"
  ${CXX:-clang++} $F -I"$O/$n" -I"$d" -o "$O/$n/t" "nomem_$n.cpp" "${more[@]}"
  ASAN_OPTIONS=detect_leaks=0:hard_rss_limit_mb=3000 "$O/$n/t" || { rc=1; echo "$n: FAILED"; }
done; done
exit $rc
