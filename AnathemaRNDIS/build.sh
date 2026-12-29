#!/bin/bash
# builds AnathemaRNDIS.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -c AnathemaRNDIS.cpp -o rndis.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic rndis.o i.o k.o -o AnathemaRNDIS
rm -rf AnathemaRNDIS.kext && mkdir -p AnathemaRNDIS.kext/Contents/MacOS
cp Info.plist AnathemaRNDIS.kext/Contents/ && cp AnathemaRNDIS AnathemaRNDIS.kext/Contents/MacOS/
