#!/bin/bash
# builds AnathemaEM.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
# OpenBSD's em shared code (em/), compiled as it is apart from its OS glue
clang $F -Iem -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -c em/if_em_hw.c -o em_hw.o
clang++ $F -Iem -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -c AnathemaEM.cpp -o emdrv.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic emdrv.o em_hw.o i.o k.o -o AnathemaEM
rm -rf AnathemaEM.kext && mkdir -p AnathemaEM.kext/Contents/MacOS
cp Info.plist AnathemaEM.kext/Contents/ && cp AnathemaEM AnathemaEM.kext/Contents/MacOS/
