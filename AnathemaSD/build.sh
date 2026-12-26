#!/bin/bash
# builds AnathemaSD.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
for f in AnathemaSD src/sdhc src/rtsx src/sdcard src/witness; do clang++ $F $CXX -c $f.cpp -o $(basename $f).o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaSD.o sdhc.o rtsx.o sdcard.o witness.o i.o k.o -o AnathemaSD
rm -rf AnathemaSD.kext && mkdir -p AnathemaSD.kext/Contents/MacOS
cp Info.plist AnathemaSD.kext/Contents/ && cp AnathemaSD AnathemaSD.kext/Contents/MacOS/
