#!/bin/bash
# builds AnathemaUSB2.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -c AnathemaUSB2.cpp -o usb2.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic usb2.o i.o k.o -o AnathemaUSB2
rm -rf AnathemaUSB2.kext && mkdir -p AnathemaUSB2.kext/Contents/MacOS
cp Info.plist AnathemaUSB2.kext/Contents/ && cp AnathemaUSB2 AnathemaUSB2.kext/Contents/MacOS/
