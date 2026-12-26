#!/bin/bash
# builds AnathemaBTFirmware.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -I../shared -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
X="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
B=$(mktemp -d); trap 'rm -r "$B"' EXIT
python3 -I ../shared/fw_pins.py "$B/pins.c" AnathemaBTFirmware
clang++ $F $X -c AnathemaBTFirmware.cpp -o "$B/k.o"
clang++ $F $X -c ../shared/fw_file.cpp -o "$B/fw_file.o"
for f in btfw btfw_intel btfw_rtl btfw_mtk btfw_qca info kmod_glue; do clang $F -c $f.c -o "$B/$f.o"; done
clang $F -c ../shared/fw_check.c -o "$B/fw_check.o"
clang $F -c "$B/pins.c" -o "$B/pins.o"
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic "$B"/*.o -o "$B/AnathemaBTFirmware"
rm -rf AnathemaBTFirmware.kext && mkdir -p AnathemaBTFirmware.kext/Contents/MacOS
cp Info.plist AnathemaBTFirmware.kext/Contents/ && cp "$B/AnathemaBTFirmware" AnathemaBTFirmware.kext/Contents/MacOS/
