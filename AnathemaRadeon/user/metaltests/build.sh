#!/bin/bash
# build.sh OUT        the Metal test programs for macOS, cross-built with LLVM's clang and ld64.lld.     SDK=macOS SDK (the full one)
set -euo pipefail
[ $# = 1 ] || { sed -n 2p "$0" >&2; exit 1; }
: "${SDK:?}"
here=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1"; out=$(cd "$1" && pwd)
for n in memory reader writer; do
	clang -target x86_64-apple-macos14 -isysroot "$SDK" -O1 -fobjc-arc -fblocks -Wall -c "$here/$n.m" -o "$out/$n.o"
	ld64.lld -arch x86_64 -platform_version macos 14.0 14.0 -syslibroot "$SDK" -adhoc_codesign -o "$out/$n" "$out/$n.o" \
		-framework Foundation -framework Metal -framework IOSurface -framework CoreFoundation -framework CoreGraphics -lobjc -lSystem
	rm "$out/$n.o"
done
cp "$here/org.anathema.frame11.plist" "$here/run.sh" "$out/"
