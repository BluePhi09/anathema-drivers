#!/usr/bin/env bash
# build_smoke.sh [OUT]: agpu-smoke for x86_64 macOS on Linux, without Apple's SDK: clang with m27aot's hand-written
# libSystem headers (tools/m27/aot/rt/sdkfree), and link stubs written here from the names the object imports.
# Needs clang, ld64.lld and llvm-nm. The result is signed ad hoc by the linker.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); S=$(cd "$here/../../../aot/rt/sdkfree" && pwd); out=${1:-$here/agpu-smoke}
W=$(mktemp -d "${out%/*}/.smoke.XXXX"); trap 'rm -rf "$W"' EXIT
clang -target x86_64-apple-macos14.0 -O2 -Wall -Wextra -Werror -fno-stack-protector -nostdinc -isystem "$(clang -print-resource-dir)/include" -isystem "$S" \
	-c "$here/agpu-smoke.c" -o "$W/o.o"
stub() { # file install-name pattern: the object's undefined names that match (-v: that do not)
	printf -- "--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: '%s'\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ %s ]\n...\n" \
		"$2" "$( (llvm-nm -u "$W/o.o" | awk '{print $NF}'; echo dyld_stub_binder) | grep -E ${4:-} "$3" | paste -sd, | sed 's/,/, /g')" > "$W/$1.tbd"; }
stub IOKit /System/Library/Frameworks/IOKit.framework/Versions/A/IOKit '^_IO'
stub CF /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation '^_CF'
stub System /usr/lib/libSystem.B.dylib '^_(IO|CF)' -v
ld64.lld -arch x86_64 -platform_version macos 14.0 14.0 -adhoc_codesign -o "$out" "$W/o.o" "$W/IOKit.tbd" "$W/CF.tbd" "$W/System.tbd"
echo "built $out"
