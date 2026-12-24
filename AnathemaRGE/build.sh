#!/bin/bash
# builds AnathemaRGE.kext (x86_64) against the SDK's Kernel.framework headers (on Linux: through ../portable/build.sh).
# Realtek's RTL8125/RTL8126 microcode is fetched first (fetch_firmware.py: OpenBSD's rgemcode.h, pinned and
# hash-checked) into rge_fw.h here, which is never committed; RGE_MCODE=path uses a local copy of rgemcode.h instead
# of the download. An rge_fw.h from before the RTL8125BP tables were added is made again.
set -e
cd "$(dirname "$0")"
{ grep -qs rtl8125bp_mac_bps rge_fw.h && [ -s rge-license ]; } || python3 -I fetch_firmware.py .
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -Wno-unused-variable -Wno-unused-function"
for f in AnathemaRGE rge rge_r26; do clang++ $F $CXX -c $f.cpp -o $f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaRGE.o rge.o rge_r26.o i.o k.o -o AnathemaRGE
rm -rf AnathemaRGE.kext && mkdir -p AnathemaRGE.kext/Contents/MacOS
cp Info.plist AnathemaRGE.kext/Contents/ && cp AnathemaRGE AnathemaRGE.kext/Contents/MacOS/
# Realtek allows its microcode to be passed on only with its notice, so the notice travels inside the kext
grep -q 'Realtek Semiconductor' rge-license || { echo "AnathemaRGE: rge-license (Realtek's notice) is missing" >&2; exit 1; }
mkdir -p AnathemaRGE.kext/Contents/Resources && cp rge-license AnathemaRGE.kext/Contents/Resources/
