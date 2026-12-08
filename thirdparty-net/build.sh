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
#   AppleIGC-spi.patch           (NET3P_EXPERIMENTAL=1) private-SPI build declares outputPacket and setLinkStatus
#                                without defining them
#   AppleIGB-msi.patch           (NET3P_EXPERIMENTAL=1) prefer MSI over legacy INTx, which never fires here, so RX
#                                only moved on a timer (~1 s ping)
# NET3P_EXPERIMENTAL=1 also builds, untested and not used by the stick:
#   AppleIGC.kext   Intel I225/I226 2.5GbE (SongXiaoXi, GPLv2, Linux igc)   links cleanly
#   AppleIGB.kext   Intel 82575/82576/82580/I210/I211/I350 (ayushere fork of donatengit, GPLv2, Linux igb)
#                   works on QEMU igb (82576): DHCP, 16 ms ping, HTTPS, 20 MB at ~16 MB/s. The donatengit
#                   build hung the guest after link up (unbounded IPv6 header walk; the fork bounds it).
#   AtherosE2200Ethernet.kext  Qualcomm Atheros AR816x/AR817x and Killer E2200/E2400/E2500 (Mieze, GPLv2)
#                   builds and links into a 27.3 collection; untested (QEMU has no Atheros NIC).
#                   AtherosE2200-nullphys.patch: newer clang rejects NULL assigned to an IOPhysicalAddress64.
#   itlwm.kext      Intel Wi-Fi (OpenIntelWireless, GPLv2; firmware under Intel's iwlwifi license, redistributable in
#                   binary form), presented as an ethernet interface. Builds and links into a 27.3 collection;
#                   untested (QEMU has no Wi-Fi). Joining a network needs WiFiConfig entries or a client app; none
#                   ship: the sample networks in upstream's Info.plist are stripped to an empty WiFiConfig dict.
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
if [ "${NET3P_EXPERIMENTAL:-0}" = 1 ]; then
  fetch igc https://github.com/SongXiaoXi/AppleIGC.git 8802cba391e68ad66fdabacc7a0f5e9e0cd61597
  fetch igb https://github.com/ayushere/AppleIGB.git 2a52697eed2f8a783d19865280ecad635f29bd12
  fetch itlwm https://github.com/OpenIntelWireless/itlwm.git 53c51c2cdd6e4b69beb91f310d74c53422b0f8bd
  fetch ath https://github.com/Mieze/AtherosE2200Ethernet.git 49f49da651132d493df4b5939452c9305c55e138
  git -C "$W/igc" apply "$HERE/AppleIGC-spi.patch"
  git -C "$W/igb" apply "$HERE/AppleIGB-msi.patch"
  git -C "$W/ath" apply "$HERE/AtherosE2200-nullphys.patch"
fi
H=$W/MacKernelSDK/Headers

