#!/bin/bash
# Host test of re.cpp (any Linux or Mac, no kernel headers)
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d ./tests/tmp.XXXXXX)
${CXX:-clang++} -std=gnu++17 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -Wall -Wno-macro-redefined -Wno-unused-function -Wno-unused-variable \
	-I. -I../AnathemaRGE/tests/stub tests/re_test.cpp re.cpp rgephy.cpp -o "$out/re_test"
${CXX:-clang++} -std=gnu++17 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -Wall -Wno-macro-redefined -Wno-unused-function -Wno-unused-variable \
	-I. -I../AnathemaRGE/tests/stub tests/eeprom_test.cpp -o "$out/eeprom_test"
r=0; "$out/re_test" || r=$?
"$out/eeprom_test" > "$out/log" || { r=1; grep -v '^0' "$out/log"; }
rm "$out/re_test" "$out/eeprom_test" "$out/log"; rmdir "$out"
exit $r
