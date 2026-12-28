#!/bin/bash
# Is a byte handed to a card or sent into the air that nobody wrote? The drivers' own sources, built with clang's MemorySanitizer, looked at
# at every doorbell (test/host/unset.h); then each header's sequence word is left out again, as in 0.1.3, and the test must say so.
# A find is named with SENT_WHERE=1 MSAN_OPTIONS=halt_on_error=0:exitcode=0.
cd "$(dirname "$0")/.." || exit 1
t=$(mktemp -d) || exit 1
trap 'rm -rf "$t"' EXIT
M="-O1 -g -w -fsanitize=memory -fsanitize-recover=memory -fsanitize-memory-track-origins"
echo 'int main(void) { return 0; }' > "$t/x.c"
clang $M "$t/x.c" -o "$t/x" 2>/dev/null && "$t/x" || { echo "unset.sh: SKIPPED, this clang has no MemorySanitizer"; exit 0; }
sh test/host/forward.sh "$t/inc"
ws="src/crypto/sha1.c src/crypto/sha2.c src/crypto/hmac.c src/crypto/aes.c src/crypto/cmac.c src/crypto/ec_p256_m31.c src/crypto/key_wrap.c src/crypto/pkcs5_pbkdf2.c src/wpa/wpa.c src/wpa/pmf.c src/wpa/sae.c"
objs() { local n=$1 o= f; shift; for f in "$@"; do clang $M -Isrc/crypto -Isrc/iwl -Isrc/mt76 -c $f -o "$t/$n-$(basename $f).o" || return 1; o="$o $t/$n-$(basename $f).o"; done; echo $o; }
one() { # one TREE TEST OBJECTS...
	local tree=$1 n=$2; shift 2
	(cd "$tree" && clang++ -std=gnu++17 $M -fno-access-control -I"$t/inc" -Isrc/crypto -Isrc/iwl -Isrc/mt76 test/host/$n.cpp "$@" -o "$t/$n") || return 2
	MSAN_OPTIONS=halt_on_error=0:exitcode=0 "$t/$n" 2>&1 | tail -25; return ${PIPESTATUS[0]}; }
bad=0
I=$(objs i $ws src/iwl/fw.c src/iwl/iwl_devices.c src/iwl/bss_params.c src/iwl/amrr.c src/iwl/gen3/pnvm.c) || exit 1
T=$(objs t $ws src/mt76/mt76_fw.c src/mt76/mt76_air.c) || exit 1
one . test_unset_iwl $I || bad=1
one . test_unset_mt76 $T || bad=1
mkdir -p "$t/m/AnathemaWiFi"; ln -s "$PWD/../shared" "$t/m/shared"
for f in *; do case $f in src|test) cp -R $f "$t/m/AnathemaWiFi/";; *) ln -s "$PWD/$f" "$t/m/AnathemaWiFi/$f";; esac; done
mutant() { # mutant "FILES" SED TEST OBJECTS...: the edit in all of them
	local fs=$1 s=$2 n=$3 r f; shift 3
	for f in $fs; do sed -i "$s" "$t/m/AnathemaWiFi/$f"
		cmp -s "$f" "$t/m/AnathemaWiFi/$f" && { echo "unset.sh: '$s' changes nothing in $f"; bad=1; }; done
	one "$t/m/AnathemaWiFi" $n "$@" > "$t/out" 2>&1; r=$?
	for f in $fs; do cp "$f" "$t/m/AnathemaWiFi/$f"; done
	[ $r = 1 ] && grep -q "^UNSET" "$t/out" && echo "caught: $fs: $s" || { echo "unset.sh: NOT caught ($r): $fs: $s"; tail -3 "$t/out"; bad=1; }; }
mutant "src/iwl/IwlBackend.cpp src/iwl/gen1/IwlGen1.inc" 's/hdr\[24\] = {}/hdr[24]/;/wle16(mh + 22, 0)/d' test_unset_iwl $I
mutant src/mt76/Mt76Backend.cpp '/bzero(txp, sizeof/d' test_unset_mt76 $T
exit $bad
