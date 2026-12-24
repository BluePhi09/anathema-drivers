#!/bin/bash
# builds AnathemaIGC.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
# OpenBSD's igc shared code (igc/), compiled as it is apart from its OS glue
C="$F -Iigc -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable"
objs=
for f in igc_api igc_base igc_i225 igc_mac igc_nvm igc_phy; do clang $C -c igc/$f.c -o $f.o; objs="$objs $f.o"; done
clang++ $F -Iigc -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -c AnathemaIGC.cpp -o igcdrv.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic igcdrv.o $objs i.o k.o -o AnathemaIGC
rm -rf AnathemaIGC.kext && mkdir -p AnathemaIGC.kext/Contents/MacOS
cp Info.plist AnathemaIGC.kext/Contents/ && cp AnathemaIGC AnathemaIGC.kext/Contents/MacOS/
