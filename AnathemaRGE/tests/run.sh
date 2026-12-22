#!/bin/bash
# Host test of rge.cpp and rge_r26.cpp (any Linux or Mac, no kernel headers). Fetches the microcode like build.sh does.
set -e
cd "$(dirname "$0")/.."
grep -qs rtl8125bp_mac_bps rge_fw.h || python3 -I fetch_firmware.py .
out=$(mktemp -d ./tests/tmp.XXXXXX)
${CXX:-clang++} -std=gnu++17 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -Wall -Wno-macro-redefined -Wno-unused-function -Wno-unused-variable \
	-DRGE_HOST_TEST -I. -Itests/stub tests/rge_test.cpp rge.cpp rge_r26.cpp -o "$out/rge_test"
r=0; "$out/rge_test" || r=$?
rm "$out/rge_test"; rmdir "$out"
exit $r
