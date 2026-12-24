#!/bin/bash
# Host test of rge.cpp and rge_r26.cpp (any Linux or Mac, no kernel headers). Fetches the microcode like build.sh does.
set -e
cd "$(dirname "$0")/.."
grep -qs rtl8125bp_mac_bps rge_fw.h || python3 -I fetch_firmware.py .
# every id the driver has code for must be in the plist, or IOKit never asks it (10ec:3000 = Killer E3000, an RTL8125A)
for id in 0x812510ec 0x812610ec 0x300010ec; do
	grep -A1 '<key>IOPCIMatch</key>' Info.plist | grep -q "$id" || { echo "FAIL: $id is not in Info.plist's IOPCIMatch"; exit 1; }
done
out=$(mktemp -d ./tests/tmp.XXXXXX)
${CXX:-clang++} -std=gnu++17 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -Wall -Wno-macro-redefined -Wno-unused-function -Wno-unused-variable \
	-DRGE_HOST_TEST -I. -Itests/stub tests/rge_test.cpp rge.cpp rge_r26.cpp -o "$out/rge_test"
r=0; "$out/rge_test" || r=$?
rm "$out/rge_test"; rmdir "$out"
exit $r
