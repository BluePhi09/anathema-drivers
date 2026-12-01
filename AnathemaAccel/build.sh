#!/bin/bash
# builds AnathemaAccel.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -c AnathemaAccel.cpp -o a.o
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -c AnathemaGA.cpp -o g.o
clang $F -c info.c -o i.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic a.o g.o i.o -L$SDK/usr/lib -lkmodc++ -lkmod -lcc_kext -o AnathemaAccel
rm -rf AnathemaAccel.kext && mkdir -p AnathemaAccel.kext/Contents/MacOS
cp Info.plist AnathemaAccel.kext/Contents/ && cp AnathemaAccel AnathemaAccel.kext/Contents/MacOS/
