#!/bin/bash
# builds AnathemaIX.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
# OpenBSD's ixgbe shared code (ix/), compiled as it is apart from its OS glue; 82599/X540/X550 (ix_glue.c stubs the rest)
C="$F -Iix -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable"
objs=
for f in ixgbe ixgbe_phy ixgbe_82599 ixgbe_x540 ixgbe_x550; do clang $C -c ix/$f.c -o $f.o; objs="$objs $f.o"; done
clang $C -c ix_glue.c -o ix_glue.o
clang++ $F -Iix -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -c AnathemaIX.cpp -o ixdrv.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic ixdrv.o $objs ix_glue.o i.o k.o -o AnathemaIX
rm -rf AnathemaIX.kext && mkdir -p AnathemaIX.kext/Contents/MacOS
cp Info.plist AnathemaIX.kext/Contents/ && cp AnathemaIX AnathemaIX.kext/Contents/MacOS/
