#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
name=AnathemaArcProbe
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
out=${1:?Supply a new output directory outside the driver source}
mkdir "$out"
flags=(-mkernel -fno-builtin -nostdinc -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -O2 -Wall -Wno-deprecated-declarations)
cpp=(-std=gnu++17 -fapple-kext -fno-exceptions -fno-rtti -Wno-inconsistent-missing-override)
if [[ $(uname -s) == Darwin ]]; then
    headers=$(xcrun --sdk macosx --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers
    flags+=(-arch x86_64 -mmacosx-version-min=12.0)
    link=(clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic)
else
    headers=${SDK_HEADERS:?Set SDK_HEADERS to MacKernelSDK/Headers}
    flags+=(-target x86_64-apple-macos12)
    cpp+=(-mllvm -disable-atexit-based-global-dtor-lowering)
    link=("${KEXTLD:?Set KEXTLD to anathema-kextld}")
fi
test -f "$headers/IOKit/pci/IOPCIDevice.h"
flags+=("-I$headers")
clang++ "${flags[@]}" "${cpp[@]}" -c src/ArcProbe.cpp -o "$work/probe.o"
for unit in info kmod_glue; do clang "${flags[@]}" -c "src/$unit.c" -o "$work/$unit.o"; done
"${link[@]}" -o "$work/$name" "$work/probe.o" "$work/info.o" "$work/kmod_glue.o"
bundle="$out/$name.kext/Contents"
mkdir -p "$bundle/MacOS"
cp src/Info.plist "$bundle/"
cp "$work/$name" "$bundle/MacOS/"
echo "$bundle/MacOS/$name"
