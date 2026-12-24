#!/bin/bash
# package_prebuilt.sh: build RealtekRTL8111.kext and IntelMausiEthernet.kext on a Mac (needs Xcode) and tar them for
# release, so a Linux stick build can add them without an Apple toolchain.
#   usage: package_prebuilt.sh [OUT.tar.gz]      default: ./anathema-net3p-kexts.tar.gz
# Both drivers are GPLv2. With NET3P_EXPERIMENTAL=1 in the environment the build also has itlwm.kext (GPLv2, Intel
# firmware under the iwlwifi license), which is packaged too, with that license as LICENSE-iwlwifi-firmware.txt. The tarball carries SOURCES.txt (upstream URLs, pinned commits, our patches) and the
# patches themselves, which is the corresponding source together with the pinned upstream trees.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$PWD/anathema-net3p-kexts.tar.gz}
case $out in /*) ;; *) out=$PWD/$out;; esac
[ "$(uname)" = Darwin ] && command -v xcrun >/dev/null || { echo "needs macOS with Xcode (xcrun)" >&2; exit 1; }
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
bash "$here/build.sh" "$t/build" >"$t/build.log" 2>&1 || { tail -20 "$t/build.log" >&2; echo "build failed" >&2; exit 1; }
mkdir -p "$t/pkg/source"
cp -R "$t/build/RealtekRTL8111.kext" "$t/build/IntelMausiEthernet.kext" "$t/pkg/"
for k in AppleIGC AppleIGB AtherosE2200Ethernet itlwm; do [ -d "$t/build/$k.kext" ] && cp -R "$t/build/$k.kext" "$t/pkg/"; done
if [ -d "$t/build/itlwm.kext" ]; then cp "$t/build/.src/itlwm/iwlwifi-firmware-license" "$t/pkg/LICENSE-iwlwifi-firmware.txt"; fi
cp "$here"/*.patch "$here/build.sh" "$here/kmod_glue.c" "$t/pkg/source/"
{
  echo "RealtekRTL8111.kext and IntelMausiEthernet.kext, by Laura Mueller (Mieze), GPLv2."
  echo "Built for the Anathema macOS 27 kext collection with source/build.sh from these trees:"
  grep -E '^fetch ' "$here/build.sh" | awk '{print "  " $3 " @ " $4}'
  if [ "${NET3P_EXPERIMENTAL:-0}" = 1 ]; then
    echo "Experimental drivers (GPLv2; itlwm's firmware is under Intel's iwlwifi license, see LICENSE-iwlwifi-firmware.txt):"
    grep -E '^ +fetch ' "$here/build.sh" | awk '{print "  " $3 " @ " $4}'
  fi
  echo "plus the patches in source/."
} > "$t/pkg/SOURCES.txt"
COPYFILE_DISABLE=1 tar -C "$t/pkg" -czf "$out" .
echo "$out"; shasum -a 256 "$out"
