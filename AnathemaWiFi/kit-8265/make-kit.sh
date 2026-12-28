#!/bin/bash
# Packs the test kit for one tester with an Intel 8265 or 8260:
#   make-kit.sh OUT --assets DIR --core FILE --kext AnathemaWiFi.kext --firmware DIR
# --assets    the assets of the released bundle, unchanged: only our driver is added, so that nothing else differs from the release
# --core      anathema-core of that release for macOS (x86_64)
# --kext      built with IWL_FW=.../iwlwifi-8265-36.ucode (or iwlwifi-8000C-36.ucode), from this folder's driver
# --firmware  the folder fetch_firmware.py filled: that file and Intel's licence
# The kit contains Intel's firmware: it goes to the tester only, with the licence beside it, and never into git or a public place.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); kexts=$here/../..
die() { echo "make-kit: $*" >&2; exit 1; }
out=${1:?usage: make-kit.sh OUT --assets DIR --core FILE --kext KEXT --firmware DIR}; shift
assets= core= kext= fw=
while [ $# -gt 0 ]; do case $1 in --assets) assets=$2;; --core) core=$2;; --kext) kext=$2;; --firmware) fw=$2;; *) die "unknown option $1";; esac; shift 2; done
[ ! -e "$out" ] || die "$out exists"
sum() { python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "$1"; }
[ "$(sum "$fw/LICENCE.iwlwifi_firmware")" = 16d5040c7cf851fc693b7542e20870935b99802533ea1bfd231c377a2305e5c5 ] || die "Intel's licence isn't in $fw, or it is another text"
file "$core" | grep -q 'Mach-O.*x86_64' || die "$core isn't a program for macOS on x86_64"
ls -d "$assets"/*.kext >/dev/null 2>&1 && [ -f "$assets/BOOTX64.EFI" ] || die "$assets doesn't look like a release's assets"
for k in AnathemaWiFi AnxWiFi80211; do [ ! -e "$assets/$k.kext" ] || die "the release has a Wi-Fi driver already ($k.kext); only one can take the card"; done
# the firmware is in the program byte for byte, and it is one of the two files we know
python3 - "$kext/Contents/MacOS/AnathemaWiFi" "$fw" <<'P' || die "the kext doesn't carry the firmware from $fw"
import hashlib, sys
known = {"iwlwifi-8265-36.ucode": "1336afcd028ed094d1fe33893c84c273bb5711be52970040344a75a12f276d56",
         "iwlwifi-8000C-36.ucode": "479931721f5e168d69d67c297c11738acd75da390adb94f96030a1055f4cf57a"}
program, n = open(sys.argv[1], "rb").read(), 0
for name, want in known.items():
    try: d = open(f"{sys.argv[2]}/{name}", "rb").read()
    except FileNotFoundError: continue
    if hashlib.sha256(d).hexdigest() == want and d in program: n += 1; print("firmware:", name)
sys.exit(not n)
P
grep -aq anxwifi_swgroup "$kext/Contents/MacOS/AnathemaWiFi" || die "this driver is older than the kit (no anxwifi_swgroup)"
mkdir -p "$out/assets"
cp -R "$assets"/*.kext "$assets/BOOTX64.EFI" "$out/assets/"; cp -R "$kext" "$out/assets/AnathemaWiFi.kext"
[ ! -f "$assets/anfb" ] || cp "$assets/anfb" "$out/assets/"
cp "$core" "$out/anathema-core"; cp "$kexts/try-driver.sh" "$kexts/wifi-report.sh" "$here/wifi-8265.sh" "$out/"; cp "$here/README.txt" "$out/READ ME FIRST.txt"
mkdir "$out/LICENSES"; cp "$fw/LICENCE.iwlwifi_firmware" "$out/LICENSES/"; cp "$kexts/LICENSE" "$out/LICENSES/Anathema-LICENSE"
(cd "$out" && find . -type f ! -name 'SHA256SUMS*' -print0 | LC_ALL=C sort -z | xargs -0 python3 -c 'import hashlib,sys
for p in sys.argv[1:]: print(hashlib.sha256(open(p, "rb").read()).hexdigest() + "  " + p)' >SHA256SUMS.new && mv SHA256SUMS.new SHA256SUMS)
echo "make-kit: $out, $(du -sh "$out" | cut -f1). For the tester only."
