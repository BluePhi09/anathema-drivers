#!/bin/bash
# card_back.sh: test/host/test_card_back.cpp, then with each rule of card_back.h taken out once
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test" "$t/src/mlme"; cp -r test/host "$t/test/"; cp src/mlme/card_back.h "$t/src/mlme/"; cp -r ../shared "$d/"
sh "$t/test/host/forward.sh" "$t/inc"
run() { clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -I"$t/inc" "$t/test/host/test_card_back.cpp" -o "$t/m" && ASAN_OPTIONS=detect_leaks=0 timeout 60 "$t/m" > "$t/out" 2>&1; }
run || { cat "$t/out"; exit 1; }
cat "$t/out"; bad=0 n=0 H=$t/src/mlme/card_back.h
while IFS='|' read -r from to; do
	grep -qF "$from" src/mlme/card_back.h || { echo "card_back: '$from' is not there"; bad=1; continue; }
	F=$from T=$to perl -0pe '$i = index($_, $ENV{F}); substr($_, $i, length $ENV{F}) = $ENV{T}' src/mlme/card_back.h > "$H"
	n=$((n + 1)); run && { echo "card_back: NOT caught: $from"; bad=1; }
	[ -s "$t/out" ] || { echo "card_back: does not build: $from"; bad=1; }; : > "$t/out"
done <<'M'
kept.saved && sameplace(pci) &&|kept.saved &&
!(v & 1) && (v & ~0xfu)|(v & ~0xfu)
anaPCIBackForget(&kept);|
if (restore(pci))|if (go(), restore(pci))
if (!r)|if (r)
d && d->getLength() == sizeof b.kept|d
pci->setProperty(kKept, &kept, sizeof kept);|;
pci->removeProperty(kKept);|;
b.bar = b.kept.bar;|
M
[ $bad = 0 ] && echo "card_back: $n of $n mutants caught"; exit $bad
