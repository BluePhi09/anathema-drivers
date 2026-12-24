#!/bin/bash
# builds AnathemaBGE.kext (x86_64) against the SDK's Kernel.framework headers (on Linux: through ../portable/build.sh)
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
for f in AnathemaBGE bge brgphy; do clang++ $F $CXX -c $f.cpp -o $f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaBGE.o bge.o brgphy.o i.o k.o -o AnathemaBGE
rm -rf AnathemaBGE.kext && mkdir -p AnathemaBGE.kext/Contents/MacOS
cp Info.plist AnathemaBGE.kext/Contents/ && cp AnathemaBGE AnathemaBGE.kext/Contents/MacOS/
