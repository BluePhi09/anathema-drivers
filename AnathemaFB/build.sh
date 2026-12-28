#!/bin/bash
# builds AnathemaFB.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-sign-conversion -Wno-implicit-int-conversion -Wno-inconsistent-missing-override $ANA_DEFS"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter"
for f in AnathemaFB edid hw_bochs hw_intel hw_svga idisp idisp_edid idisp_gen9 hw_virtio virtgpu3d colour_screen boot_screen panel_light; do clang++ $F $CXX -c $f.cpp -o $f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaFB.o edid.o hw_bochs.o hw_intel.o hw_svga.o idisp.o idisp_edid.o idisp_gen9.o hw_virtio.o virtgpu3d.o colour_screen.o boot_screen.o panel_light.o i.o k.o -o AnathemaFB
rm -rf AnathemaFB.kext && mkdir -p AnathemaFB.kext/Contents/MacOS
cp Info.plist AnathemaFB.kext/Contents/ && cp AnathemaFB AnathemaFB.kext/Contents/MacOS/
rm -f ./*.o AnathemaFB
