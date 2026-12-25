#!/bin/bash
# build.sh OUT: AnathemaMetalNub.kext into the folder OUT, on Linux.
#   SDK_HEADERS      MacKernelSDK's Headers (NVClean's build.sh fetches it: $NVC_WORK/MacKernelSDK/Headers)
#   ANATHEMA_KEXTLD  anathema-kextld
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); out=${1:?build.sh OUT}; : "${SDK_HEADERS:?}" "${ANATHEMA_KEXTLD:?}"
B=$out/AnathemaMetalNub.kext; [ ! -e "$B" ] || { echo "$B exists" >&2; exit 1; }
mkdir -p "$B/Contents/MacOS" "$out/obj"
F=(-target x86_64-apple-macos12 -mkernel -fno-builtin -nostdinc "-I$SDK_HEADERS" -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -O2
   "-DANA_METAL_MARK=\"$(bash "$here/../../metal/mark.sh")\"" -Wall -Wno-unused-parameter -Wno-inconsistent-missing-override "-ffile-prefix-map=$here=metalnub")
[ ! -f "$SDK_HEADERS/i386/trap.h" ] || F+=(-include "$here/../NVClean/build/xnu_trap.h")
clang++ "${F[@]}" -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -mllvm -disable-atexit-based-global-dtor-lowering -c "$here/nub.cpp" -o "$out/obj/nub.o"
for f in info kmod_glue; do clang "${F[@]}" -c "$here/$f.c" -o "$out/obj/$f.o"; done
"$ANATHEMA_KEXTLD" -o "$B/Contents/MacOS/AnathemaMetalNub" "$out"/obj/{nub,info,kmod_glue}.o
cp "$here/Info.plist" "$B/Contents/"
echo "built $B"