kext() { # srcdir name bundleid cfiles...
  local SRC=$1 NAME=$2 BID=$3; shift 3
  local F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -I$SRC -I$SRC/igc -D__PRIVATE_SPI__ -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=10.15 -O2 -w"
  local B=$W/obj/$NAME PCH INC VER f; rm -rf "$B"; mkdir -p "$B"
  PCH=$(ls "$SRC"/*Prefix.pch 2>/dev/null || true); INC=${PCH:+-include $PCH}
  VER=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$SRC/Info.plist" 2>/dev/null || echo 1.0.0)
  case "$VER" in *'$'*) # the plist takes it from the Xcode project (RealtekRTL8111 uses bare $MARKETING_VERSION)
    VER=$(grep -h -m1 -o 'MARKETING_VERSION = [0-9.]*' "$SRC"/../*.xcodeproj/project.pbxproj 2>/dev/null | head -1 | grep -o '[0-9.]*$' || true)
    VER=${VER:-1.0.0};;
  esac
  cat > "$B/info.c" <<C
#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL($BID, "$VER", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
C
  for f in "$SRC"/*.cpp; do clang++ $F -fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions $INC -c "$f" -o "$B/$(basename "$f").o"; done
  for f in "$@"; do clang $F -std=gnu11 $INC -c "$SRC/$f" -o "$B/$(basename "$f").o"; done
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
    s = re.sub(r'\$' + k + r'\b', v, s)  # bare form, e.g. $MODULE_VERSION in the Mieze plists
import plistlib
d = plistlib.loads(s.encode())
for k, v in (('CFBundleIdentifier', bid), ('CFBundleExecutable', name), ('CFBundleName', name), ('CFBundlePackageType', 'KEXT'),
             ('CFBundleInfoDictionaryVersion', '6.0'), ('CFBundleShortVersionString', ver), ('CFBundleVersion', ver)):
    d.setdefault(k, v)  # AppleIGC's Xcode project generates these
for v in d.get('IOKitPersonalities', {}).values():
    v.setdefault('CFBundleIdentifier', bid)
s = plistlib.dumps(d).decode()
left = re.findall(r'\$[({][A-Za-z_:0-9]+[)}]|\$[A-Z][A-Z_]{2,}\b', s)
if left: sys.exit('unsubstituted build variables: %s' % left)
open(dst, 'w').write(s)
PY
  plutil -lint -s "$K/Contents/Info.plist"
  echo "built $K"
}
kext "$W/rtl8111/RealtekRTL8111" RealtekRTL8111 com.insanelymac.RealtekRTL8111
kext "$W/mausi/IntelMausiEthernet" IntelMausiEthernet com.insanelymac.IntelMausiEthernet ich8lan.c mac.c manage.c netdev.c nvm.c phy.c
if [ "${NET3P_EXPERIMENTAL:-0}" = 1 ]; then
  kext "$W/igc/AppleIGC" AppleIGC com.sxx.AppleIGC igc/igc_base.c igc/igc_i225.c igc/igc_mac.c igc/igc_nvm.c igc/igc_phy.c
  kext "$W/igb/AppleIGB" AppleIGB com.amdosx.driver.AppleIGB e1000_82575.c e1000_api.c e1000_base.c e1000_i210.c e1000_mac.c \
    e1000_manage.c e1000_mbx.c e1000_nvm.c e1000_phy.c igb_param.c igb_vmdq.c
  cp "$W/ath/AtherosE2200Ethernet/AtherosE2200Ethernet-Info.plist" "$W/ath/AtherosE2200Ethernet/Info.plist"
  kext "$W/ath/AtherosE2200Ethernet" AtherosE2200Ethernet com.insanelymac.AtherosE2200Ethernet
fi

itlwm() { # no source patch; own multi-directory build, mirrors the Xcode itlwm target (all .c compiled as C++)
  local SRC=$W/itlwm NAME=itlwm BID=com.zxystd.itlwm VER=2.4.0 B=$W/obj/itlwm f
  local INCS="-I$H -I$SRC/itl80211/openbsd -I$SRC/itl80211 -I$SRC/include -I$SRC/itl80211/linux -I$SRC/itlwm -I$SRC/itlwm/hal_iwm -I$SRC/itlwm/hal_iwn -I$SRC/itlwm/hal_iwx -I$SRC/include/HAL -I$SRC"
  local F="-arch x86_64 -mkernel -fno-builtin -nostdinc $INCS -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -D__PRIVATE_SPI__ -DIEEE80211_STA_ONLY -DITLWM_VERSION=\"$VER\" -DGIT_COMMIT=\"$(git -C "$SRC" rev-parse --short HEAD)\" -mmacosx-version-min=10.15 -O1 -w"
  rm -rf "$B"; mkdir -p "$B"
  # Xcode's "Generate Firmware" phase: zlib-compress itlwm/firmware/* into include/FwBinary.cpp (untracked, never committed)
  python3 -I "$SRC/scripts/zlib_compress_fw.py" "$SRC/include/FwBinary.cpp" "$SRC/itlwm/firmware/"
  cat > "$B/info.c" <<C
#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL($BID, "$VER", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
C
  # Sources phase: itl80211 (all), itlwm/hal_*, itlwm.cpp, pm.cpp, ItlNetworkUserClient.cpp, ItlHalService.cpp, FwBinary.cpp
  local FILES; FILES=$( (find "$SRC/itl80211" "$SRC/itlwm/hal_iwm" "$SRC/itlwm/hal_iwn" "$SRC/itlwm/hal_iwx" \( -name '*.c' -o -name '*.cpp' \)
    ls "$SRC/itlwm/itlwm.cpp" "$SRC/itlwm/pm.cpp" "$SRC/itlwm/ItlNetworkUserClient.cpp" "$SRC/include/HAL/ItlHalService.cpp" "$SRC/include/FwBinary.cpp") | grep -v -E '/(des|md4|xform)' )
  local n=0 pids=()
  while IFS= read -r f; do
    n=$((n+1))
    clang++ -x c++ $F -fapple-kext -std=gnu++14 -fno-rtti -fno-exceptions -Wno-deprecated-register -include "$SRC/itlwm/PrivateSPI.pch" -c "$f" -o "$B/$n.$(basename "$f").o" &
    pids+=($!); if [ ${#pids[@]} -ge 8 ]; then wait "${pids[0]}"; pids=("${pids[@]:1}"); fi
  done <<< "$FILES"
  for n in ${pids[@]+"${pids[@]}"}; do wait "$n"; done
  clang $F -c "$B/info.c" -o "$B/info.o"; clang $F -c "$HERE/kmod_glue.c" -o "$B/glue.o"
  clang++ -arch x86_64 -mmacosx-version-min=10.15 -nostdlib -Xlinker -kext -Xlinker -export_dynamic "$B"/*.o -o "$B/$NAME"
  local K=$OUT/$NAME.kext; rm -rf "$K"; mkdir -p "$K/Contents/MacOS"
  cp "$B/$NAME" "$K/Contents/MacOS/"
  python3 -I - "$SRC/itlwm/Info.plist" "$K/Contents/Info.plist" "$BID" "$NAME" "$VER" <<'PY'
import plistlib, re, sys
src, dst, bid, name, ver = sys.argv[1:]
s = open(src).read()
for k, v in (('PRODUCT_BUNDLE_IDENTIFIER', bid), ('EXECUTABLE_NAME', name), ('PRODUCT_NAME', name), ('MODULE_VERSION', ver),
             ('DEVELOPMENT_LANGUAGE', 'en'), ('PRODUCT_BUNDLE_PACKAGE_TYPE', 'KEXT')):
    s = re.sub(r'\$[({]' + k + r'[)}]', v, s)
left = re.findall(r'\$[({][A-Za-z_:0-9]+[)}]|\$[A-Z][A-Z_]{2,}\b', s)
if left: sys.exit('unsubstituted build variables: %s' % left)
d = plistlib.loads(s.encode())
for v in d.get('IOKitPersonalities', {}).values():
    if 'WiFiConfig' in v: v['WiFiConfig'] = {}  # drop upstream's sample networks, no credentials ship
if re.search(r'ssid|password', plistlib.dumps(d).decode(), re.I): sys.exit('credentials left in Info.plist')
open(dst, 'wb').write(plistlib.dumps(d))
PY
  plutil -lint -s "$K/Contents/Info.plist"
  echo "built $K"
}
if [ "${NET3P_EXPERIMENTAL:-0}" = 1 ]; then itlwm; fi
