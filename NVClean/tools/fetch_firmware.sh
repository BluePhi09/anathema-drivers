#!/bin/bash
# Fetch NVIDIA's GSP firmware from NVIDIA's Linux driver package and verify it.
#   gsp_tu10x.bin, ucodes_tu10x.bin   Turing (TU10x/TU11x); embedded in the kext
#   gsp_ga10x.bin, ucodes_ga10x.bin   Ampere GA10x, Ada and Blackwell GB20x (nv-firmware.h); too large for the kext
#                                     collection, so they go to /private/var/db/nvclean/ on the target (README.md)
#   NVIDIA-Driver-License.txt         the licence the images come under (the package's LICENSE), kept with them
# The firmware is under NVIDIA's own licence: it is downloaded at build time and never committed.
# usage: tools/fetch_firmware.sh OUTDIR   -> OUTDIR/*.bin
set -euo pipefail
VER=620.70.06
RUN=NVIDIA-Linux-x86_64-$VER.run
URL=https://download.nvidia.com/XFree86/Linux-x86_64/$VER/$RUN
RUN_SHA=29118e3abd08c07559bcca3d9c76238d039490af0362a2e5bcfcbe7204afd4b1
IMAGES=(gsp_tu10x.bin ucodes_tu10x.bin gsp_ga10x.bin ucodes_ga10x.bin)
SHAS=(92af243e48c22325568ce24ef2edf5fa257b9bacc10a18fd38342cddeaf83fd8
      db482009e834e26e901bfdf1f3428d1ab54b59b645ea9b987d0f6f14f4567a4f
      26a32926507e19e8c92911ed6a9b7981c9699c7a10bb78cc76b4f4abcbff84b6
      b8f3d94d33cc284da4e0b758f069271818694b2ce8b50769d6a14b46df5d3cbf)
OUT=$(mkdir -p "$1" && cd "$1" && pwd)
check() { echo "$2  $1" | sha256sum -c --quiet - || { echo "SHA-256 mismatch: $1" >&2; exit 1; }; }
ok() { [ -f "$1" ] && echo "$2  $1" | sha256sum -c --quiet - 2>/dev/null; }
all=1
for i in "${!IMAGES[@]}"; do ok "$OUT/${IMAGES[$i]}" "${SHAS[$i]}" || all=0; done
[ -f "$OUT/NVIDIA-Driver-License.txt" ] || all=0
if [ $all = 1 ]; then echo "firmware present"; exit 0; fi
CACHE=${NV_RUN_CACHE:-$OUT/.cache}; mkdir -p "$CACHE"
ok "$CACHE/$RUN" $RUN_SHA || curl -fL --retry 3 -o "$CACHE/$RUN" "$URL"
check "$CACHE/$RUN" $RUN_SHA
T=$(mktemp -d "$OUT/.x.XXXXXX"); trap 'rm -rf "$T"' EXIT
NAMES=(LICENSE); for f in "${IMAGES[@]}"; do NAMES+=("firmware/$f"); done
tail -n +1019 "$CACHE/$RUN" | zstd -dc | tar -x -C "$T" "${NAMES[@]}" \
  || tail -n +1019 "$CACHE/$RUN" | zstd -dc | tar -x -C "$T" --wildcards "${NAMES[@]/#/*/}"
for f in "${IMAGES[@]}"; do find "$T" -name "$f" -exec mv {} "$OUT/$f" \; ; done
find "$T" -maxdepth 2 -name LICENSE -exec mv {} "$OUT/NVIDIA-Driver-License.txt" \;
echo "These files are NVIDIA's, under the NVIDIA Driver License Agreement: $OUT/NVIDIA-Driver-License.txt"
for i in "${!IMAGES[@]}"; do check "$OUT/${IMAGES[$i]}" "${SHAS[$i]}"; done
ls -l "$OUT"/*.bin
