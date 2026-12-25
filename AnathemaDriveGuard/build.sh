#!/bin/bash
# builds AnathemaDriveGuard.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -c AnathemaDriveGuard.cpp -o m.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic m.o i.o k.o -o AnathemaDriveGuard
rm -rf AnathemaDriveGuard.kext && mkdir -p AnathemaDriveGuard.kext/Contents/MacOS
cp Info.plist AnathemaDriveGuard.kext/Contents/ && cp AnathemaDriveGuard AnathemaDriveGuard.kext/Contents/MacOS/
