#!/bin/bash
# host test of AnathemaMetalNub; CXX=clang++ for clang
set -e
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
for f in IOKit/IOLib.h IOKit/graphics/IOAccelerator.h libkern/c++/OSString.h pexpert/pexpert.h; do mkdir -p "$T/kit/${f%/*}"; : > "$T/kit/$f"; done
for o in -O0 -O2 "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"; do
	# shellcheck disable=SC2086
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror $o -I"$T/kit" nub_test.cpp -o "$T/t"
	"$T/t"
done
