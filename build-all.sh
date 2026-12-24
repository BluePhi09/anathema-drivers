#!/bin/bash
# Build every kext an installation gets (crates/anathema-core/data/kexts.json: required and always) into one folder, for
# a release bundle's assets/. Fails when a single one does: a driver left out of a bundle is only missed by its users.
#
# usage: tools/m27/kext/build-all.sh OUTDIR     on a Mac with Xcode, or on Linux as portable/build.sh says (SDK, KEXTLD)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: build-all.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
names=$(python3 -I -c '
import json, sys
print("\n".join(k["kext"] for k in json.load(open(sys.argv[1]))["kexts"] if k["ship"] in ("required", "always")))
' "$here/../../../crates/anathema-core/data/kexts.json")
export WIFI_FW=files   # Wi-Fi: no firmware in the kext, the person's PC fetches it (data/firmware.json)
for k in $names; do
	[ ! -e "$out/$k.kext" ] || { echo "build-all.sh: $out/$k.kext is there already, give an empty folder" >&2; exit 1; }
	at=$here/$k
	if [ "$k" = NVClean ]; then
		# its own build script, for Linux only, with the plain clang: portable/clang puts a header of the SDK in front of every file, and most of
		# NVIDIA's code is compiled without the SDK. NVC_NO_FIRMWARE: NVIDIA's firmware may not be handed on; the person's PC fetches it (data/firmware.json)
		at=${NVC_WORK:-${WORK:-$HOME/m27}/nvclean}
		NVC_NO_FIRMWARE=1 NVC_WORK=$at ANATHEMA_KEXTLD=${KEXTLD:-$here/../../../target/release/anathema-kextld} bash "$here/NVClean/build.sh"
	elif [ "$(uname)" = Darwin ]; then (cd "$here/$k" && bash ./build.sh); else bash "$here/portable/build.sh" "$here/$k"; fi > "$out/$k.log" 2>&1 ||
		{ tail -n 20 "$out/$k.log" >&2; echo "build-all.sh: $k failed (log: $out/$k.log)" >&2; exit 1; }
	cp -R "$at/$k.kext" "$out/"
	rm -f "$here/$k/$k" # the program beside its kext would make the checkout count as changed (engine-bundle.sh)
	echo "$k"
done
