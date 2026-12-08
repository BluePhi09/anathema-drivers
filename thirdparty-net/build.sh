#!/bin/bash
# Builds two GPLv2 Ethernet drivers by Laura Müller (Mieze) for the m27 kext collection, x86_64, on a Mac with Xcode:
#   RealtekRTL8111.kext      Realtek RTL8111/8168 (10ec:8168, 1186:8168, 10ec:2502, 10ec:2600)
#   IntelMausiEthernet.kext  Intel I217/I218/I219 and newer PCH-integrated LAN
# Sources are fetched at pinned commits (nothing third party is committed here), against acidanthera's
# MacKernelSDK headers (they keep IONetworkingFamily's private driver interface the drivers use).
# Patches:
#   MacKernelSDK-27-slots.patch  macOS 27 IONetworkController fills reserved slots 6 and 7 (allocatePacketNoWait,
#                                setHardwareAssists), without it the kexts reference _RESERVEDIONetworkController6/7
#   IntelMausi-minpkt.patch      upstream declares a getMinPacketSize override it never defines
# Our own kmod_glue.c replaces the SDK's libkmod (same as AnathemaAccel).
# usage: build.sh OUTDIR    -> OUTDIR/RealtekRTL8111.kext OUTDIR/IntelMausiEthernet.kext
set -euo pipefail
HERE=$(cd "$(dirname "$0")"; pwd); OUT=$(mkdir -p "$1"; cd "$1"; pwd); W=$OUT/.src; mkdir -p "$W"
fetch() { # dir url commit
  [ -d "$W/$1/.git" ] || git clone -q "$2" "$W/$1"
  git -C "$W/$1" checkout -q -f "$3"; git -C "$W/$1" clean -qfdx
}
fetch MacKernelSDK https://github.com/acidanthera/MacKernelSDK.git 3f750085caa17ec3a7880f11c11bf4f48cd6a164
fetch rtl8111 https://github.com/Mieze/RTL8111_driver_for_OS_X.git a3dad34ed4f1e72805ce42f6d506f6917fdf79a0
fetch mausi https://github.com/Mieze/IntelMausiEthernet.git b50f9d21837874d58592b9fcf7d06b68688c89af
git -C "$W/MacKernelSDK" apply "$HERE/MacKernelSDK-27-slots.patch"
git -C "$W/mausi" apply "$HERE/IntelMausi-minpkt.patch"
H=$W/MacKernelSDK/Headers

kext() { # srcdir name bundleid cfiles...
  local SRC=$1 NAME=$2 BID=$3; shift 3
  local F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -I$SRC -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=10.15 -O2 -w"
  local B=$W/obj/$NAME PCH VER f; rm -rf "$B"; mkdir -p "$B"
  PCH=$(ls "$SRC"/*Prefix.pch)
  VER=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$SRC/Info.plist" 2>/dev/null || echo 1.0.0)
  case "$VER" in *'$'*) VER=1.0.0;; esac
  cat > "$B/info.c" <<C
#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL($BID, "$VER", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
C
  for f in "$SRC"/*.cpp; do clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -include "$PCH" -c "$f" -o "$B/$(basename "$f").o"; done
  for f in "$@"; do clang $F -std=gnu11 -include "$PCH" -c "$SRC/$f" -o "$B/$f.o"; done
  clang $F -c "$B/info.c" -o "$B/info.o"; clang $F -c "$HERE/kmod_glue.c" -o "$B/glue.o"
  clang++ -arch x86_64 -mmacosx-version-min=10.15 -nostdlib -Xlinker -kext -Xlinker -export_dynamic "$B"/*.o -o "$B/$NAME"
  local K=$OUT/$NAME.kext; rm -rf "$K"; mkdir -p "$K/Contents/MacOS"
  cp "$B/$NAME" "$K/Contents/MacOS/"
  python3 -I - "$SRC/Info.plist" "$K/Contents/Info.plist" "$BID" "$NAME" "$VER" <<'PY'
import re, sys
src, dst, bid, name, ver = sys.argv[1:]
s = open(src).read()
s = re.sub(r'com\.insanelymac\.\$[({]PRODUCT_NAME[^)}]*[)}]', bid, s)
for k, v in (('PRODUCT_BUNDLE_IDENTIFIER', bid), ('EXECUTABLE_NAME', name), ('PRODUCT_NAME', name),
             ('MODULE_VERSION', ver), ('CURRENT_PROJECT_VERSION', ver), ('MARKETING_VERSION', ver), ('DEVELOPMENT_LANGUAGE', 'en')):
    s = re.sub(r'\$[({]' + k + r'(:[a-z0-9]+)?[)}]', v, s)
left = re.findall(r'\$[({][A-Za-z_:0-9]+[)}]', s)
if left: sys.exit('unsubstituted build variables: %s' % left)
open(dst, 'w').write(s)
PY
  plutil -lint -s "$K/Contents/Info.plist"
  echo "built $K"
}
kext "$W/rtl8111/RealtekRTL8111" RealtekRTL8111 com.insanelymac.RealtekRTL8111
kext "$W/mausi/IntelMausiEthernet" IntelMausiEthernet com.insanelymac.IntelMausiEthernet ich8lan.c mac.c manage.c netdev.c nvm.c phy.c
