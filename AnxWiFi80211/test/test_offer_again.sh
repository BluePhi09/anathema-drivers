#!/bin/bash
# An unload that the kernel refuses because another program holds the bus object: the card must have its driver again. The bus object's
# own start, stop and free, anx_offer_again.h and fw_file.cpp with real threads, on a catalogue made up here. SPDX-License-Identifier: BSD-3-Clause
# test_offer_again.sh FOLDER-FOR-THE-PROGRAM [mutants]; SRC, HSRC=FILE another AnxWiFiController.cpp, anx_offer_again.h
set -e; cd "$(dirname "$0")"; t=$1; mkdir -p "$t"; src=${SRC:-../src/AnxWiFiController.cpp} h=${HSRC:-../include/anx_offer_again.h}
body() { awk -v f="$1" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$src"; }
{ grep -v '^#include\|^#pragma' "$h"; body 'bool AnxWiFiBus::start('; body 'void AnxWiFiBus::stop('; body 'void AnxWiFiBus::free('; } > "$t/offer_again.inc"
grep -v '^#include' ../../shared/fw_file.cpp > "$t/fw_file.inc"
${CXX:-clang++} -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -I"$t" test_offer_again.cpp -lpthread -o "$t/test_offer_again"
timeout 60 "$t/test_offer_again"
[ "$2" = mutants ] || exit 0
i=0 missed=0
while IFS='|' read -r what edit; do i=$((i + 1)); mkdir -p "$t/m$i"; v=HSRC f=$h; case $edit in S:*) v=SRC f=$src ;; esac; perl -0pe "${edit#S:}" "$f" > "$t/m$i/m.cpp"
	cmp -s "$f" "$t/m$i/m.cpp" && { echo "VOID $i: $what changes nothing"; missed=$((missed + 1)); continue; }
	if env $v="$t/m$i/m.cpp" bash ./test_offer_again.sh "$t/m$i" > "$t/m$i/log" 2>&1; then echo "MISSED $i: $what"; missed=$((missed + 1)); else echo "caught $i: $what: $(grep -m1 'FAIL\|rror' "$t/m$i/log" | cut -c1-110)"; fi
done <<'M'
card not offered again|S:s/\tanxOfferAgain\(provider\);\n//
personalities not kept|S:s/\tanxKeepPersonalities\([^\n]*\n//
personalities not given back|s/\t\tgIOCatalogue->addDrivers\([^\n]*\n/\t\t;\n/
offered at once|s/kAnxOfferAgainMs = 5000/kAnxOfferAgainMs = 1/
personalities never let go|s/\tOSSafeReleaseNULL\(a\);\n//
let go but still pointed at|s/\tgAnxPersonalities = nullptr;\n//
kept once per card|s/\tif \(gAnxPersonalities\)\n\t\treturn;\n//; s/OSCompareAndSwapPtr\(nullptr, keep, \(void \*volatile \*\)&gAnxPersonalities\)/(gAnxPersonalities = keep)/
M
echo "$i mutants, $missed missed"; [ $missed = 0 ]
