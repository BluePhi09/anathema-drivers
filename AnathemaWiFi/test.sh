#!/bin/bash
# host test of the firmware parser: ./test.sh [file.ucode]
set -e
cd "$(dirname "$0")"
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
clang -Wall -Wextra -g -fsanitize=address,undefined fw.c test_fw.c -o "$t/test_fw"
"$t/test_fw" "$@"
