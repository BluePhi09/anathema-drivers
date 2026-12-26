#!/bin/bash
# builds AnathemaPVSCSI.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
for f in AnathemaPVSCSI src/pvscsi; do clang++ $F $CXX -c $f.cpp -o $(basename $f).o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaPVSCSI.o pvscsi.o i.o k.o -o AnathemaPVSCSI
rm -rf AnathemaPVSCSI.kext && mkdir -p AnathemaPVSCSI.kext/Contents/MacOS
cp Info.plist AnathemaPVSCSI.kext/Contents/ && cp AnathemaPVSCSI AnathemaPVSCSI.kext/Contents/MacOS/
