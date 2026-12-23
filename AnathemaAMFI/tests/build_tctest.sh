#!/bin/bash
# Build tctest (tctest.c) for x86_64 macOS on Linux: LLVM clang + ld64.lld against the macOS SDK's .tbd stubs, then an
# ad-hoc signature from m27aot's signer (ld64.lld signs only arm64).
#   build_tctest.sh OUT     SDK= the full MacOSX.sdk (default ${WORK:-~/m27}/sdk/MacOSX.sdk), M27AOT= a built m27aot
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: build_tctest.sh OUT}
sdk=${SDK:-${WORK:-$HOME/m27}/sdk/MacOSX.sdk}
[ -f "$sdk/System/Library/Frameworks/Security.framework/Security.tbd" ] || { echo "no Security.framework stubs in $sdk" >&2; exit 1; }
clang -target x86_64-apple-macos13 -isysroot "$sdk" -fuse-ld=lld -O1 -Wall -Wno-deprecated-declarations \
	-framework Security -framework CoreFoundation -o "$out" "$here/tctest.c"
"${M27AOT:-m27aot}" --sign "$out" --ident net.summyt.anathema.tctest
