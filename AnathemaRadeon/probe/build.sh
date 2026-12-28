#!/bin/bash
# SPDX-License-Identifier: MIT
# builds AnathemaRadeonP0.kext into probe/build/ with clang and anathema-kextld, against an xnu source tree
# (apple-oss-distributions/xnu) and the IOKit headers build.py uses
# usage: XNU=/path/to/xnu IOKIT_HEADERS=/path/to/iokit/include tools/m27/kext/AnathemaRadeon/probe/build.sh
# radeon_probe.c, fwtable.h and amd/*.h are MIT (drm-kmod/amdgpu); regenerate fwtable.h with gen-fwtable.py.
set -euo pipefail
: "${XNU:?set XNU to an xnu source tree}" "${IOKIT_HEADERS:?set IOKIT_HEADERS}"
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../../../.." && pwd)
kextld=${KEXTLD:-$repo/target/release/anathema-kextld}
out=$here/build
rm -rf "$out" && mkdir -p "$out/AnathemaRadeonP0.kext/Contents/MacOS"
# libsa last: it supplies string.h, and its machine/ headers must not shadow bsd's
inc=(-I"$here" -I"$here/../include" -I"$XNU/EXTERNAL_HEADERS" -I"$XNU/bsd" -I"$XNU/osfmk" -I"$XNU/libkern"
     -I"$XNU/iokit" -I"$XNU/pexpert" -I"$IOKIT_HEADERS" -I"$XNU/osfmk/libsa")
cflags=(-target x86_64-apple-macos12 -mkernel -nostdinc -fno-builtin -fno-common -fno-asynchronous-unwind-tables
        -DKERNEL -DAPPLE -DNeXT -O2 -Wall -Wno-gnu-empty-struct "${inc[@]}")
cxxflags=(-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -fno-use-cxa-atexit -mllvm -disable-atexit-based-global-dtor-lowering)
case "${RADEON_P0_APERTURE_ONLY:-0}" in
    0) ;;
    1) cflags+=(-DRADEON_P0_APERTURE_ONLY=1) ;;
    *) echo "RADEON_P0_APERTURE_ONLY must be 0 or 1" >&2; exit 2 ;;
esac
clang "${cflags[@]}" -c "$here/radeon_probe.c" -o "$out/radeon_probe.o"
clang "${cflags[@]}" -c "$here/info.c" -o "$out/info.o"
clang++ "${cflags[@]}" "${cxxflags[@]}" -c "$here/AnathemaRadeonP0.cpp" -o "$out/AnathemaRadeonP0.o"
"$kextld" -o "$out/AnathemaRadeonP0.kext/Contents/MacOS/AnathemaRadeonP0" "$out"/*.o
cp "$here/Info.plist" "$out/AnathemaRadeonP0.kext/Contents/"
echo "$out/AnathemaRadeonP0.kext"
