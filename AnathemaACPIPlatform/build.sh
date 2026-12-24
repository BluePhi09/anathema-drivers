#!/bin/bash
# builds AnathemaACPIPlatform.kext (x86_64) against the SDK's Kernel.framework headers; ACPICA is in acpica/
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -isystem $(xcrun clang -print-resource-dir)/include -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Iacpica/include"
rm -rf obj && mkdir obj
for c in acpica/components/*/*.c; do clang $F -w -c "$c" -o "obj/$(basename "$c" .c).o"; done
CXX="clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wall -Wno-extern-c-compat -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
for c in *.cpp; do $CXX -c "$c" -o "obj/${c%.cpp}.o"; done
# runs on a program's live SSE registers, so the compiler must not use them
for c in ssealign/decode.c ssealign/step.c ssealign/image.c ssealign/trap.c; do clang $F -mno-mmx -mno-sse -Wall -c $c -o obj/sse_$(basename $c .c).o; done
clang -arch x86_64 -mmacosx-version-min=12.0 -c ssealign/run.S -o obj/sse_run.o
for c in info.c kmod_glue.c; do clang $F -c $c -o obj/${c%.c}.o; done
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic obj/*.o -o obj/AnathemaACPIPlatform
rm -rf AnathemaACPIPlatform.kext && mkdir -p AnathemaACPIPlatform.kext/Contents/MacOS
cp Info.plist AnathemaACPIPlatform.kext/Contents/ && cp obj/AnathemaACPIPlatform AnathemaACPIPlatform.kext/Contents/MacOS/
