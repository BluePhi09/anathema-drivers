#!/bin/bash
# build.sh OUT: btfront for x86_64 macOS, on Linux. SDK= the macOS SDK, M27AOT= the signer (its ad hoc signature carries ent.plist)
set -e; o=$(realpath -m "${1:?OUT}"); cd "$(dirname "$0")"; F=../../AnathemaBTFirmware
nice -n 39 chrt -b 0 clang -target x86_64-apple-macos14.0 -isysroot "${SDK:-$HOME/m27/sdk/MacOSX.sdk}" -fuse-ld=lld -O2 -g0 -fobjc-arc -Wall -Wno-unused -I$F -framework Foundation -framework IOKit -framework IOUSBHost main.m front.c $F/btfw.c $F/btfw_intel.c $F/btfw_rtl.c $F/btfw_mtk.c $F/btfw_qca.c -o "$o"
"${M27AOT:?}" --sign "$o" --ident net.summyt.anathema.btfront --entitlements ent.plist; ls -l "$o"
