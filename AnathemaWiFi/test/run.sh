#!/bin/bash
# host tests: the firmware file parser, the WPA2 station logic (with the OpenBSD crypto it uses) and the CCMP
# replay counters
set -e
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
CF="-Wno-pointer-sign -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -fsanitize=address,undefined"
clang $CF -Isrc/crypto src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2}.c src/wpa/wpa.c test/test_wpa.c -o "$t/test_wpa"
"$t/test_wpa"
clang $CF test/test_ccmp_replay.c -o "$t/test_ccmp_replay"
"$t/test_ccmp_replay"
clang $CF src/iwl/fw.c src/iwl/test_fw.c -o "$t/test_fw"
"$t/test_fw" "$@"
