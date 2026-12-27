#!/bin/bash
# test.sh [ROUNDS]: host test of front.c, no macOS and no adapter needed
cd "$(dirname "$0")" && o=$(mktemp -d "${TMPDIR:-/tmp}/front.XXXXXX") || exit 1; trap 'rm -f "$o/t"; rmdir "$o"' EXIT
${CC:-clang} -std=gnu2x -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover front.c test_front.c -o "$o/t" && "$o/t" "${1:-2000}"
