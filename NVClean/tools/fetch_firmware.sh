#!/bin/bash
# Fetch NVIDIA's GSP firmware for TU10x/TU11x from NVIDIA's Linux driver package and verify it.
# The firmware is under NVIDIA's own licence: it is downloaded at build time and never committed.
# usage: tools/fetch_firmware.sh OUTDIR   -> OUTDIR/gsp_tu10x.bin OUTDIR/ucodes_tu10x.bin
set -euo pipefail
VER=620.70.06
RUN=NVIDIA-Linux-x86_64-$VER.run
URL=https://download.nvidia.com/XFree86/Linux-x86_64/$VER/$RUN
RUN_SHA=29118e3abd08c07559bcca3d9c76238d039490af0362a2e5bcfcbe7204afd4b1
GSP_SHA=92af243e48c22325568ce24ef2edf5fa257b9bacc10a18fd38342cddeaf83fd8
UC_SHA=db482009e834e26e901bfdf1f3428d1ab54b59b645ea9b987d0f6f14f4567a4f
OUT=$(mkdir -p "$1" && cd "$1" && pwd)
check() { echo "$2  $1" | sha256sum -c --quiet - || { echo "SHA-256 mismatch: $1" >&2; exit 1; }; }
ok() { [ -f "$1" ] && echo "$2  $1" | sha256sum -c --quiet - 2>/dev/null; }
if ok "$OUT/gsp_tu10x.bin" $GSP_SHA && ok "$OUT/ucodes_tu10x.bin" $UC_SHA; then echo "firmware present"; exit 0; fi
CACHE=${NV_RUN_CACHE:-$OUT/.cache}; mkdir -p "$CACHE"
ok "$CACHE/$RUN" $RUN_SHA || curl -fL --retry 3 -o "$CACHE/$RUN" "$URL"
check "$CACHE/$RUN" $RUN_SHA
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
tail -n +1019 "$CACHE/$RUN" | zstd -dc | tar -x -C "$T" firmware/gsp_tu10x.bin firmware/ucodes_tu10x.bin \
  || tail -n +1019 "$CACHE/$RUN" | zstd -dc | tar -x -C "$T" --wildcards '*/firmware/gsp_tu10x.bin' '*/firmware/ucodes_tu10x.bin'
for f in gsp_tu10x.bin ucodes_tu10x.bin; do find "$T" -name $f -exec mv {} "$OUT/$f" \; ; done
check "$OUT/gsp_tu10x.bin" $GSP_SHA; check "$OUT/ucodes_tu10x.bin" $UC_SHA
ls -l "$OUT"/*.bin
