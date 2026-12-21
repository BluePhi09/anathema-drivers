#!/bin/bash
# Build vcn_dec_probe: a host check, then the macOS program, cross-built with LLVM clang and lld.
# usage: build.sh OUT        SDK=macOS SDK (the full one)   LIBDRM_INC=libdrm's include/drm
set -euo pipefail
[ $# = 1 ] || { sed -n '3p' "$0" >&2; exit 1; }
: "${SDK:?}" "${LIBDRM_INC:?}"
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"; out=$(cd "$1" && pwd)
cc -std=c11 -O2 -Wall -Wextra "$here/vcn_dec_probe.c" -o "$out/vcn_dec_probe-host"
"$out/vcn_dec_probe-host" --dry-run
clang -target x86_64-apple-macos13 -isysroot "$SDK" -fuse-ld=lld -O2 -Wall -Wextra -I"$here" -I"$here/.." -I"$LIBDRM_INC" \
	"$here/vcn_dec_probe.c" "$here/../andrm.c" "$here/../andrm_iokit.c" -framework IOKit -framework CoreFoundation \
	-o "$out/vcn_dec_probe"
sha256sum "$out/vcn_dec_probe"
