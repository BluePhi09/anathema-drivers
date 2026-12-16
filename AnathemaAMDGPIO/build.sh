#!/bin/bash
# builds AnathemaAMDGPIO.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -c amdgpio.cpp -o d.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic d.o i.o k.o -o AnathemaAMDGPIO
rm -rf AnathemaAMDGPIO.kext && mkdir -p AnathemaAMDGPIO.kext/Contents/MacOS
cp Info.plist AnathemaAMDGPIO.kext/Contents/ && cp AnathemaAMDGPIO AnathemaAMDGPIO.kext/Contents/MacOS/
rm -f d.o i.o k.o AnathemaAMDGPIO
