#!/bin/bash
# package_prebuilt.sh: build RealtekRTL8111.kext and IntelMausiEthernet.kext on a Mac (needs Xcode) and tar them for
# release, so a Linux stick build can add them without an Apple toolchain.
#   usage: package_prebuilt.sh [OUT.tar.gz]      default: ./anathema-net3p-kexts.tar.gz
# Both drivers are GPLv2. The tarball carries SOURCES.txt (upstream URLs, pinned commits, our patches) and the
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
cp "$here"/*.patch "$here/build.sh" "$here/kmod_glue.c" "$t/pkg/source/"
{
  echo "RealtekRTL8111.kext and IntelMausiEthernet.kext, by Laura Mueller (Mieze), GPLv2."
  echo "Built for the Anathema macOS 27 kext collection with source/build.sh from these trees:"
  grep -E '^fetch ' "$here/build.sh" | awk '{print "  " $3 " @ " $4}'
  echo "plus the patches in source/."
} > "$t/pkg/SOURCES.txt"
COPYFILE_DISABLE=1 tar -C "$t/pkg" -czf "$out" .
echo "$out"; shasum -a 256 "$out"
