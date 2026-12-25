#!/bin/bash
# builds AnathemaSandbox.kext (x86_64) against the SDK's Kernel.framework headers (on Linux: ../portable/build.sh)
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-unused-parameter"
clang $F -c sandbox.c -o s.o
clang $F -c unimpl.c -o u.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic s.o u.o i.o k.o -o AnathemaSandbox
rm -f s.o u.o i.o k.o
rm -rf AnathemaSandbox.kext && mkdir -p AnathemaSandbox.kext/Contents/MacOS
cp Info.plist AnathemaSandbox.kext/Contents/ && mv AnathemaSandbox AnathemaSandbox.kext/Contents/MacOS/
