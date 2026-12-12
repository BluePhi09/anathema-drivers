#!/bin/bash
# builds AnathemaWiFi.kext (x86_64) against the SDK's Kernel.framework headers.
# WIFI_MOCK=1 also matches QEMU's pci-testdev (1b36:0005), to test probing without Wi-Fi hardware.
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -c AnathemaWiFi.cpp -o wifi.o
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic wifi.o i.o k.o -o AnathemaWiFi
rm -rf AnathemaWiFi.kext && mkdir -p AnathemaWiFi.kext/Contents/MacOS
cp Info.plist AnathemaWiFi.kext/Contents/ && cp AnathemaWiFi AnathemaWiFi.kext/Contents/MacOS/
if [ "${WIFI_MOCK:-0}" = 1 ]; then
	m=$(/usr/libexec/PlistBuddy -c 'Print :IOKitPersonalities:AnathemaWiFi:IOPCIMatch' AnathemaWiFi.kext/Contents/Info.plist)
	/usr/libexec/PlistBuddy -c "Set :IOKitPersonalities:AnathemaWiFi:IOPCIMatch $m 0x00051b36" AnathemaWiFi.kext/Contents/Info.plist
fi
