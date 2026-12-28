#!/bin/bash
# Builds AnathemaRadeon.kext here as an installer carries it, like the other kexts' build.sh (through ../portable/build.sh, Linux only):
# amdgpu of FreeBSD's drm-kmod and FreeBSD's own files at pinned commits, AMD's firmware for the chips in Info.plist inside, checked by
# SHA-256 (fetch_firmware.py). build.py is the long way, for every other chip and for the tests.
#   RADEON_WORK  the folder for sources and objects (default ${WORK:-~/m27}/radeon, about 3 GB)
#   DRMKMOD, FBSD_SYS  checkouts to use instead of fetching
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); cd "$here"
[ "$(uname)" = Linux ] || { echo "AnathemaRadeon: built on Linux only" >&2; exit 1; }
W=${RADEON_WORK:-${WORK:-$HOME/m27}/radeon}; mkdir -p "$W"
# build.py calls the plain clang: the one in portable/ puts a header of the SDK in front of every file
PATH=$(echo "$PATH" | tr : '\n' | grep -vxF "$(cd ../portable && pwd)" | paste -sd:); export PATH

fetch() { # FOLDER URL COMMIT [ONLY THIS SUBFOLDER]
	local d=$W/$1
	[ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" = "$3" ] && [ -z "$(git -C "$d" status --porcelain)" ] && return
	[ ! -e "$d" ] || { echo "AnathemaRadeon: $d is not a clean $3" >&2; return 1; }
	git init -q "$d.part"; git -C "$d.part" config remote.origin.url "$2"
	[ -z "${4:-}" ] || { git -C "$d.part" config remote.origin.promisor true; git -C "$d.part" sparse-checkout set "$4"; }
	git -C "$d.part" fetch -q --depth 1 ${4:+--filter=blob:none} origin "$3"
	git -C "$d.part" checkout -q FETCH_HEAD; mv "$d.part" "$d"
}
[ -n "${DRMKMOD:-}" ] || { fetch drm-kmod https://github.com/freebsd/drm-kmod a6dd136bda189c218af82fb446a7f3f7b1ae32ab; export DRMKMOD=$W/drm-kmod; }
[ -n "${FBSD_SYS:-}" ] || { fetch freebsd-src https://github.com/freebsd/freebsd-src be7ed462ef97d6dc30c842169a634bacd1972f58 sys; export FBSD_SYS=$W/freebsd-src/sys; }
export RADEON_CHIPS=green_sardine REQUIRE_FIRMWARE=1 FIRMWARE=$W/firmware
python3 -I fetch_firmware.py "$FIRMWARE" "$RADEON_CHIPS"
export SDK=${ANATHEMA_SDK:-${SDK:-}} KEXTLD=${ANATHEMA_KEXTLD:-${KEXTLD:-}}
python3 -I build.py "$W/out"
rm -rf AnathemaRadeon.kext && cp -R "$W/out/AnathemaRadeon.kext" .
# AMD allows its firmware to be passed on only with its notice, so the notice travels inside the kext
grep -q 'Advanced Micro Devices' "$FIRMWARE/LICENSE.amdgpu" || { echo "AnathemaRadeon: AMD's notice is missing" >&2; exit 1; }
mkdir -p AnathemaRadeon.kext/Contents/Resources && cp "$FIRMWARE/LICENSE.amdgpu" AnathemaRadeon.kext/Contents/Resources/
