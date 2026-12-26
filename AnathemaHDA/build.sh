#!/bin/bash
# builds AnathemaHDA.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-deprecated-declarations -Wno-inconsistent-missing-override "-Wno-#warnings" -c AnathemaHDA.cpp -o a.o
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-deprecated-declarations "-Wno-#warnings" -c hdmi.cpp -o h.o
# OpenBSD's azalia(4) codec code, as it is there
clang $F -Wno-unused-but-set-variable -c azalia/azalia_codec.c -o z1.o
clang $F -Wno-unused-but-set-variable -c azalia/azalia_widget.c -o z2.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic a.o h.o z1.o z2.o i.o k.o -o AnathemaHDA
rm -rf AnathemaHDA.kext && mkdir -p AnathemaHDA.kext/Contents/MacOS
cp Info.plist AnathemaHDA.kext/Contents/ && cp AnathemaHDA AnathemaHDA.kext/Contents/MacOS/
