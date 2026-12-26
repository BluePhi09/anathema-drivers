#!/bin/bash
# host tests of AnathemaFB, each without optimization, with it (warnings differ) and with the sanitizers; CXX=clang++ for clang
set -e
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
for o in -O0 -O2 -O3 "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"; do
	for t in "test.cpp" "svga_test.cpp" "vmrpc_test.cpp" "busymarks_test.cpp" "flip_test.cpp" "guest_account_test.cpp" "user_copy_test.cpp" "v3d_checks_test.cpp" "idisp_test.cpp idisp.cpp idisp_edid.cpp"; do
		echo "== ${CXX:-c++} $o ${t%% *}"
		# shellcheck disable=SC2086
		${CXX:-c++} -std=gnu++17 -Wall -Wextra -Werror -Wno-multichar -mno-red-zone $o $t -o "$T/t"
		"$T/t"
	done
done
echo "all ok"
