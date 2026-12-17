#!/bin/bash
# builds AnathemaMSK.kext (x86_64) against the SDK's Kernel.framework headers (on Linux: through ../portable/build.sh)
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
for f in AnathemaMSK msk eephy; do clang++ $F $CXX -c $f.cpp -o $f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaMSK.o msk.o eephy.o i.o k.o -o AnathemaMSK
rm -rf AnathemaMSK.kext && mkdir -p AnathemaMSK.kext/Contents/MacOS
cp Info.plist AnathemaMSK.kext/Contents/ && cp AnathemaMSK AnathemaMSK.kext/Contents/MacOS/
