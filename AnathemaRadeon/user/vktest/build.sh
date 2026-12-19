#!/bin/bash
# vktest and the one-driver libvulkan.1.dylib, for macOS x86_64.  SDK=path user/vktest/build.sh STAGE VULKAN_INCLUDE
# They land in STAGE/Library/Anathema/Vulkan/{bin,lib}, next to RADV. VULKAN_INCLUDE: e.g. Mesa's include/.
set -e
here=$(cd "$(dirname "$0")" && pwd)
SDK=${SDK:?set SDK to a whole macOS SDK} STAGE=${1:?stage directory} INC=${2:?Vulkan include directory}
P=$STAGE/Library/Anathema/Vulkan
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$P/bin" "$P/lib"
CC=(clang -target x86_64-apple-macos13 -isysroot "$SDK" -fuse-ld=lld -O1 -Wall -Wextra -I "$INC" -I "$t")
glslangValidator -V --quiet --vn vktest_spv -o "$t/vktest_spv.h" "$here/vktest.comp"
"${CC[@]}" "$here/vktest.c" -o "$P/bin/vktest"
"${CC[@]}" -dynamiclib -fvisibility=hidden -install_name /Library/Anathema/Vulkan/lib/libvulkan.1.dylib \
	"$here/vulkan_loader.c" -o "$P/lib/libvulkan.1.dylib"
